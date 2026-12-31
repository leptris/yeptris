// jsonschema-rs-bench — the JSON Schema 2020-12 validation reference
// driver (issue #2021). Measures the Stranger6667/jsonschema crate
// ("jsonschema-rs") on the same fixtures and the same CLI contract as
// benchmarks/schema/bench_schema.cpp:
//
//   validate <schema.json> <instance.json> [passes=7] [budget_ms=20]
//   suite <draft2020-12-tests-dir> [passes=7] [budget_ms=20]
//
// Clock: process CPU time (getrusage user+sys), the neutral-harness
// instrument — descheduling on a contended shared box is excluded.
// Each measurement is `passes` passes of a fixed time budget; a pass's
// value is its mean per op, the reported number the median of the
// passes. Keys printed: driver mode fixture compile_ns parse_ns
// validate_ns e2e_ns ops passes (validate mode); driver mode suite
// cases groups mismatches compile_ns validate_ns e2e_ns passes (suite).

use std::env;
use std::fs;
use std::path::Path;
use std::time::Instant;

use serde_json::Value;

#[repr(C)]
struct Timeval {
    tv_sec: i64,
    tv_usec: i64,
}

#[repr(C)]
struct Rusage {
    utime: Timeval,
    stime: Timeval,
    rest: [u64; 32],
}

#[cfg(unix)]
extern "C" {
    fn getrusage(who: i32, usage: *mut Rusage) -> i32;
}

fn cpu_seconds() -> f64 {
    #[cfg(unix)]
    unsafe {
        let mut usage = Rusage {
            utime: Timeval {
                tv_sec: 0,
                tv_usec: 0,
            },
            stime: Timeval {
                tv_sec: 0,
                tv_usec: 0,
            },
            rest: [0; 32],
        };
        if getrusage(0, &mut usage) == 0 {
            return (usage.utime.tv_sec + usage.stime.tv_sec) as f64
                + (usage.utime.tv_usec + usage.stime.tv_usec) as f64 * 1e-6;
        }
    }
    let _ = Instant::now();
    0.0
}

fn median(mut v: Vec<f64>) -> f64 {
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    let n = v.len();
    if n == 0 {
        return 0.0;
    }
    if n % 2 == 1 {
        v[n / 2]
    } else {
        0.5 * (v[n / 2 - 1] + v[n / 2])
    }
}

// One measured lane: `passes` passes, each running `func` until the
// pass's CPU time reaches `budget`; the pass's mean per op (seconds)
// is collected and the median over the passes returned in ns/op.
fn measure<F: FnMut()>(passes: usize, budget: f64, mut func: F) -> (f64, f64) {
    // warmup: a few ops so caches / lazy initialization settle
    for _ in 0..3 {
        func();
    }
    let mut means = Vec::with_capacity(passes);
    let mut ops_total = 0.0f64;
    for _ in 0..passes {
        let start = cpu_seconds();
        let mut ops: u64 = 0;
        loop {
            func();
            ops += 1;
            let now = cpu_seconds();
            if now - start >= budget {
                means.push((now - start) / ops as f64 * 1e9);
                ops_total += ops as f64;
                break;
            }
        }
    }
    (median(means), ops_total / passes as f64)
}

fn usage() -> ! {
    eprintln!("usage: jsonschema-rs-bench validate <schema.json> <instance.json> [passes] [budget_ms]");
    eprintln!("       jsonschema-rs-bench suite <draft2020-12-tests-dir> [passes] [budget_ms]");
    std::process::exit(2);
}

fn compile(schema: &Value) -> jsonschema::Validator {
    jsonschema::validator_for(schema).expect("schema does not compile")
}

fn run_validate(args: &[String], passes: usize, budget: f64) {
    let schema_str = fs::read_to_string(&args[0]).expect("read schema");
    let instance_str = fs::read_to_string(&args[1]).expect("read instance");
    let fixture = Path::new(&args[0])
        .parent()
        .and_then(|p| p.file_name())
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "?".into());
    let instance_name = Path::new(&args[1])
        .file_name()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "?".into());

    let schema: Value = serde_json::from_str(&schema_str).expect("schema json");
    let (compile_ns, _) = measure(passes, 0.005, || {
        let _ = std::hint::black_box(compile(&schema));
    });
    let validator = compile(&schema);
    let instance: Value = serde_json::from_str(&instance_str).expect("instance json");
    let verdict = if validator.is_valid(&instance) {
        "valid"
    } else {
        "invalid"
    };

    // warm every lane before measuring any (branch-predictor / cache
    // state), so the lane order does not price the first lane's cold
    let t0 = cpu_seconds();
    while cpu_seconds() - t0 < 0.002 {
        let v: Value = serde_json::from_str(&instance_str).unwrap();
        std::hint::black_box(&v);
    }
    let t0 = cpu_seconds();
    while cpu_seconds() - t0 < 0.002 {
        std::hint::black_box(validator.is_valid(&instance));
    }
    let t0 = cpu_seconds();
    while cpu_seconds() - t0 < 0.002 {
        let v: Value = serde_json::from_str(&instance_str).unwrap();
        std::hint::black_box(validator.is_valid(&v));
    }

    let (parse_ns, _) = measure(passes, budget, || {
        let v: Value = serde_json::from_str(&instance_str).unwrap();
        std::hint::black_box(&v);
    });
    let (validate_ns, vops) = measure(passes, budget, || {
        std::hint::black_box(validator.is_valid(&instance));
    });
    let (e2e_ns, _) = measure(passes, budget, || {
        let v: Value = serde_json::from_str(&instance_str).unwrap();
        std::hint::black_box(validator.is_valid(&v));
    });
    println!(
        "driver=jsonschema-rs mode=validate fixture={} instance={} schema_bytes={} instance_bytes={} verdict={} compile_ns={:.0} parse_ns={:.0} validate_ns={:.0} e2e_ns={:.0} ops={:.0} passes={}",
        fixture,
        instance_name,
        schema_str.len(),
        instance_str.len(),
        verdict,
        compile_ns,
        parse_ns,
        validate_ns,
        e2e_ns,
        vops,
        passes
    );
}

fn run_suite(dir: &str, passes: usize, budget: f64) {
    let mut files: Vec<_> = fs::read_dir(dir)
        .expect("read suite dir")
        .filter_map(|e| e.ok())
        .map(|e| e.path())
        .filter(|p| p.extension().map(|x| x == "json").unwrap_or(false))
        .collect();
    files.sort();

    struct Group {
        validator: jsonschema::Validator,
        cases: Vec<(Value, String, bool)>,
    }
    // one parsed file per group owner keeps the Values alive; the
    // groups are compiled from them and hold clones of their data
    let mut groups: Vec<Group> = Vec::new();
    let mut compile_total = 0.0f64;
    for f in &files {
        let text = fs::read_to_string(f).expect("read suite file");
        let doc: Value = match serde_json::from_str(&text) {
            Ok(v) => v,
            Err(_) => continue,
        };
        let arr = match doc.as_array() {
            Some(a) => a,
            None => continue,
        };
        for g in arr {
            let schema = &g["schema"];
            let data_tests = match g["tests"].as_array() {
                Some(t) => t,
                None => continue,
            };
            let t0 = cpu_seconds();
            let validator = match jsonschema::validator_for(schema) {
                Ok(v) => v,
                Err(_) => continue,
            };
            compile_total += cpu_seconds() - t0;
            let mut cases = Vec::new();
            for t in data_tests {
                let valid = t["valid"].as_bool().unwrap_or(false);
                let data = &t["data"];
                let data_str = serde_json::to_string(data).unwrap();
                cases.push((data.clone(), data_str, valid));
            }
            groups.push(Group { validator, cases });
        }
    }
    let mut cases_n = 0usize;
    let mut mismatches = 0usize;
    for g in &groups {
        for (data, _, want) in &g.cases {
            cases_n += 1;
            if g.validator.is_valid(data) != *want {
                mismatches += 1;
            }
        }
    }
    // steady-state validation: all cases through their compiled
    // validators, nothing else
    let mut means = Vec::with_capacity(passes);
    let mut e2e_means = Vec::with_capacity(passes);
    for _ in 0..3 {
        for g in &groups {
            for (data, _, _) in &g.cases {
                std::hint::black_box(g.validator.is_valid(data));
            }
        }
    }
    for _ in 0..passes {
        let t0 = cpu_seconds();
        let mut ops = 0u64;
        loop {
            for g in &groups {
                for (data, _, _) in &g.cases {
                    std::hint::black_box(g.validator.is_valid(data));
                    ops += 1;
                }
            }
            let now = cpu_seconds();
            if now - t0 >= budget {
                means.push((now - t0) / ops as f64 * 1e9);
                break;
            }
        }
    }
    for _ in 0..passes {
        let t0 = cpu_seconds();
        let mut ops = 0u64;
        loop {
            for g in &groups {
                for (_, data_str, _) in &g.cases {
                    let v: Value = serde_json::from_str(data_str).unwrap();
                    std::hint::black_box(g.validator.is_valid(&v));
                    ops += 1;
                }
            }
            let now = cpu_seconds();
            if now - t0 >= budget {
                e2e_means.push((now - t0) / ops as f64 * 1e9);
                break;
            }
        }
    }
    println!(
        "driver=jsonschema-rs mode=suite suite={} cases={} groups={} mismatches={} compile_ns={:.0} validate_ns={:.0} e2e_ns={:.0} passes={}",
        dir,
        cases_n,
        groups.len(),
        mismatches,
        compile_total * 1e9,
        median(means),
        median(e2e_means),
        passes
    );
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.len() < 2 {
        usage();
    }
    let mode = args[1].as_str();
    match mode {
        "validate" => {
            if args.len() < 4 {
                usage();
            }
            let passes: usize = args.get(4).map(|s| s.parse().unwrap_or(7)).unwrap_or(7);
            let budget_ms: f64 = args.get(5).map(|s| s.parse().unwrap_or(20.0)).unwrap_or(20.0);
            run_validate(&args[2..4], passes.max(1), budget_ms / 1000.0);
        }
        "suite" => {
            if args.len() < 3 {
                usage();
            }
            let passes: usize = args.get(3).map(|s| s.parse().unwrap_or(7)).unwrap_or(7);
            let budget_ms: f64 = args.get(4).map(|s| s.parse().unwrap_or(20.0)).unwrap_or(20.0);
            run_suite(&args[2], passes.max(1), budget_ms / 1000.0);
        }
        _ => usage(),
    }
}
