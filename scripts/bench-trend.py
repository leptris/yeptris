#!/usr/bin/env python3
"""bench-trend.py — the CI benchmark trend gate (issue #1957).

Reads a bench_matrix JSON artifact (rows of {name, mb_s, ms, bytes}),
computes each yeptris lane's ratio against the same-run libyaml row for
its shape (machine-relative, the ledger's currency), and compares it
with benchmarks/trend-baseline.json. A lane regresses when its ratio
drops below baseline * (1 - band); the gate exits 1 and prints the
offending lanes.

Usage:
  bench-trend.py --current bench-matrix.json --baseline benchmarks/trend-baseline.json
                 [--band 0.20] [--report trend-report.md]
"""
import argparse
import json
import sys


def shape_measure(name):
    i = name.find(" (")
    if i < 0 or not name.endswith(")"):
        return None, None
    return name[:i], name[i + 2 : -1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--current", required=True)
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--band", type=float, default=None)
    ap.add_argument("--report", default=None)
    args = ap.parse_args()

    with open(args.current, "r", encoding="utf-8") as f:
        rows = json.load(f)
    with open(args.baseline, "r", encoding="utf-8") as f:
        base = json.load(f)

    band = args.band if args.band is not None else float(base.get("band", 0.20))
    base_lanes = base.get("lanes", {})

    vals = {}
    for r in rows:
        vals[r["name"]] = float(r.get("mb_s", 0.0))

    refs = {}
    for name, v in vals.items():
        shape, meas = shape_measure(name)
        if meas == "libyaml":
            refs[shape] = v

    lanes = []
    regressions = []
    for name, v in sorted(vals.items()):
        shape, meas = shape_measure(name)
        if shape is None or meas in ("libyaml", "ryml", "simdjson"):
            continue
        ref = refs.get(shape, 0.0)
        if ref <= 0 or v <= 0:
            lanes.append((name, None, None, None, "n/a"))
            continue
        ratio = v / ref
        key = "%s|%s" % (shape, meas)
        b = base_lanes.get(key)
        if b is None:
            lanes.append((name, None, ratio, None, "new lane"))
            continue
        floor = b * (1.0 - band)
        change = (ratio / b - 1.0) * 100.0
        if ratio < floor:
            verdict = "REGRESSION"
            regressions.append((name, b, ratio, change))
        else:
            verdict = "ok"
        lanes.append((name, b, ratio, change, verdict))

    out = []
    out.append("# Benchmark trend gate\n")
    out.append("baseline: %s | band: %.0f%%\n" % (base.get("source", "?"), band * 100))
    out.append("| lane | baseline ratio | current ratio | change | verdict |")
    out.append("|---|---|---|---|---|")
    for name, b, ratio, change, verdict in lanes:
        if b is None and ratio is None:
            out.append("| %s | - | - | - | %s |" % (name, verdict))
        elif b is None:
            out.append("| %s | - | %.2fx | - | %s |" % (name, ratio, verdict))
        elif ratio is None:
            out.append("| %s | %.2fx | - | - | %s |" % (name, b, verdict))
        else:
            out.append(
                "| %s | %.2fx | %.2fx | %+.1f%% | %s |" % (name, b, ratio, change, verdict)
            )
    out.append("")
    if regressions:
        out.append(
            "**%d lane(s) regressed outside the %.0f%% band.** Update the baseline only "
            "for a reviewed, intentional trade; otherwise fix the cut."
            % (len(regressions), band * 100)
        )
    else:
        out.append("All %d lanes within the %.0f%% band." % (len(lanes), band * 100))
    report = "\n".join(out) + "\n"
    sys.stdout.write(report)
    if args.report:
        with open(args.report, "w", encoding="utf-8") as f:
            f.write(report)
    return 1 if regressions else 0


if __name__ == "__main__":
    sys.exit(main())
