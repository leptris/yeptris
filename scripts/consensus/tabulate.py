#!/usr/bin/env python3
"""tabulate.py — consensus-matrix tabulation for scripts/consensus-matrix.sh.

Reads the per-implementation driver outputs (one .canon or .reject file
per input key) and writes:
  - consensus-matrix.tsv — the full per-input table (every row)
  - consensus-matrix.md  — the summary + every split row
Exit 0 when no OPEN (unadjudicated, off-consensus) row exists; 1
otherwise. See docs/CONFORMANCE-ADJUDICATION.md for the ruling space and
the method.
"""

import argparse
import fnmatch
import hashlib
import os
import sys

MISSING = "-"
REJECT = "REJECT"


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()[:10]


def verdict(results_dir, key):
    canon = os.path.join(results_dir, key + ".canon")
    if os.path.exists(canon):
        return digest(canon)
    reject = os.path.join(results_dir, key + ".reject")
    if os.path.exists(reject):
        return REJECT
    return MISSING


def adjudication_for(key, adjudicated):
    if key in adjudicated:
        return adjudicated[key]
    for pattern, reason in adjudicated.items():
        if any(ch in pattern for ch in "*?[") and fnmatch.fnmatchcase(key, pattern):
            return reason
    return ""


def load_adjudicated(path):
    adj = {}
    if not path or not os.path.exists(path):
        return adj
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            key, _, reason = line.partition("\t")
            adj[key] = reason.strip() or "adjudicated"
    return adj


def load_manifest(path):
    rows = []
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if not line:
                continue
            key, _, src = line.partition("\t")
            rows.append((key, src))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--results", required=True, help="dir containing <impl>/ subdirs")
    ap.add_argument("--impls", required=True, help="comma-separated implementation list")
    ap.add_argument("--adjudicated", default="")
    ap.add_argument("--out-tsv", required=True)
    ap.add_argument("--out-md", required=True)
    args = ap.parse_args()

    impls = [s for s in args.impls.split(",") if s]
    if "yeptris" not in impls:
        sys.exit("tabulate: the yeptris column is required")
    manifest = load_manifest(args.manifest)
    adjudicated = load_adjudicated(args.adjudicated)

    rows = []
    for key, _src in manifest:
        vs = {impl: verdict(os.path.join(args.results, impl), key) for impl in impls}
        present = [v for v in vs.values() if v != MISSING]
        groups = {}
        for v in present:
            groups.setdefault(v, 0)
            groups[v] += 1
        consensus_value = None
        consensus_count = 0
        if groups:
            ordered = sorted(groups.items(), key=lambda kv: kv[1], reverse=True)
            top, count = ordered[0]
            second = ordered[1][1] if len(ordered) > 1 else 0
            if count > second:
                consensus_value, consensus_count = top, count
        y = vs.get("yeptris", MISSING)
        adj_reason = adjudication_for(key, adjudicated)
        if y == MISSING:
            status = "NO-YEPTRIS"
        elif consensus_value is not None and y == consensus_value:
            status = "CONSENSUS"
        elif adj_reason:
            status = "ADJUDICATED"
        else:
            status = "OPEN"
        rows.append(
            {
                "key": key,
                "verdicts": vs,
                "groups": groups,
                "consensus_value": consensus_value,
                "consensus_count": consensus_count,
                "status": status,
                "reason": adj_reason,
            }
        )

    counts = {}
    for r in rows:
        counts[r["status"]] = counts.get(r["status"], 0) + 1
    split_rows = [r for r in rows if len(r["groups"]) > 1 or r["status"] != "CONSENSUS"]
    # rows where at least two distinct outcomes exist among the ran impls
    disagreement_rows = [r for r in rows if len(r["groups"]) > 1]

    os.makedirs(os.path.dirname(os.path.abspath(args.out_tsv)), exist_ok=True)
    with open(args.out_tsv, "w", encoding="utf-8") as f:
        f.write("\t".join(["key", "status", "consensus_count"] + impls + ["adjudication"]) + "\n")
        for r in rows:
            cells = [r["key"], r["status"], str(r["consensus_count"])]
            for impl in impls:
                v = r["verdicts"][impl]
                cells.append(REJECT if v == REJECT else v)
            cells.append(r["reason"])
            f.write("\t".join(cells) + "\n")

    with open(args.out_md, "w", encoding="utf-8") as f:
        f.write("# Consensus matrix — yeptris vs the YAML field\n\n")
        f.write(f"Inputs: **{len(rows)}** (yaml-test-suite snapshots + fuzz corpus)\n\n")
        f.write("Implementations: " + ", ".join(f"`{i}`" for i in impls) + "\n\n")
        f.write(
            f"Verdicts: **CONSENSUS** {counts.get('CONSENSUS', 0)} · "
            f"**ADJUDICATED** {counts.get('ADJUDICATED', 0)} · "
            f"**OPEN** {counts.get('OPEN', 0)} · "
            f"**NO-YEPTRIS** {counts.get('NO-YEPTRIS', 0)}\n\n"
        )
        f.write(
            "The canonical model is the YAML representation graph's semantic\n"
            "content (scalar text verbatim, collection shape/order, aliases\n"
            "resolved, a cycle marked `C`); see scripts/consensus/canon.h.\n"
            "A cell is a short digest of that canonical text, or `REJECT` for\n"
            "a parse error, or `-` when the implementation was not run.\n\n"
        )
        f.write("## Split rows (implementations disagree)\n\n")
        f.write("| input | " + " | ".join(impls) + " | status | adjudication |\n")
        f.write("|---|" + "---|" * (len(impls) + 2) + "\n")
        for r in disagreement_rows:
            cells = [r["key"]]
            for impl in impls:
                v = r["verdicts"][impl]
                if v == MISSING:
                    cells.append(MISSING)
                elif v == REJECT:
                    cells.append(REJECT)
                else:
                    cells.append(v)
            cells.append(r["status"])
            cells.append(r["reason"].replace("|", "/"))
            f.write("| " + " | ".join(cells) + " |\n")
        if not disagreement_rows:
            f.write("| (none) |" + " |" * (len(impls) + 1) + "\n")
        f.write("\n## Method\n\n")
        f.write(
            "- Driver sources: `scripts/consensus/drv_*`; orchestration:\n"
            "  `scripts/consensus-matrix.sh`; adjudicated rows live in\n"
            "  `scripts/consensus-matrix-adjudicated.tsv` and cite\n"
            "  `docs/CONFORMANCE-ADJUDICATION.md`.\n"
            "- CONSENSUS: yeptris's verdict equals the unique largest group\n"
            "  among the ran implementations. ADJUDICATED: split row whose\n"
            "  input is in the adjudicated ledger. OPEN: split row needing a\n"
            "  ruling — the gate fails on any OPEN row.\n"
        )

    open_rows = [r for r in rows if r["status"] == "OPEN"]
    print(
        f"consensus-matrix: {len(rows)} inputs, {len(disagreement_rows)} split, "
        f"{counts.get('CONSENSUS', 0)} consensus, {counts.get('ADJUDICATED', 0)} adjudicated, "
        f"{len(open_rows)} open"
    )
    for r in open_rows[:40]:
        cells = " ".join(f"{i}={r['verdicts'][i]}" for i in impls)
        print(f"  OPEN {r['key']}: {cells}")
    if len(open_rows) > 40:
        print(f"  ... {len(open_rows) - 40} more open rows (see consensus-matrix.tsv)")
    return 1 if open_rows else 0


if __name__ == "__main__":
    sys.exit(main())
