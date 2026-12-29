#!/usr/bin/env python3
"""coverage-report.py — merge per-binary LCOV exports, write the
coverage summary + per-file table, and enforce the coverage floor
(yeptris issue #1982).

Input is one or more `llvm-cov export -format=lcov` traces, one per
instrumented binary of the same build (test_unit + the libFuzzer
corpus walkers). The lines and functions of every source file under
--prefix are merged by execution count: a line or function is covered
when any binary executed it at least once. Paths are normalized to the
--prefix-relative form so the report is machine-independent.

Usage:
  coverage-report.py --out-dir DIR [--prefix src/yeptris/] [--floor FILE] LCOV...
  coverage-report.py --selftest

Outputs (under --out-dir, default build-coverage/coverage):
  coverage-summary.json  — totals + per-file line/function summaries
  coverage-table.txt     — the readable per-file table

Exit status: 0 when every floor dimension holds (or no floor file is
given), 1 when coverage dropped below the floor, 2 on usage errors.
"""

import argparse
import datetime
import json
import os
import sys
import tempfile


def parse_lcov(path, prefix, acc):
    """Fold one LCOV trace into acc: {rel_path: {"lines": {n: c}, "functions": {f: c}}}."""
    rel = None
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for raw in fh:
            line = raw.rstrip("\n")
            if line.startswith("SF:"):
                src = line[3:].strip()
                idx = src.find(prefix)
                rel = src[idx:] if idx >= 0 else None
                if rel is not None:
                    acc.setdefault(rel, {"lines": {}, "functions": {}})
            elif line.startswith("DA:"):
                if rel is None:
                    continue
                parts = line[3:].split(",")
                if len(parts) < 2:
                    continue
                try:
                    ln = int(parts[0])
                    cnt = int(parts[1])
                except ValueError:
                    continue
                lines = acc[rel]["lines"]
                lines[ln] = lines.get(ln, 0) + cnt
            elif line.startswith("FNDA:"):
                if rel is None:
                    continue
                body = line[5:]
                comma = body.find(",")
                if comma < 0:
                    continue
                try:
                    cnt = int(body[:comma])
                except ValueError:
                    continue
                name = body[comma + 1:]
                funcs = acc[rel]["functions"]
                funcs[name] = funcs.get(name, 0) + cnt
            elif line.startswith("end_of_record"):
                rel = None


def pct(covered, count):
    if count == 0:
        return 0.0
    return round(100.0 * covered / count, 2)


def dim(covered, count):
    return {"covered": covered, "count": count, "percent": pct(covered, count)}


def summarize(acc, prefix, generated):
    files = []
    tl_cov = tl_cnt = tf_cov = tf_cnt = 0
    for rel in sorted(acc):
        lines = acc[rel]["lines"]
        funcs = acc[rel]["functions"]
        l_cov = sum(1 for c in lines.values() if c > 0)
        l_cnt = len(lines)
        f_cov = sum(1 for c in funcs.values() if c > 0)
        f_cnt = len(funcs)
        tl_cov += l_cov
        tl_cnt += l_cnt
        tf_cov += f_cov
        tf_cnt += f_cnt
        files.append(
            {
                "file": rel,
                "lines": dim(l_cov, l_cnt),
                "functions": dim(f_cov, f_cnt),
            }
        )
    return {
        "schema": 1,
        "generated": generated,
        "prefix": prefix,
        "totals": {
            "lines": dim(tl_cov, tl_cnt),
            "functions": dim(tf_cov, tf_cnt),
        },
        "files": files,
    }


def render_table(summary, floor):
    lines = []
    name_w = max([len(f["file"]) for f in summary["files"]] + [len("TOTAL")])
    lines.append("yeptris coverage — prefix %s — %s" % (summary["prefix"], summary["generated"]))
    lines.append("")
    lines.append("%-*s  %9s %15s  %9s %15s" % (name_w, "file", "lines", "covered/total", "funcs", "covered/total"))
    lines.append("%s  %s %s  %s %s" % ("-" * name_w, "-" * 9, "-" * 15, "-" * 9, "-" * 15))
    for f in summary["files"]:
        ln = f["lines"]
        fn = f["functions"]
        lines.append(
            "%-*s  %8.2f%% %15s  %8.2f%% %15s"
            % (
                name_w,
                f["file"],
                ln["percent"],
                "%d/%d" % (ln["covered"], ln["count"]),
                fn["percent"],
                "%d/%d" % (fn["covered"], fn["count"]),
            )
        )
    t = summary["totals"]
    lines.append("%s  %s %s  %s %s" % ("-" * name_w, "-" * 9, "-" * 15, "-" * 9, "-" * 15))
    lines.append(
        "%-*s  %8.2f%% %15s  %8.2f%% %15s"
        % (
            name_w,
            "TOTAL",
            t["lines"]["percent"],
            "%d/%d" % (t["lines"]["covered"], t["lines"]["count"]),
            t["functions"]["percent"],
            "%d/%d" % (t["functions"]["covered"], t["functions"]["count"]),
        )
    )
    if floor:
        lines.append("")
        for d in ("lines", "functions"):
            if d not in floor:
                continue
            want = float(floor[d])
            got = t[d]["percent"]
            verdict = "OK" if got + 1e-9 >= want else "BELOW FLOOR"
            lines.append("floor %-9s %6.2f%%  measured %6.2f%%  %s" % (d, want, got, verdict))
    lines.append("")
    return "\n".join(lines)


def check_floor(totals, floor):
    problems = []
    for d in ("lines", "functions"):
        if d not in floor:
            continue
        want = float(floor[d])
        got = totals[d]["percent"]
        if got + 1e-9 < want:
            problems.append("%s %.2f%% < floor %.2f%%" % (d, got, want))
    return problems


def selftest():
    """Synthetic LCOV merge + floor check: the report's whole contract."""
    with tempfile.TemporaryDirectory() as tmp:
        a = os.path.join(tmp, "a.lcov")
        b = os.path.join(tmp, "b.lcov")
        with open(a, "w", encoding="utf-8") as fh:
            fh.write(
                "SF:/w/src/yeptris/a.c\n"
                "FN:1,used\n"
                "FN:2,idle\n"
                "FNDA:1,used\n"
                "FNDA:0,idle\n"
                "DA:1,1\n"
                "DA:2,0\n"
                "DA:3,1\n"
                "end_of_record\n"
                "SF:/w/other/ignored.c\n"
                "DA:1,0\n"
                "end_of_record\n"
            )
        with open(b, "w", encoding="utf-8") as fh:
            fh.write(
                "SF:/w/src/yeptris/a.c\n"
                "FN:1,used\n"
                "FN:2,idle\n"
                "FNDA:0,used\n"
                "FNDA:2,idle\n"
                "DA:1,0\n"
                "DA:2,2\n"
                "end_of_record\n"
            )
        acc = {}
        parse_lcov(a, "src/yeptris/", acc)
        parse_lcov(b, "src/yeptris/", acc)
        assert list(acc) == ["src/yeptris/a.c"], list(acc)
        s = summarize(acc, "src/yeptris/", "selftest")
        t = s["totals"]
        # three lines unioned (1,2,3), all covered across the two binaries;
        # both functions covered across the pair.
        assert t["lines"] == {"covered": 3, "count": 3, "percent": 100.0}, t
        assert t["functions"] == {"covered": 2, "count": 2, "percent": 100.0}, t
        assert check_floor(t, {"lines": 100.0, "functions": 100.0}) == []
        bad = check_floor(t, {"lines": 100.01, "functions": 99.0})
        assert len(bad) == 1 and bad[0].startswith("lines"), bad
        table = render_table(s, {"lines": 100.0, "functions": 100.0})
        assert "BELOW FLOOR" not in table and "TOTAL" in table, table
    print("coverage-report selftest: OK")


def main(argv):
    ap = argparse.ArgumentParser(description="merge LCOV traces, summarize, enforce the floor")
    ap.add_argument("--out-dir", default="build-coverage/coverage")
    ap.add_argument("--prefix", default="src/yeptris/")
    ap.add_argument("--floor", default=None, help="coverage-floor.json (floor check disabled when omitted)")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("lcov", nargs="*")
    args = ap.parse_args(argv)

    if args.selftest:
        selftest()
        return 0
    if not args.lcov:
        ap.error("no LCOV inputs (or --selftest)")

    acc = {}
    for path in args.lcov:
        parse_lcov(path, args.prefix, acc)
    if not acc:
        print("coverage-report: no source files matched prefix %r" % args.prefix, file=sys.stderr)
        return 2

    generated = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    summary = summarize(acc, args.prefix, generated)

    floor = None
    if args.floor:
        with open(args.floor, "r", encoding="utf-8") as fh:
            floor = json.load(fh)

    os.makedirs(args.out_dir, exist_ok=True)
    with open(os.path.join(args.out_dir, "coverage-summary.json"), "w", encoding="utf-8") as fh:
        json.dump(summary, fh, indent=2)
        fh.write("\n")
    table = render_table(summary, floor)
    with open(os.path.join(args.out_dir, "coverage-table.txt"), "w", encoding="utf-8") as fh:
        fh.write(table)

    t = summary["totals"]
    print(
        "coverage: %d files — lines %d/%d = %.2f%%, functions %d/%d = %.2f%%"
        % (
            len(summary["files"]),
            t["lines"]["covered"],
            t["lines"]["count"],
            t["lines"]["percent"],
            t["functions"]["covered"],
            t["functions"]["count"],
            t["functions"]["percent"],
        )
    )
    if floor:
        problems = check_floor(t, floor)
        if problems:
            for p in problems:
                print("coverage: BELOW FLOOR — %s" % p, file=sys.stderr)
            return 1
        print("coverage: floor OK (%s)" % args.floor)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
