#!/usr/bin/env python3
"""run-grammar-diff.py — feed the grammar-derived corpus (issue #1980)
through the fuzz_diff DIFFER invariant and record the per-cell verdict
ledger.

For every generated input the harness runs two bounded binaries:

  fuzz_diff <file>   the DIFFER invariant gate: yeptris vs libyaml agree
                     or both reject; a DIFFER/split unclaimed by the
                     comparator's arms or divergence ledger aborts.
  yepdiff <file>     the verdict classifier: EQUAL / BOTH-ERROR /
                     DIFFER / YEPTRIS-ONLY-ACCEPT / LIBYAML-ONLY-ACCEPT.

Outcome per input:
  agree            EQUAL (and the gate passed)
  both-error       BOTH-ERROR (the invariant's "both reject")
  carried          DIFFER/split the gate accepted: a comparator arm (or
                   the divergence ledger) carries the documented class
  libyaml-deviation  a split waived by scripts/grammar-libyaml-deviations.json
                   (libyaml rejects spec-valid YAML 1.2; never a DIFFER
                   and never a LIBYAML-ONLY-ACCEPT)
  fail             an unclaimed DIFFER/split, a crash, or a timeout

The run is bounded: a wall-clock budget (--budget-secs) and a per-input
timeout (--per-input-timeout), with core dumps disabled and a 32 MiB
stack for the child processes. The report is written to <out>/report.json
and <out>/report.md (the production x context hit-count coverage ledger
with per-cell verdicts); failing inputs are copied to <out>/failures/.

Exit: 0 when every matrix cell is covered and no input failed, 1 when
any input failed or the budget cut the run, 2 on a usage/setup error.
"""
import argparse
import importlib.util
import json
import os
import resource
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
GENERATOR = os.path.join(HERE, "gen-grammar-corpus.py")
DEFAULT_DEVIATIONS = os.path.join(HERE, "grammar-libyaml-deviations.json")

VERDICTS = ("EQUAL", "BOTH-ERROR", "DIFFER", "YEPTRIS-ONLY-ACCEPT", "LIBYAML-ONLY-ACCEPT")


def load_generator():
    spec = importlib.util.spec_from_file_location("gen_grammar_corpus", GENERATOR)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def load_deviations(path):
    if not path or not os.path.exists(path):
        return []
    with open(path, "r", encoding="utf-8") as f:
        data = json.load(f)
    return data.get("deviations", [])


def deviation_matches(deviations, production, verdict):
    for d in deviations:
        if d.get("production") == production and d.get("verdict") == verdict:
            return d
    return None


def child_limits():
    """Bound the child: no core dumps, 32 MiB soft stack."""
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    try:
        hard = resource.getrlimit(resource.RLIMIT_STACK)[1]
        want = 32 * 1024 * 1024
        if hard != resource.RLIM_INFINITY and hard < want:
            want = hard
        resource.setrlimit(resource.RLIMIT_STACK, (want, hard))
    except (ValueError, OSError):
        pass


def run_bounded(argv, timeout):
    """Run argv; returns (rc, stdout, stderr, timed_out)."""
    try:
        p = subprocess.run(argv, capture_output=True, timeout=timeout,
                           preexec_fn=child_limits if os.name == "posix" else None)
        return p.returncode, p.stdout.decode("utf-8", "replace"), \
            p.stderr.decode("utf-8", "replace"), False
    except subprocess.TimeoutExpired as e:
        out = (e.stdout or b"").decode("utf-8", "replace")
        err = (e.stderr or b"").decode("utf-8", "replace")
        return None, out, err, True


def first_line(text):
    for ln in text.splitlines():
        ln = ln.strip()
        if ln:
            return ln
    return ""


def classify_yepdiff(path, timeout):
    """Returns (verdict, rc, timed_out, stdout)."""
    rc, out, err, to = run_bounded([YEPDIFF, path], timeout)
    if to:
        return "TIMEOUT", None, True, out
    tok = out.split(None, 1)[0] if out.strip() else ""
    if tok in VERDICTS:
        return tok, rc, False, out
    if rc is not None and rc < 0:
        return "CRASH", rc, False, out
    return "UNKNOWN", rc, False, out


def gate_fuzz_diff(path, timeout):
    """Returns (ok, rc, timed_out, note, stderr_text)."""
    rc, out, err, to = run_bounded([FUZZ_DIFF, path], timeout)
    if to:
        return False, None, True, "timeout", err
    if rc == 0:
        note = first_line(err) if err.strip() else ""
        return True, rc, False, note, err
    if rc < 0:
        return False, rc, False, first_line(err) or ("signal %d" % -rc), err
    return False, rc, False, first_line(err) or ("exit %d" % rc), err


def write_reports(out_dir, report):
    os.makedirs(out_dir, exist_ok=True)
    with open(os.path.join(out_dir, "report.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, indent=2, sort_keys=True)
        f.write("\n")
    lines = []
    lines.append("# Grammar-derived differential report (issue #1980)")
    lines.append("")
    lines.append("- spec: %s" % report["spec"])
    lines.append("- seed: %d, count: %d, matrix cells: %d, cells covered: %d"
                 % (report["seed"], report["count"], report["matrix_cells"],
                    report["cells_covered"]))
    lines.append("- inputs run: %d / %d, elapsed: %.1fs (budget %.0fs)"
                 % (report["inputs_run"], report["inputs_total"], report["elapsed_secs"],
                    report["budget_secs"]))
    lines.append("- verdict: **%s** (%d failures, %d coverage gaps, %d skipped by budget)"
                 % (report["result"], len(report["failures"]),
                    report["cells_uncovered"], report["skipped_budget"]))
    lines.append("")
    lines.append("## Verdicts (yepdiff)")
    lines.append("")
    lines.append("| verdict | inputs |")
    lines.append("|---|---|")
    for v in sorted(report["verdicts"]):
        lines.append("| %s | %d |" % (v, report["verdicts"][v]))
    lines.append("")
    lines.append("## Outcomes")
    lines.append("")
    lines.append("| outcome | inputs |")
    lines.append("|---|---|")
    for k in ("agree", "both-error", "carried", "libyaml-deviation", "fail",
              "skipped-budget"):
        lines.append("| %s | %d |" % (k, report["outcomes"].get(k, 0)))
    lines.append("")
    if report["failures"]:
        lines.append("## Failures")
        lines.append("")
        for fl in report["failures"]:
            lines.append("### %s (%s)" % (fl["file"], fl["cell"]))
            lines.append("")
            lines.append("verdict `%s`, fuzz_diff rc `%s`" % (fl["verdict"], fl["fuzz_diff_rc"]))
            lines.append("")
            lines.append("```")
            lines.append(fl.get("note", "")[:2000])
            lines.append("```")
            lines.append("")
    if report["deviations_applied"]:
        lines.append("## Documented libyaml deviations applied")
        lines.append("")
        for d in report["deviations_applied"]:
            lines.append("- `%s` x `%s`: %s" % (d["production"], d["verdict"], d["cite"]))
        lines.append("")
    lines.append("## Production x context hit ledger")
    lines.append("")
    lines.append("| cell | production | context | hits | verdicts | status |")
    lines.append("|---|---|---|---|---|---|")
    for c in report["cells"]:
        vs = ", ".join("%s=%d" % (k, n) for k, n in sorted(c["verdicts"].items())) or "-"
        lines.append("| %s | %s | %s | %d | %s | %s |"
                     % (c["cell"], c["production"], c["context"], c["hits"], vs, c["status"]))
    lines.append("")
    with open(os.path.join(out_dir, "report.md"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


def main(argv=None):
    global YEPDIFF, FUZZ_DIFF
    ap = argparse.ArgumentParser(description="Grammar-derived differential runner (issue #1980)")
    ap.add_argument("--build", default="build", help="CMake build dir (default build)")
    ap.add_argument("--seed", type=int, default=1980)
    ap.add_argument("--count", type=int, default=0, help="inputs (0 = one per matrix cell)")
    ap.add_argument("--out", default="grammar-out", help="artifact directory")
    ap.add_argument("--corpus", default=None, help="corpus dir (default <out>/corpus)")
    ap.add_argument("--budget-secs", type=float, default=600.0, help="wall-clock budget")
    ap.add_argument("--per-input-timeout", type=float, default=30.0)
    ap.add_argument("--fuzz-diff", default=None)
    ap.add_argument("--yepdiff", default=None)
    ap.add_argument("--deviations", default=DEFAULT_DEVIATIONS)
    args = ap.parse_args(argv)

    FUZZ_DIFF = args.fuzz_diff or os.path.join(args.build, "test", "fuzz_diff")
    YEPDIFF = args.yepdiff or os.path.join(args.build, "test", "yepdiff")
    for b in (FUZZ_DIFF, YEPDIFF):
        if not os.path.isfile(b) or not os.access(b, os.X_OK):
            sys.stderr.write("run-grammar-diff: missing binary %s (build fuzz_diff and yepdiff "
                             "with -DYEPTRIS_LIBYAML_ROOT=<libyaml>)\n" % b)
            return 2

    out_dir = os.path.abspath(args.out)
    corpus_dir = os.path.abspath(args.corpus) if args.corpus else os.path.join(out_dir, "corpus")
    os.makedirs(out_dir, exist_ok=True)
    if os.path.isdir(corpus_dir) and not args.corpus:
        shutil.rmtree(corpus_dir)
    os.makedirs(corpus_dir, exist_ok=True)

    gen = load_generator()
    manifest = gen.generate(args.seed, args.count, corpus_dir)
    with open(os.path.join(out_dir, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2, sort_keys=True)
        f.write("\n")

    deviations = load_deviations(args.deviations)
    matrix = manifest["cells"]
    by_cell = {}
    for c in matrix:
        by_cell[c["id"]] = {
            "cell": c["id"], "production": c["production"], "context": c["context"],
            "rule": c["rule"], "cite": c["cite"], "hits": 0, "verdicts": {}, "status": "gap",
        }
    covered = set()
    expected_per_cell = {}
    for inp in manifest["inputs"]:
        expected_per_cell[inp["cell"]] = expected_per_cell.get(inp["cell"], 0) + 1

    t0 = time.monotonic()
    failures = []
    outcomes = {"agree": 0, "both-error": 0, "carried": 0, "libyaml-deviation": 0,
                "fail": 0, "skipped-budget": 0}
    verdict_counts = {}
    deviations_applied = {}
    failures_dir = os.path.join(out_dir, "failures")

    for inp in manifest["inputs"]:
        cell = by_cell[inp["cell"]]
        if time.monotonic() - t0 >= args.budget_secs:
            outcomes["skipped-budget"] += 1
            continue
        path = os.path.join(corpus_dir, inp["file"])
        gate_ok, gate_rc, gate_to, gate_note, gate_err = gate_fuzz_diff(
            path, args.per_input_timeout)
        verdict, yrc, yto, y_out = classify_yepdiff(path, args.per_input_timeout)

        status = "fail"
        note = gate_note
        if gate_to or yto:
            if gate_to or verdict == "TIMEOUT":
                verdict = "TIMEOUT"
            note = "timeout after %.0fs: %s" % (args.per_input_timeout, gate_note or "yepdiff")
        verdict_counts[verdict] = verdict_counts.get(verdict, 0) + 1
        cell["hits"] += 1
        cell["verdicts"][verdict] = cell["verdicts"].get(verdict, 0) + 1
        if gate_to or yto or verdict in ("TIMEOUT", "CRASH", "UNKNOWN"):
            status = "fail"
        elif verdict == "EQUAL" and gate_ok:
            status = "agree"
        elif verdict == "BOTH-ERROR" and gate_ok:
            status = "both-error"
        elif verdict in VERDICTS:
            dev = deviation_matches(deviations, inp["production"], verdict) \
                if not gate_ok else None
            if gate_ok:
                status = "carried"
                note = note or "accepted by the comparator arms/ledger"
            elif dev is not None:
                status = "libyaml-deviation"
                deviations_applied[inp["production"] + "|" + verdict] = dev
                note = dev["cite"]
            else:
                status = "fail"
                note = note or ("%s with fuzz_diff rc %s" % (verdict, gate_rc))
        else:
            status = "fail"
            note = note or ("yepdiff %s rc %s" % (verdict, yrc))
        outcomes[status] += 1

        if status == "fail":
            os.makedirs(failures_dir, exist_ok=True)
            shutil.copyfile(path, os.path.join(failures_dir, inp["file"]))
            with open(os.path.join(failures_dir, inp["file"] + ".stderr.txt"), "w",
                      encoding="utf-8") as f:
                f.write("$ fuzz_diff %s\n# rc=%s%s\n%s\n"
                        % (inp["file"], gate_rc, " (timeout)" if gate_to else "", gate_err))
                f.write("$ yepdiff %s\n# rc=%s%s\n%s\n"
                        % (inp["file"], yrc, " (timeout)" if yto else "", y_out[:20000]))
            failures.append({
                "file": inp["file"], "cell": inp["cell"], "production": inp["production"],
                "context": inp["context"], "verdict": verdict, "fuzz_diff_rc": gate_rc,
                "note": note, "sha256": inp["sha256"],
            })

    for cid, entry in by_cell.items():
        if entry["hits"] > 0:
            covered.add(cid)
            expected = expected_per_cell.get(cid, 0)
            bad = any(fl["cell"] == cid for fl in failures)
            if bad:
                entry["status"] = "fail"
            elif entry["hits"] < expected:
                entry["status"] = "partial"
            else:
                entry["status"] = "ok"
    skipped = outcomes["skipped-budget"]
    uncovered = [c["cell"] for c in matrix if c["id"] not in covered]
    elapsed = time.monotonic() - t0
    result = "PASS" if (not failures and not uncovered and skipped == 0) else "FAIL"
    report = {
        "schema": 1,
        "issue": "#1980",
        "generator": "scripts/gen-grammar-corpus.py",
        "spec": manifest["spec"],
        "seed": args.seed,
        "count": manifest["count"],
        "matrix_cells": len(matrix),
        "cells_covered": len(covered),
        "cells_uncovered": len(uncovered),
        "uncovered": uncovered,
        "inputs_total": len(manifest["inputs"]),
        "inputs_run": sum(outcomes[k] for k in outcomes if k != "skipped-budget"),
        "skipped_budget": skipped,
        "verdicts": verdict_counts,
        "outcomes": outcomes,
        "failures": failures,
        "deviations_applied": sorted(deviations_applied.values(), key=lambda d: d["production"]),
        "cells": [by_cell[c["id"]] for c in matrix],
        "elapsed_secs": round(elapsed, 3),
        "budget_secs": args.budget_secs,
        "per_input_timeout_secs": args.per_input_timeout,
        "fuzz_diff": FUZZ_DIFF,
        "yepdiff": YEPDIFF,
        "result": result,
    }
    write_reports(out_dir, report)

    print("run-grammar-diff: %s — %d inputs, %d/%d cells covered, verdicts %s, "
          "outcomes %s, %.1fs%s"
          % (result, report["inputs_run"], len(covered), len(matrix),
             json.dumps(verdict_counts, sort_keys=True),
             json.dumps(outcomes, sort_keys=True), elapsed,
             (", %d failures" % len(failures)) if failures else ""))
    for fl in failures:
        print("  FAIL %s (%s): %s — %s" % (fl["file"], fl["cell"], fl["verdict"],
                                           fl["note"][:200]))
    if uncovered:
        print("  GAPS: %d uncovered cells (first: %s)" % (len(uncovered), uncovered[0]))
    return 0 if result == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
