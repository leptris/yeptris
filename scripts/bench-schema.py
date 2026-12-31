#!/usr/bin/env python3
"""bench-schema.py — the JSON Schema 2020-12 validation referee (issue #2021).

Drives the yeptris lane (build/benchmarks/bench_schema) and the neutral
reference drivers (refs/rs: Stranger6667/jsonschema "jsonschema-rs";
refs/js: ajv 8.20) over the canonical fixtures under
benchmarks/schema/fixtures/ and the official JSON-Schema-Test-Suite
draft2020-12 corpus, alternating processes per pair (the measure-and-
revert convention) and reporting the median of the per-pair readings.
With --base-bin the same harness binary built against the base commit
is interleaved alongside: the per-pair new/base ratios (speedup >= 1
means the cut is faster) with their min/max band.

Usage:
  scripts/bench-schema.py [--pairs 5] [--passes 5] [--budget-ms 20]
                          [--yeptris-bin build/benchmarks/bench_schema]
                          [--base-bin PATH]
                          [--rs-bin /tmp/eng-schema-rs-target/release/jsonschema-rs-bench]
                          [--js-dir benchmarks/schema/refs/js]
                          [--suite] [--invalid] [--json OUT]
"""
import argparse
import json
import os
import shutil
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIXTURES = os.path.join(ROOT, "benchmarks", "schema", "fixtures")
SUITE_DIR = os.path.join(ROOT, "test", "conformance", "data",
                         "json-schema-test-suite", "tests", "draft2020-12")
DEFAULT_RS = "/tmp/eng-schema-rs-target/release/jsonschema-rs-bench"


def parse_kv(line):
    out = {}
    for tok in line.strip().split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def run_driver(cmd, timeout=600):
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    if p.returncode != 0:
        raise RuntimeError("driver failed (%s): %s\n%s" % (p.returncode, " ".join(cmd), p.stderr))
    line = [l for l in p.stdout.splitlines() if l.strip().startswith("driver=")]
    if not line:
        raise RuntimeError("driver printed no result line: %s\n%s" % (" ".join(cmd), p.stdout))
    return parse_kv(line[-1])


def med(xs):
    return statistics.median(xs) if xs else 0.0


class Driver:
    def __init__(self, name, cmd):
        self.name = name
        self.cmd = cmd

    def validate(self, schema, instance, passes, budget_ms):
        return run_driver(self.cmd + ["validate", schema, instance, str(passes), str(budget_ms)])

    def suite(self, directory, passes, budget_ms):
        return run_driver(self.cmd + ["suite", directory, str(passes), str(budget_ms)])


def fixture_pairs(args, drivers, rows):
    names = sorted(d for d in os.listdir(FIXTURES) if os.path.isdir(os.path.join(FIXTURES, d)))
    for name in names:
        d = os.path.join(FIXTURES, name)
        variants = [("instance.json", "instance")]
        if args.invalid:
            variants.append(("invalid.json", "invalid"))
        for fname, label in variants:
            schema = os.path.join(d, "schema.json")
            inst = os.path.join(d, fname)
            if not os.path.exists(inst):
                continue
            vals = {dr.name: {"e2e_ns": [], "validate_ns": [], "compile_ns": [], "parse_ns": []}
                    for dr in drivers}
            for p in range(args.pairs):
                order = drivers[p % len(drivers):] + drivers[:p % len(drivers)]
                for dr in order:
                    kv = dr.validate(schema, inst, args.passes, args.budget_ms)
                    for k in ("e2e_ns", "validate_ns", "compile_ns", "parse_ns"):
                        if k in kv:
                            vals[dr.name][k].append(float(kv[k]))
                    vals[dr.name].setdefault("verdict", kv.get("verdict", "?"))
                    vals[dr.name]["verdict"] = kv.get("verdict", "?")
            row = {"fixture": name, "instance": label,
                   "schema_bytes": os.path.getsize(schema),
                   "instance_bytes": os.path.getsize(inst), "drivers": {}}
            for dr in drivers:
                v = vals[dr.name]
                row["drivers"][dr.name] = {
                    "verdict": v["verdict"],
                    "e2e_ns": med(v["e2e_ns"]),
                    "validate_ns": med(v["validate_ns"]),
                    "parse_ns": med(v["parse_ns"]),
                    "compile_ns": med(v["compile_ns"]),
                }
            rows.append(row)


def pairs_base_vs_new(args, base_cmd, new_cmd, rows):
    """Interleaved alternating process pairs on the same harness binary:
    per-pair speedup = base_ns / new_ns (>= 1: the new build is faster)."""
    names = sorted(d for d in os.listdir(FIXTURES) if os.path.isdir(os.path.join(FIXTURES, d)))
    base = Driver("base", base_cmd)
    new = Driver("new", new_cmd)
    for name in names:
        d = os.path.join(FIXTURES, name)
        schema = os.path.join(d, "schema.json")
        inst = os.path.join(d, "instance.json")
        ratios_e2e, ratios_doc = [], []
        for p in range(args.pairs):
            if p % 2 == 0:
                bn = base.validate(schema, inst, args.passes, args.budget_ms)
                nn = new.validate(schema, inst, args.passes, args.budget_ms)
            else:
                nn = new.validate(schema, inst, args.passes, args.budget_ms)
                bn = base.validate(schema, inst, args.passes, args.budget_ms)
            be, ne = float(bn["e2e_ns"]), float(nn["e2e_ns"])
            if ne > 0:
                ratios_e2e.append(be / ne)
            bd, nd = float(bn.get("validate_ns", 0)), float(nn.get("validate_ns", 0))
            if nd > 0 and bd > 0:
                ratios_doc.append(bd / nd)
        row = {
            "fixture": name,
            "speedup_e2e_median": med(ratios_e2e),
            "speedup_e2e_min": min(ratios_e2e) if ratios_e2e else 0,
            "speedup_e2e_max": max(ratios_e2e) if ratios_e2e else 0,
            "ratios_e2e": ratios_e2e,
            "speedup_doc_median": med(ratios_doc),
            "speedup_doc_min": min(ratios_doc) if ratios_doc else 0,
            "speedup_doc_max": max(ratios_doc) if ratios_doc else 0,
            "ratios_doc": ratios_doc,
            "pairs": args.pairs,
        }
        rows.append({"base_vs_new": row})


def suite_pairs(args, drivers, rows):
    if not os.path.isdir(SUITE_DIR):
        print("suite corpus absent (%s) — skipped" % SUITE_DIR)
        return
    vals = {dr.name: {"validate_ns": [], "e2e_ns": [], "compile_ns": [], "cases": 0,
                      "mismatches": 0} for dr in drivers}
    for p in range(args.pairs):
        order = drivers[p % len(drivers):] + drivers[:p % len(drivers)]
        for dr in order:
            kv = dr.suite(SUITE_DIR, args.passes, args.budget_ms)
            v = vals[dr.name]
            v["validate_ns"].append(float(kv.get("validate_ns", 0)))
            v["e2e_ns"].append(float(kv.get("e2e_ns", 0)))
            v["compile_ns"].append(float(kv.get("compile_ns", 0)))
            v["cases"] = int(kv.get("cases", 0))
            v["mismatches"] = int(kv.get("mismatches", 0))
    row = {"suite": "draft2020-12", "drivers": {}}
    for dr in drivers:
        v = vals[dr.name]
        row["drivers"][dr.name] = {
            "cases": v["cases"], "mismatches": v["mismatches"],
            "validate_ns": med(v["validate_ns"]), "e2e_ns": med(v["e2e_ns"]),
            "compile_ns": med(v["compile_ns"]),
        }
    rows.append(row)


def print_report(rows):
    for row in rows:
        if "base_vs_new" in row:
            r = row["base_vs_new"]
            print("A/B %-10s e2e speedup median=%.3fx [min=%.3f max=%.3f]  "
                  "doc-validate speedup median=%.3fx [min=%.3f max=%.3f]  pairs=%d"
                  % (r["fixture"], r["speedup_e2e_median"], r["speedup_e2e_min"],
                     r["speedup_e2e_max"], r["speedup_doc_median"], r["speedup_doc_min"],
                     r["speedup_doc_max"], r["pairs"]))
            continue
        if "suite" in row:
            print("suite=%s" % row["suite"])
            for name, d in row["drivers"].items():
                print("  %-14s cases=%d mismatches=%d validate_ns=%.0f e2e_ns=%.0f compile_ns=%.0f"
                      % (name, d["cases"], d["mismatches"], d["validate_ns"], d["e2e_ns"],
                         d["compile_ns"]))
            continue
        print("fixture=%s instance=%s schema=%dB instance=%dB"
              % (row["fixture"], row["instance"], row["schema_bytes"], row["instance_bytes"]))
        for name, d in row["drivers"].items():
            line = ("  %-14s verdict=%-7s validate_ns=%-9.0f e2e_ns=%-9.0f parse_ns=%-9.0f "
                    "compile_ns=%.0f" % (name, d["verdict"], d["validate_ns"], d["e2e_ns"],
                                         d["parse_ns"], d["compile_ns"]))
            print(line)
        y = row["drivers"].get("yeptris")
        if y:
            for name, d in row["drivers"].items():
                if name == "yeptris" or d["e2e_ns"] <= 0 or y["e2e_ns"] <= 0:
                    continue
                print("  speedup vs %-12s e2e=%.3fx validate=%.3fx"
                      % (name, d["e2e_ns"] / y["e2e_ns"], d["validate_ns"] / y["validate_ns"]
                         if y["validate_ns"] > 0 and d["validate_ns"] > 0 else 0))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pairs", type=int, default=5)
    ap.add_argument("--passes", type=int, default=5)
    ap.add_argument("--budget-ms", type=int, default=20)
    ap.add_argument("--yeptris-bin", default=os.path.join(ROOT, "build", "benchmarks",
                                                          "bench_schema"))
    ap.add_argument("--base-bin", default=None)
    ap.add_argument("--rs-bin", default=DEFAULT_RS)
    ap.add_argument("--js-dir", default=os.path.join(ROOT, "benchmarks", "schema", "refs", "js"))
    ap.add_argument("--suite", action="store_true")
    ap.add_argument("--invalid", action="store_true")
    ap.add_argument("--json", default=None)
    args = ap.parse_args()

    rows = []
    drivers = []
    if os.path.exists(args.yeptris_bin):
        drivers.append(Driver("yeptris", [args.yeptris_bin]))
    else:
        print("yeptris bin absent (%s) — skipped" % args.yeptris_bin)
    if args.rs_bin and os.path.exists(args.rs_bin):
        drivers.append(Driver("jsonschema-rs", [args.rs_bin]))
    bun = shutil.which("bun")
    js_main = os.path.join(args.js_dir, "main.mjs")
    if bun and os.path.exists(js_main) and os.path.isdir(os.path.join(args.js_dir, "node_modules")):
        drivers.append(Driver("ajv", [bun, js_main]))
    if not drivers:
        print("no drivers available")
        return 2

    if args.base_bin and os.path.exists(args.base_bin):
        pairs_base_vs_new(args, [args.base_bin], [args.yeptris_bin], rows)
    fixture_pairs(args, drivers, rows)
    if args.suite:
        suite_pairs(args, drivers, rows)

    print_report(rows)
    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump(rows, f, indent=2)
    return 0


if __name__ == "__main__":
    sys.exit(main())
