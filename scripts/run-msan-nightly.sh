#!/usr/bin/env bash
# run-msan-nightly.sh — the MemorySanitizer leg of the nightly (issue
# #1955): build the parse/emit/events libFuzzer harnesses with clang
# under -fsanitize=memory and run each for a bounded budget over the
# seed corpus. Linux x86_64 only (the MSan runtime's interceptors are
# platform-specific); the workflow installs clang + ninja.
#
# Usage: run-msan-nightly.sh [build-dir] [seconds-per-harness]
set -euo pipefail
cd "$(dirname "$0")/.."

BUILD="${1:-build-msan}"
SECS="${2:-${YEP_MSAN_SECS:-60}}"
HARNESSES="${YEP_MSAN_HARNESSES:-fuzz_parse_lf fuzz_roundtrip_lf fuzz_feed_lf}"

cmake -B "$BUILD" -S . -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DYEPTRIS_ENABLE_FUZZING=ON \
    -DYEPTRIS_ENABLE_MSAN=ON \
    -DYEPTRIS_BUILD_CLI=OFF

# Only the three harnesses are built: test_unit links an uninstrumented
# GTest/libstdc++ (MSan would report its shadows), so the leg builds
# the C harness targets alone.
cmake --build "$BUILD" --target $HARNESSES

CORPUS="$BUILD/msan-corpus"
rm -rf "$CORPUS"
mkdir -p "$CORPUS"
python3 scripts/gen-fuzz-corpus.py "$CORPUS"
if [ -d test/port/libyaml/snapshots ]; then
    cp test/port/libyaml/snapshots/*.in "$CORPUS"/ 2>/dev/null || true
fi
if [ -d test/fuzz/corpus/parse ]; then
    cp test/fuzz/corpus/parse/* "$CORPUS"/ 2>/dev/null || true
fi

export MSAN_OPTIONS="${MSAN_OPTIONS:-halt_on_error=1:exit_code=77}"
ulimit -s 32768 || true

for h in $HARNESSES; do
    echo "::group::msan $h"
    "./$BUILD/test/$h" -max_total_time="$SECS" -timeout=5 -rss_limit_mb=4096 "$CORPUS"
    echo "::endgroup::"
done

echo "run-msan-nightly: OK"
