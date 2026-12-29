#!/usr/bin/env bash
# consensus-matrix.sh — the cross-implementation YAML consensus matrix (#1954).
#
# Runs every available implementation over the yaml-test-suite snapshot
# inputs and the fuzz corpus, canonicalizes each parse (scalar text,
# collection shape/order, alias resolution; scripts/consensus/canon.h),
# and tabulates where the field disagrees. The gate: yeptris sits on the
# consensus side of every split row, or the row is adjudicated in
# scripts/consensus-matrix-adjudicated.tsv (and the ruling documented in
# docs/CONFORMANCE-ADJUDICATION.md). Any OPEN row exits 1.
#
# Environment (all optional; see docs/CONFORMANCE-ADJUDICATION.md):
#   CONSENSUS_YEPTRIS_BUILD   yeptris build dir (default: <root>/build)
#   CONSENSUS_LIBYAML_ROOT    libyaml checkout (include/ + build/libyaml.a)
#   CONSENSUS_LIBYAML_LIB     override the libyaml archive path
#   CONSENSUS_LIBFYAML_ROOT   libfyaml checkout (include/)
#   CONSENSUS_LIBFYAML_LIB    override the libfyaml archive path
#   CONSENSUS_PYTHON          python3 with ruamel.yaml (default: python3)
#   CONSENSUS_JSYAML          js-yaml module dir/file for node
#   CONSENSUS_OUT             output dir (default: <root>/build/consensus-matrix)
#   CONSENSUS_ADJUDICATED     adjudicated ledger (default: scripts/consensus-matrix-adjudicated.tsv)
#   CONSENSUS_SUITE_DIR       suite snapshot dir (default: test/port/libyaml/snapshots)
#   CONSENSUS_FUZZ_DIR        fuzz corpus dir (default: test/fuzz/corpus/parse)
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"

OUT="${CONSENSUS_OUT:-$ROOT/build/consensus-matrix}"
RES="$OUT/results"
DRV="$OUT/drivers"
LOGS="$OUT/logs"
mkdir -p "$RES" "$DRV" "$LOGS"

YEP_BUILD="${CONSENSUS_YEPTRIS_BUILD:-$ROOT/build}"
SUITE_DIR="${CONSENSUS_SUITE_DIR:-$ROOT/test/port/libyaml/snapshots}"
FUZZ_DIR="${CONSENSUS_FUZZ_DIR:-$ROOT/test/fuzz/corpus/parse}"
PYTHON="${CONSENSUS_PYTHON:-python3}"
ADJUDICATED="${CONSENSUS_ADJUDICATED:-$ROOT/scripts/consensus-matrix-adjudicated.tsv}"
CC="${CC:-cc}"

# ---- manifest: <key>\t<path> per input ---------------------------------
MANIFEST="$OUT/manifest.tsv"
: > "$MANIFEST"
if [ -d "$SUITE_DIR" ]; then
    find "$SUITE_DIR" -maxdepth 1 -type f -name '*.in' | LC_ALL=C sort | while read -r f; do
        name="$(basename "$f" .in)"
        printf 'suite__%s\t%s\n' "$name" "$(cd "$(dirname "$f")" && pwd)/$(basename "$f")" >> "$MANIFEST"
    done
fi
if [ -d "$FUZZ_DIR" ]; then
    # the fuzz corpus carries .bin seeds and extensionless seeds alike
    find "$FUZZ_DIR" -maxdepth 1 -type f | LC_ALL=C sort | while read -r f; do
        name="$(basename "$f")"
        name="${name%.bin}"
        printf 'fuzz__%s\t%s\n' "$name" "$(cd "$(dirname "$f")" && pwd)/$(basename "$f")" >> "$MANIFEST"
    done
fi
if [ ! -s "$MANIFEST" ]; then
    echo "consensus-matrix: no inputs found (run scripts/fetch-corpora.sh?)" >&2
    exit 2
fi
echo "consensus-matrix: $(wc -l < "$MANIFEST" | tr -d ' ') inputs"

RAN=()

# ---- yeptris -----------------------------------------------------------
if [ -f "$YEP_BUILD/src/libyeptris.a" ] && [ -f "$ROOT/scripts/consensus/drv_yeptris.c" ]; then
    "$CC" -O2 -std=c11 -I"$ROOT/src/include" "$ROOT/scripts/consensus/drv_yeptris.c" \
        "$YEP_BUILD/src/libyeptris.a" -lpthread -o "$DRV/drv_yeptris"
    mkdir -p "$RES/yeptris"
    "$DRV/drv_yeptris" "$MANIFEST" "$RES/yeptris" 2> "$LOGS/yeptris.log" || {
        echo "consensus-matrix: drv_yeptris failed" >&2; exit 2; }
    RAN+=("yeptris")
else
    echo "consensus-matrix: yeptris build not found at $YEP_BUILD (set CONSENSUS_YEPTRIS_BUILD)" >&2
    exit 2
fi

# ---- libyaml -----------------------------------------------------------
LIBYAML_ROOT="${CONSENSUS_LIBYAML_ROOT:-}"
LIBYAML_LIB="${CONSENSUS_LIBYAML_LIB:-}"
if [ -z "$LIBYAML_LIB" ] && [ -n "$LIBYAML_ROOT" ] && [ -f "$LIBYAML_ROOT/build/libyaml.a" ]; then
    LIBYAML_LIB="$LIBYAML_ROOT/build/libyaml.a"
fi
if [ -n "$LIBYAML_ROOT" ] && [ -f "$LIBYAML_LIB" ] && [ -f "$LIBYAML_ROOT/include/yaml.h" ]; then
    "$CC" -O2 -std=c11 -I"$LIBYAML_ROOT/include" "$ROOT/scripts/consensus/drv_libyaml.c" \
        "$LIBYAML_LIB" -o "$DRV/drv_libyaml"
    mkdir -p "$RES/libyaml"
    "$DRV/drv_libyaml" "$MANIFEST" "$RES/libyaml" 2> "$LOGS/libyaml.log" || {
        echo "consensus-matrix: drv_libyaml failed" >&2; exit 2; }
    RAN+=("libyaml")
else
    echo "consensus-matrix: libyaml not run (set CONSENSUS_LIBYAML_ROOT)" >&2
fi

# ---- libfyaml ----------------------------------------------------------
LIBFYAML_ROOT="${CONSENSUS_LIBFYAML_ROOT:-}"
LIBFYAML_LIB="${CONSENSUS_LIBFYAML_LIB:-}"
if [ -z "$LIBFYAML_LIB" ] && [ -n "$LIBFYAML_ROOT" ]; then
    LIBFYAML_LIB="$(find "$LIBFYAML_ROOT" -maxdepth 3 -name libfyaml.a 2>/dev/null | head -1 || true)"
fi
if [ -n "$LIBFYAML_ROOT" ] && [ -n "$LIBFYAML_LIB" ] && [ -f "$LIBFYAML_LIB" ] && [ -f "$LIBFYAML_ROOT/include/libfyaml.h" ]; then
    "$CC" -O2 -std=c11 -I"$LIBFYAML_ROOT/include" "$ROOT/scripts/consensus/drv_libfyaml.c" \
        "$LIBFYAML_LIB" -o "$DRV/drv_libfyaml"
    mkdir -p "$RES/libfyaml"
    "$DRV/drv_libfyaml" "$MANIFEST" "$RES/libfyaml" 2> "$LOGS/libfyaml.log" || {
        echo "consensus-matrix: drv_libfyaml failed" >&2; exit 2; }
    RAN+=("libfyaml")
else
    echo "consensus-matrix: libfyaml not run (set CONSENSUS_LIBFYAML_ROOT)" >&2
fi

# ---- psych -------------------------------------------------------------
if command -v ruby >/dev/null 2>&1 && ruby -e 'require "psych"' >/dev/null 2>&1; then
    mkdir -p "$RES/psych"
    ruby "$ROOT/scripts/consensus/drv_psych.rb" "$MANIFEST" "$RES/psych" 2> "$LOGS/psych.log" || {
        echo "consensus-matrix: drv_psych failed" >&2; exit 2; }
    RAN+=("psych")
else
    echo "consensus-matrix: psych not run (ruby/psych unavailable)" >&2
fi

# ---- ruamel ------------------------------------------------------------
if command -v "$PYTHON" >/dev/null 2>&1 && "$PYTHON" -c 'import ruamel.yaml' >/dev/null 2>&1; then
    mkdir -p "$RES/ruamel"
    "$PYTHON" "$ROOT/scripts/consensus/drv_ruamel.py" "$MANIFEST" "$RES/ruamel" 2> "$LOGS/ruamel.log" || {
        echo "consensus-matrix: drv_ruamel failed" >&2; exit 2; }
    RAN+=("ruamel")
else
    echo "consensus-matrix: ruamel not run (python3 -m pip install ruamel.yaml)" >&2
fi

# ---- js-yaml -----------------------------------------------------------
if command -v node >/dev/null 2>&1 && \
   CONSENSUS_JSYAML="${CONSENSUS_JSYAML:-}" node -e '
       const y = require(process.env.CONSENSUS_JSYAML || "js-yaml");
       if (typeof y.loadAll !== "function") process.exit(1);' >/dev/null 2>&1; then
    mkdir -p "$RES/js-yaml"
    CONSENSUS_JSYAML="${CONSENSUS_JSYAML:-}" node "$ROOT/scripts/consensus/drv_jsyaml.js" \
        "$MANIFEST" "$RES/js-yaml" 2> "$LOGS/js-yaml.log" || {
        echo "consensus-matrix: drv_jsyaml failed" >&2; exit 2; }
    RAN+=("js-yaml")
else
    echo "consensus-matrix: js-yaml not run (npm install js-yaml; set CONSENSUS_JSYAML)" >&2
fi

if [ "${#RAN[@]}" -lt 2 ]; then
    echo "consensus-matrix: need at least two implementations (ran: ${RAN[*]:-none})" >&2
    exit 2
fi

IMPLS="$(IFS=,; echo "${RAN[*]}")"
echo "consensus-matrix: implementations: $IMPLS"

set +e
"$PYTHON" "$ROOT/scripts/consensus/tabulate.py" \
    --manifest "$MANIFEST" \
    --results "$RES" \
    --impls "$IMPLS" \
    --adjudicated "$ADJUDICATED" \
    --out-tsv "$OUT/consensus-matrix.tsv" \
    --out-md "$OUT/consensus-matrix.md"
rc=$?
set -e
echo "consensus-matrix: wrote $OUT/consensus-matrix.md and $OUT/consensus-matrix.tsv"
exit "$rc"
