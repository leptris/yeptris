// main.mjs — the JSON Schema 2020-12 validation reference driver for
// ajv (issue #2021). Same CLI contract and output keys as
// benchmarks/schema/bench_schema.cpp and refs/rs:
//
//   bun main.mjs validate <schema.json> <instance.json> [passes=7] [budget_ms=20]
//   bun main.mjs suite <draft2020-12-tests-dir> [passes=7] [budget_ms=20]
//
// Clock: process CPU time (process.cpuUsage user+system), the
// neutral-harness instrument. Each measurement is `passes` passes of
// a fixed time budget; a pass's value is its mean per op, the
// reported number the median of the passes.

import fs from "node:fs";
import path from "node:path";
import Ajv2020 from "ajv/dist/2020.js";

function cpuSeconds() {
    const u = process.cpuUsage();
    return (u.user + u.system) / 1e6;
}

function median(v) {
    const s = [...v].sort((a, b) => a - b);
    const n = s.length;
    if (n === 0) return 0;
    return n % 2 ? s[n >> 1] : 0.5 * (s[(n >> 1) - 1] + s[n >> 1]);
}

let sink = 0;

function measure(passes, budget, func) {
    for (let i = 0; i < 3; i++) func();
    const means = [];
    let opsTotal = 0;
    for (let p = 0; p < passes; p++) {
        const start = cpuSeconds();
        let ops = 0;
        for (;;) {
            func();
            ops++;
            const now = cpuSeconds();
            if (now - start >= budget) {
                means.push(((now - start) / ops) * 1e9);
                opsTotal += ops;
                break;
            }
        }
    }
    return [median(means), opsTotal / passes];
}

function makeAjv() {
    return new Ajv2020({ strict: false, allErrors: false, validateFormats: false });
}

// One shared Ajv instance (the usual consumer shape: an Ajv builds
// many validators). ajv caches per schema-object identity, so the
// compile lane feeds it a fresh JSON.parse of the schema bytes — a
// real compile every op, not a cache hit.
const sharedAjv = makeAjv();

function compile(schema) {
    return sharedAjv.compile(schema);
}

function runValidate(args, passes, budgetMs) {
    const budget = budgetMs / 1000;
    const schemaStr = fs.readFileSync(args[0], "utf8");
    const instanceStr = fs.readFileSync(args[1], "utf8");
    const fixture = path.basename(path.dirname(args[0]));
    const instanceName = path.basename(args[1]);
    const schema = JSON.parse(schemaStr);

    const [compileNs] = measure(passes, 0.005, () => {
        sink += compile(JSON.parse(schemaStr)) ? 1 : 0;
    });
    const validate = compile(schema);
    const instance = JSON.parse(instanceStr);
    const verdict = validate(instance) ? "valid" : "invalid";

    // warm every lane before measuring any: the JIT tiers each lane up
    // on its own history, so measuring an unwarmed first lane against a
    // warmed later lane would price tiering, not the work
    for (const fn of [
        () => JSON.parse(instanceStr),
        () => validate(instance),
        () => validate(JSON.parse(instanceStr)),
    ]) {
        const t0 = cpuSeconds();
        while (cpuSeconds() - t0 < 0.002) fn();
    }

    const [parseNs] = measure(passes, budget, () => {
        sink += JSON.parse(instanceStr) ? 1 : 0;
    });
    const [validateNs, vops] = measure(passes, budget, () => {
        sink += validate(instance) ? 1 : 0;
    });
    const [e2eNs] = measure(passes, budget, () => {
        sink += validate(JSON.parse(instanceStr)) ? 1 : 0;
    });
    console.log(
        `driver=ajv mode=validate fixture=${fixture} instance=${instanceName} schema_bytes=${schemaStr.length} instance_bytes=${instanceStr.length} verdict=${verdict} compile_ns=${compileNs.toFixed(0)} parse_ns=${parseNs.toFixed(0)} validate_ns=${validateNs.toFixed(0)} e2e_ns=${e2eNs.toFixed(0)} ops=${vops.toFixed(0)} passes=${passes}`
    );
}

function runSuite(dir, passes, budgetMs) {
    const budget = budgetMs / 1000;
    const files = fs
        .readdirSync(dir)
        .filter((f) => f.endsWith(".json"))
        .sort();
    const groups = [];
    let compileTotal = 0;
    for (const f of files) {
        let doc;
        try {
            doc = JSON.parse(fs.readFileSync(path.join(dir, f), "utf8"));
        } catch {
            continue;
        }
        if (!Array.isArray(doc)) continue;
        for (const g of doc) {
            if (!g || !Array.isArray(g.tests)) continue;
            const t0 = cpuSeconds();
            let validate;
            try {
                validate = compile(g.schema);
            } catch {
                continue;
            }
            compileTotal += cpuSeconds() - t0;
            const cases = [];
            for (const t of g.tests) {
                const c = { data: t.data, dataStr: JSON.stringify(t.data), valid: t.valid === true };
                // a generated validator can throw at runtime (the suite's
                // self-recursive schemas overflow ajv's stack): drop the
                // case rather than abort the whole run
                try {
                    validate(c.data);
                } catch {
                    continue;
                }
                cases.push(c);
            }
            groups.push({ validate, cases });
        }
    }
    let casesN = 0;
    let mismatches = 0;
    for (const g of groups) {
        for (const c of g.cases) {
            casesN++;
            if (validateOf(g, c) !== c.valid) mismatches++;
        }
    }
    function validateOf(g, c) {
        return g.validate(c.data) === true;
    }
    for (let i = 0; i < 3; i++) {
        for (const g of groups) for (const c of g.cases) sink += validateOf(g, c) ? 1 : 0;
    }
    const means = [];
    const e2eMeans = [];
    for (let p = 0; p < passes; p++) {
        const t0 = cpuSeconds();
        let ops = 0;
        for (;;) {
            for (const g of groups) for (const c of g.cases) {
                sink += validateOf(g, c) ? 1 : 0;
                ops++;
            }
            const now = cpuSeconds();
            if (now - t0 >= budget) {
                means.push(((now - t0) / ops) * 1e9);
                break;
            }
        }
    }
    for (let p = 0; p < passes; p++) {
        const t0 = cpuSeconds();
        let ops = 0;
        for (;;) {
            for (const g of groups) for (const c of g.cases) {
                sink += g.validate(JSON.parse(c.dataStr)) ? 1 : 0;
                ops++;
            }
            const now = cpuSeconds();
            if (now - t0 >= budget) {
                e2eMeans.push(((now - t0) / ops) * 1e9);
                break;
            }
        }
    }
    console.log(
        `driver=ajv mode=suite suite=${dir} cases=${casesN} groups=${groups.length} mismatches=${mismatches} compile_ns=${(compileTotal * 1e9).toFixed(0)} validate_ns=${median(means).toFixed(0)} e2e_ns=${median(e2eMeans).toFixed(0)} passes=${passes}`
    );
}

const argv = process.argv.slice(2);
const mode = argv[0];
if (mode === "validate" && argv.length >= 3) {
    const passes = Math.max(1, parseInt(argv[3] ?? "7", 10) || 7);
    const budgetMs = parseFloat(argv[4] ?? "20") || 20;
    runValidate(argv.slice(1, 3), passes, budgetMs);
} else if (mode === "suite" && argv.length >= 2) {
    const passes = Math.max(1, parseInt(argv[2] ?? "7", 10) || 7);
    const budgetMs = parseFloat(argv[3] ?? "20") || 20;
    runSuite(argv[1], passes, budgetMs);
} else {
    console.error("usage: bun main.mjs validate <schema.json> <instance.json> [passes] [budget_ms]");
    console.error("       bun main.mjs suite <draft2020-12-tests-dir> [passes] [budget_ms]");
    process.exit(2);
}
if (sink === -1) console.log(sink);
