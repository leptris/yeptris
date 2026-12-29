#!/usr/bin/env bash
# run-grammar-nightly.sh — the grammar-derived differential leg (issue
# #1980): build fuzz_diff + yepdiff against the pinned libyaml, generate
# the production x context corpus, and feed it through the DIFFER
# invariant with the hit-count ledger. The workflow runs this script
# (logic in versioned scripts/, workflow steps stay one-liners).
#
# Usage: run-grammar-nightly.sh [seed] [count] [budget-secs]
#   seed    generator seed (default 1980; an input may override: --seed)
#   count   inputs to emit (default 0 = one per matrix cell: full coverage)
#   budget  wall-clock budget in seconds (default 900)
# Environment:
#   YEP_LIBYAML_ROOT  use an existing libyaml checkout (build/libyaml.a)
#                     instead of cloning the pinned revision into deps/
#   YEP_GRAMMAR_BUILD build directory (default build-grammar)
#   YEP_GRAMMAR_OUT   artifact directory (default grammar-out)
set -euo pipefail
cd "$(dirname "$0")/.."

SEED="${1:-${YEP_GRAMMAR_SEED:-1980}}"
COUNT="${2:-${YEP_GRAMMAR_COUNT:-0}}"
BUDGET="${3:-${YEP_GRAMMAR_BUDGET_SECS:-900}}"
BUILD="${YEP_GRAMMAR_BUILD:-build-grammar}"
OUT="${YEP_GRAMMAR_OUT:-grammar-out}"

LIBYAML="${YEP_LIBYAML_ROOT:-deps/libyaml}"
if [ ! -f "$LIBYAML/build/libyaml.a" ]; then
    if [ "${YEP_LIBYAML_ROOT:-}" != "" ]; then
        echo "run-grammar-nightly: YEP_LIBYAML_ROOT=$YEP_LIBYAML_ROOT has no build/libyaml.a" >&2
        exit 2
    fi
    git clone --depth 1 https://github.com/yaml/libyaml deps/libyaml || true
    git -C deps/libyaml fetch --depth 1 origin 90a56d4500aa1a1798514c5cb55c3ad4cb095f94
    git -C deps/libyaml checkout 90a56d4500aa1a1798514c5cb55c3ad4cb095f94
    cmake -B deps/libyaml/build -S deps/libyaml \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
        -DYAML_BUILD_SHARED_LIBS=OFF -DYAML_STATIC_LIB_NAME=yaml
    cmake --build deps/libyaml/build
fi
case "$LIBYAML" in
    /*) ;;
    *) LIBYAML="$(pwd)/$LIBYAML" ;;
esac

cmake -B "$BUILD" -S . -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DYEPTRIS_LIBYAML_ROOT="$LIBYAML" \
    -DYEPTRIS_BUILD_CLI=OFF
cmake --build "$BUILD" --target fuzz_diff yepdiff

python3 scripts/gen-grammar-corpus.py --selftest

ulimit -c 0 || true
python3 scripts/run-grammar-diff.py \
    --build "$BUILD" \
    --seed "$SEED" \
    --count "$COUNT" \
    --budget-secs "$BUDGET" \
    --out "$OUT"

echo "run-grammar-nightly: OK — report at $OUT/report.json and $OUT/report.md"
