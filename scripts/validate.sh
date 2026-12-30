#!/usr/bin/env bash
# validate.sh — the pre-completion sanity gate (TODO.impl/01).
#
# Clean build -> tests -> CLI smoke -> leak check. Run this before claiming
# any work complete. Usage: scripts/validate.sh [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."

BUILD_DIR="${1:-build-validate}"

cmake -B "$BUILD_DIR" -S . -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DYEPTRIS_WARNINGS_AS_ERRORS=ON
cmake --build "$BUILD_DIR"
ctest --test-dir "$BUILD_DIR" --output-on-failure
scripts/cli-smoke.sh "$BUILD_DIR/cli/yeptris"

# Leak gate: macOS leaks(1) when available; valgrind on Linux when available.
OS="$(uname -s)"
SMOKE_DIR="$(mktemp -d)"
SMOKE_IN="$SMOKE_DIR/in.json"
SMOKE_JSON5="$SMOKE_DIR/in.json5"
SMOKE_SCHEMA="$SMOKE_DIR/schema.json"
trap 'rm -rf "$SMOKE_DIR"' EXIT
printf '{"foo":{"bar":[1,2,3]}}\n' > "$SMOKE_IN"
printf '{a: .5, b: [1,],}\n' > "$SMOKE_JSON5"
printf '{"type":"object","required":["foo"]}\n' > "$SMOKE_SCHEMA"
if [ "$OS" = "Darwin" ] && command -v leaks >/dev/null 2>&1; then
    leaks --atExit -- "$BUILD_DIR/cli/yeptris" version >/dev/null
    leaks --atExit -- "$BUILD_DIR/cli/yeptris" query 'foo.bar[1]' "$SMOKE_IN" >/dev/null
    leaks --atExit -- "$BUILD_DIR/cli/yeptris" convert --to json "$SMOKE_IN" >/dev/null
    leaks --atExit -- "$BUILD_DIR/cli/yeptris" convert --from json5 --to json "$SMOKE_JSON5" >/dev/null
    leaks --atExit -- "$BUILD_DIR/cli/yeptris" validate --schema "$SMOKE_SCHEMA" "$SMOKE_IN" >/dev/null
    leaks --atExit -- "$BUILD_DIR/cli/yeptris" fmt "$SMOKE_IN" >/dev/null
elif command -v valgrind >/dev/null 2>&1; then
    valgrind --leak-check=full --error-exitcode=1 \
        "$BUILD_DIR/cli/yeptris" version >/dev/null
    valgrind --leak-check=full --error-exitcode=1 \
        "$BUILD_DIR/cli/yeptris" query 'foo.bar[1]' "$SMOKE_IN" >/dev/null
    valgrind --leak-check=full --error-exitcode=1 \
        "$BUILD_DIR/cli/yeptris" convert --to json "$SMOKE_IN" >/dev/null
    valgrind --leak-check=full --error-exitcode=1 \
        "$BUILD_DIR/cli/yeptris" convert --from json5 --to json "$SMOKE_JSON5" >/dev/null
    valgrind --leak-check=full --error-exitcode=1 \
        "$BUILD_DIR/cli/yeptris" validate --schema "$SMOKE_SCHEMA" "$SMOKE_IN" >/dev/null
    valgrind --leak-check=full --error-exitcode=1 \
        "$BUILD_DIR/cli/yeptris" fmt "$SMOKE_IN" >/dev/null
fi

echo "validate: OK"
