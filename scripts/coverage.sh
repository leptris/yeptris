#!/usr/bin/env bash
# coverage.sh — the source-based coverage report + floor gate (yeptris
# issue #1982).
#
# One command: configure an instrumented clang build (libFuzzer harnesses
# ride YEPTRIS_ENABLE_FUZZING so the *_lf corpus walkers exist), run the
# unit suite and the *_lf harnesses once over every corpus, merge the
# profiles, export per-binary LCOV, and hand the merged line/function
# truth to scripts/coverage-report.py — which writes
# coverage-summary.json + coverage-table.txt and enforces
# scripts/coverage-floor.json.
#
# Usage: coverage.sh [--no-floor] [build-dir]
#
# Environment: COVERAGE_CC / COVERAGE_CXX (clang driver; the ambient CC/CXX
# values are ignored — gcc has no source-based coverage), LLVM_COV /
# LLVM_PROFDATA (default: found on PATH or /opt/homebrew/opt/llvm/bin,
# /usr/lib/llvm-*/bin), COVERAGE_JOBS (build parallelism),
# COVERAGE_FUZZ_RUNS (libFuzzer -runs, default 0 = walk each corpus input
# once, no mutation), COVERAGE_SKIP_FUZZ=1 (unit suite only).
#
# The conformance corpora are read from test/conformance/data when
# present (scripts/fetch-corpora.sh); the union seed corpus is assembled
# under the build dir so the source tree is never written.
set -euo pipefail
cd "$(dirname "$0")/.."

NO_FLOOR=0
BUILD_ARG=""
for arg in "$@"; do
    case "$arg" in
        --no-floor) NO_FLOOR=1 ;;
        -h|--help)
            sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        -*) echo "coverage: unknown option $arg" >&2; exit 2 ;;
        *) BUILD_ARG="$arg" ;;
    esac
done

BUILD="${BUILD_ARG:-${COVERAGE_BUILD_DIR:-build-coverage}}"
OUT="$BUILD/coverage"
PROF="$BUILD/profraw"
LCOV_DIR="$OUT/lcov"
CORPUS="$BUILD/corpus-union"
RUNS="${COVERAGE_FUZZ_RUNS:-0}"
JOBS="${COVERAGE_JOBS:-$( (command -v nproc >/dev/null && nproc) || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"

first_existing() {
    for p in "$@"; do
        if [ -n "$p" ] && [ -x "$p" ]; then
            echo "$p"
            return 0
        fi
    done
    return 1
}

CC_BIN="${COVERAGE_CC:-$(command -v clang || true)}"
CXX_BIN="${COVERAGE_CXX:-$(command -v clang++ || true)}"
PROFDATA="${LLVM_PROFDATA:-$(first_existing "$(command -v llvm-profdata || true)" \
    /opt/homebrew/opt/llvm/bin/llvm-profdata \
    $(ls -d /usr/lib/llvm-*/bin/llvm-profdata 2>/dev/null | sort -V -r) || true)}"
COV="${LLVM_COV:-$(first_existing "$(command -v llvm-cov || true)" \
    /opt/homebrew/opt/llvm/bin/llvm-cov \
    $(ls -d /usr/lib/llvm-*/bin/llvm-cov 2>/dev/null | sort -V -r) || true)}"
if [ -z "$CC_BIN" ] || [ -z "$CXX_BIN" ]; then
    echo "coverage: clang/clang++ not found (set CC/CXX)" >&2
    exit 2
fi
if [ -z "$PROFDATA" ] || [ -z "$COV" ]; then
    echo "coverage: llvm-profdata/llvm-cov not found (set LLVM_PROFDATA/LLVM_COV)" >&2
    exit 2
fi

echo "coverage: cc=$CC_BIN profdata=$PROFDATA cov=$COV build=$BUILD jobs=$JOBS"

# A build dir configured with another compiler cannot be reconfigured in
# place: start its cache fresh when the recorded C compiler differs.
FRESH=""
if [ -f "$BUILD/CMakeCache.txt" ]; then
    CC_REAL="$(cd "$(dirname "$CC_BIN")" && pwd -P)/$(basename "$CC_BIN")"
    if ! grep -q "^CMAKE_C_COMPILER:.*=\($CC_BIN\|$CC_REAL\)\$" "$BUILD/CMakeCache.txt"; then
        echo "coverage: $BUILD was configured with another compiler — cmake --fresh"
        FRESH="--fresh"
    fi
fi

cmake $FRESH -B "$BUILD" -S . -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER="$CC_BIN" \
    -DCMAKE_CXX_COMPILER="$CXX_BIN" \
    -DCMAKE_C_FLAGS="-fprofile-instr-generate -fcoverage-mapping" \
    -DCMAKE_CXX_FLAGS="-fprofile-instr-generate -fcoverage-mapping" \
    -DYEPTRIS_ENABLE_FUZZING=ON \
    -DYEPTRIS_BUILD_TESTING=ON \
    -DYEPTRIS_BUILD_CLI=OFF

FUZZ_HARNESSES="fuzz_parse_lf fuzz_roundtrip_lf fuzz_feed_lf fuzz_transcode_lf fuzz_cbor_lf fuzz_marshal_lf fuzz_validate_lf fuzz_batch_lf fuzz_json_patch_lf fuzz_schema_compile_lf fuzz_json_events_lf"
TARGETS="test_unit $FUZZ_HARNESSES"
cmake --build "$BUILD" -j "$JOBS" --target $TARGETS

rm -rf "$PROF" "$LCOV_DIR"
mkdir -p "$PROF" "$LCOV_DIR"

# ---- the corpora ---------------------------------------------------------
# The union seed corpus is the nightly's: the generated grammar seeds, the
# libyaml snapshots, the committed parse corpus, and the conformance
# corpora when fetched. Each harness also walks its own committed corpus
# directory below.
rm -rf "$CORPUS"
mkdir -p "$CORPUS"
python3 scripts/gen-fuzz-corpus.py "$CORPUS"
if [ -d test/port/libyaml/snapshots ]; then
    cp test/port/libyaml/snapshots/*.in "$CORPUS"/ 2>/dev/null || true
fi
if [ -d test/fuzz/corpus/parse ]; then
    cp test/fuzz/corpus/parse/* "$CORPUS"/ 2>/dev/null || true
fi
if [ -d test/conformance/data/yaml-test-suite ]; then
    find test/conformance/data/yaml-test-suite -name '*.yaml' -exec cp {} "$CORPUS"/ \; 2>/dev/null || true
else
    echo "coverage: note: yaml-test-suite not fetched (scripts/fetch-corpora.sh) — union seed is smaller"
fi
if [ -d test/conformance/data/json-test-suite ]; then
    find test/conformance/data/json-test-suite/test_parsing -name '*.json' -exec cp {} "$CORPUS"/ \; 2>/dev/null || true
fi
echo "coverage: union corpus $(ls "$CORPUS" | wc -l | tr -d ' ') inputs"

# ---- run the instrumented binaries --------------------------------------
export LLVM_PROFILE_FILE="$PROF/%p-%m.profraw"
ulimit -s 32768 || true

echo "coverage: test_unit (gtest)"
"./$BUILD/test/test_unit" --gtest_brief=1

run_fuzz() {
    local h="$1"
    shift
    local dirs=()
    for d in "$@"; do
        if [ -d "$d" ]; then
            dirs+=("$d")
        fi
    done
    if [ "${#dirs[@]}" -eq 0 ]; then
        echo "coverage: $h skipped (no corpus directory)"
        return 0
    fi
    echo "coverage: $h -runs=$RUNS ${dirs[*]}"
    "./$BUILD/test/$h" -runs="$RUNS" -timeout=5 -rss_limit_mb=4096 -artifact_prefix="$PROF/" "${dirs[@]}"
}

if [ "${COVERAGE_SKIP_FUZZ:-0}" != "1" ]; then
    run_fuzz fuzz_parse_lf "$CORPUS" test/fuzz/corpus/parse
    run_fuzz fuzz_roundtrip_lf "$CORPUS" test/fuzz/corpus/roundtrip
    run_fuzz fuzz_feed_lf "$CORPUS" test/fuzz/corpus/feed
    run_fuzz fuzz_transcode_lf "$CORPUS"
    run_fuzz fuzz_batch_lf "$CORPUS"
    run_fuzz fuzz_cbor_lf test/fuzz/corpus/cbor
    run_fuzz fuzz_marshal_lf test/fuzz/corpus/marshal
    run_fuzz fuzz_validate_lf test/fuzz/corpus/validate
    run_fuzz fuzz_json_patch_lf test/fuzz/corpus/json_patch
    run_fuzz fuzz_schema_compile_lf test/fuzz/corpus/schema_compile
    run_fuzz fuzz_json_events_lf "$CORPUS" test/fuzz/corpus/parse test/conformance/data/json-test-suite/test_parsing
fi

profraws=("$PROF"/*.profraw)
if [ ! -e "${profraws[0]}" ]; then
    echo "coverage: no profraw files written" >&2
    exit 2
fi
echo "coverage: $(ls "$PROF"/*.profraw | wc -l | tr -d ' ') profraw files"

"$PROFDATA" merge -sparse "$PROF"/*.profraw -o "$OUT/coverage.profdata"

lcovs=()
for b in test_unit $FUZZ_HARNESSES; do
    bin="$BUILD/test/$b"
    if [ ! -x "$bin" ]; then
        continue
    fi
    "$COV" export -format=lcov -instr-profile="$OUT/coverage.profdata" "$bin" >"$LCOV_DIR/$b.lcov"
    lcovs+=("$LCOV_DIR/$b.lcov")
done

report_args=(--out-dir "$OUT" --prefix src/yeptris/)
if [ "$NO_FLOOR" != "1" ]; then
    report_args+=(--floor scripts/coverage-floor.json)
fi
python3 scripts/coverage-report.py "${report_args[@]}" "${lcovs[@]}"

echo "coverage: report -> $OUT/coverage-summary.json, $OUT/coverage-table.txt"
