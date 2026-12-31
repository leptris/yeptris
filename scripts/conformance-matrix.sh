#!/usr/bin/env bash
# conformance-matrix.sh — the published conformance matrix (#2019).
#
# Runs the three-axis yaml-test-suite matrix (test_conformance_matrix)
# and every differential / vector gate the build carries, and writes a
# machine-readable aggregate plus a human summary:
#
#   $OUT/report.json       aggregate (every gate: name, state, summary)
#   $OUT/report.md         human summary table
#   $OUT/yaml-matrix.json  the three-axis per-case rows (baseline format)
#   $OUT/yaml-matrix.md    the three-axis summary + failing cases
#   $OUT/logs/<gate>.log   each gate's full output
#
# The YAML matrix is gated against the committed baseline
# test/conformance/matrix-baseline.json: a case that passed before must
# not regress (exit 1 names the case and axis). Pass --update-baseline
# to ratchet the baseline to the current run — new passes enter it.
#
# Every other gate is its own driver: an absent corpus (fetched by
# scripts/fetch-corpora.sh) or an unbuilt binary is reported as
# "skip", never failed. The differential corpora and what each gate
# measures are documented in docs/CONFORMANCE-MATRIX.md.
#
# Environment:
#   CONFORMANCE_BUILD  build dir (default: <root>/build)
#   CONFORMANCE_OUT    output dir (default: <build>/conformance-matrix)
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
BUILD="${CONFORMANCE_BUILD:-$ROOT/build}"
OUT="${CONFORMANCE_OUT:-$BUILD/conformance-matrix}"
DATA="$ROOT/test/conformance/data"
SNAP="$ROOT/test/port/libyaml/snapshots"
LEDGER="$ROOT/test/port/libyaml/ledger.txt"
BASELINE="$ROOT/test/conformance/matrix-baseline.json"

UPDATE=0
for arg in "$@"; do
    case "$arg" in
    --update-baseline) UPDATE=1 ;;
    -h | --help)
        sed -n '2,28p' "$0" | sed 's/^# \{0,1\}//'
        exit 0
        ;;
    *)
        echo "conformance-matrix: unknown argument '$arg'" >&2
        exit 2
        ;;
    esac
done

case "$BUILD" in /*) ;; *) BUILD="$ROOT/$BUILD" ;; esac
case "$OUT" in /*) ;; *) OUT="$ROOT/$OUT" ;; esac
mkdir -p "$OUT" "$OUT/logs"
GATES="$OUT/gates.tsv"
: >"$GATES"

TIMEOUT_BIN=""
if command -v timeout >/dev/null 2>&1; then
    TIMEOUT_BIN="timeout"
fi

VERSION="unknown"
if [ -f "$BUILD/generated/yeptris/version.h" ]; then
    VERSION=$(sed -n 's/^#define YEPTRIS_VERSION_STRING "\(.*\)"/\1/p' \
        "$BUILD/generated/yeptris/version.h" | head -1)
    [ -n "$VERSION" ] || VERSION="unknown"
fi

# 0 while every gate passed; 1 once any gate fails.
RC=0

record() { # name state exit summary
    printf '%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$4" >>"$GATES"
}

run_gate() { # name log summary_regex cmd...
    local name="$1" log="$2" pat="$3"
    shift 3
    local rc=0
    (
        ulimit -c 0 2>/dev/null || true
        cd "$OUT" || exit 2
        if [ -n "$TIMEOUT_BIN" ]; then
            "$TIMEOUT_BIN" 600 "$@"
        else
            "$@"
        fi
    ) >"$log" 2>&1 || rc=$?
    local summary
    summary=$(grep -E "$pat" "$log" | tail -1 | tr '\t' ' ' || true)
    [ -n "$summary" ] || summary="(no summary line)"
    if [ "$rc" -eq 0 ]; then
        record "$name" pass "$rc" "$summary"
    elif [ "$rc" -eq 77 ]; then
        record "$name" skip "$rc" "$summary"
    else
        record "$name" fail "$rc" "$summary"
        RC=1
    fi
}

# maybe_gate name log summary_regex corpus_dir binary [args...]
# Empty corpus_dir = no corpus prerequisite (checked-in fixtures). An
# absent corpus or an unbuilt binary records a skip and moves on.
maybe_gate() {
    local name="$1" log="$2" pat="$3" corpus="$4"
    shift 4
    local bin="$1"
    if [ ! -x "$bin" ]; then
        record "$name" skip "-" "binary not built: ${bin#"$BUILD"/}"
        return
    fi
    if [ -n "$corpus" ] && [ ! -d "$corpus" ]; then
        record "$name" skip "-" "corpus absent: ${corpus#"$ROOT"/} (scripts/fetch-corpora.sh)"
        return
    fi
    run_gate "$name" "$log" "$pat" "$@"
}

# ---- 1. the three-axis YAML matrix (the ratchet gate) -------------------
if [ ! -x "$BUILD/test_conformance_matrix" ]; then
    record yaml-matrix skip "-" "binary not built: test_conformance_matrix"
elif [ ! -d "$DATA/yaml-test-suite/src" ]; then
    record yaml-matrix skip "-" \
        "corpus absent: test/conformance/data/yaml-test-suite/src (scripts/fetch-corpora.sh)"
else
    m_args=("$DATA/yaml-test-suite/src" --baseline "$BASELINE"
        --report-json "$OUT/yaml-matrix.json" --report-md "$OUT/yaml-matrix.md")
    if [ "$UPDATE" -eq 1 ]; then
        m_args+=(--update-baseline "$BASELINE")
    fi
    run_gate yaml-matrix "$OUT/logs/yaml-matrix.log" '^conformance-matrix: ' \
        "$BUILD/test_conformance_matrix" "${m_args[@]}"
fi

# ---- 2. YAML differential corpora --------------------------------------
maybe_gate yaml-psych-pure "$OUT/logs/yaml-psych-pure.log" '^conformance: ' \
    "$DATA/psych-pure" "$BUILD/test_conformance" "$DATA/psych-pure"
maybe_gate yaml-libyaml-diff "$OUT/logs/yaml-libyaml-diff.log" '^libyaml differential: ' \
    "$SNAP" "$BUILD/test/test_libyaml_diff" "$SNAP" "$LEDGER"
maybe_gate yaml-events-crosscheck "$OUT/logs/yaml-events-crosscheck.log" '^events crosscheck: ' \
    "$SNAP" "$BUILD/test/test_events_crosscheck" "$SNAP"
maybe_gate yaml-emit-diff "$OUT/logs/yaml-emit-diff.log" '^emitter differential: ' \
    "$SNAP" "$BUILD/test/test_emit_diff" "$SNAP" "$LEDGER"
maybe_gate yaml-flow-direct-diff "$OUT/logs/yaml-flow-direct-diff.log" '^flow-direct-diff: ' \
    "$DATA/yaml-test-suite/src" "$BUILD/test/flow_direct_diff" "$DATA/yaml-test-suite/src" \
    "$DATA/psych-pure" "$SNAP"
maybe_gate yaml-block-pair-diff "$OUT/logs/yaml-block-pair-diff.log" '^block-pair-diff: ' \
    "$DATA/yaml-test-suite/src" "$BUILD/test/block_pair_diff" "$DATA/yaml-test-suite/src" \
    "$DATA/psych-pure" "$SNAP"

# ---- 3. JSON suites -----------------------------------------------------
maybe_gate json-suite "$OUT/logs/json-suite.log" '^json suite: ' \
    "$DATA/json-test-suite/test_parsing" "$BUILD/test/test_jsonsuite" \
    "$DATA/json-test-suite/test_parsing" "$ROOT/test/flow/jsonsuite-expected.txt"
maybe_gate json-suite-strict "$OUT/logs/json-suite-strict.log" '^json suite: ' \
    "$DATA/json-test-suite/test_parsing" "$BUILD/test/test_jsonsuite" --strict \
    "$DATA/json-test-suite/test_parsing" "$ROOT/test/flow/jsonsuite-expected.txt"
maybe_gate json-events-suite "$OUT/logs/json-events-suite.log" '^json events suite: ' \
    "$DATA/json-test-suite/test_parsing" "$BUILD/test/json_events_suite" \
    "$DATA/json-test-suite/test_parsing"
maybe_gate json-tape-diff "$OUT/logs/json-tape-diff.log" '^tape-diff: ' \
    "$DATA/json-test-suite/test_parsing" "$BUILD/test/tape_diff" \
    "$DATA/json-test-suite/test_parsing"
maybe_gate json-schema-suite "$OUT/logs/json-schema-suite.log" '^== TOTAL: ' \
    "" "$BUILD/test/test_jsonschema_suite" \
    "$ROOT/test/conformance/jsonschema/carries.txt" "$ROOT/test/conformance/jsonschema/tests"

# ---- 4. TOML / JSON5 / CBOR / MessagePack --------------------------------
maybe_gate toml-suite "$OUT/logs/toml-suite.log" '^toml-suite: ' \
    "$DATA/toml-test/tests" "$BUILD/test/toml_suite" "$DATA/toml-test/tests"
maybe_gate json5-suite "$OUT/logs/json5-suite.log" '^json5-suite: ' \
    "$DATA/json5-tests" "$BUILD/test/json5_suite" "$DATA/json5-tests"
maybe_gate cbor-rfc8949 "$OUT/logs/cbor-rfc8949.log" '^fuzz_cbor: ' \
    "$ROOT/test/fuzz/corpus/cbor" "$BUILD/test/fuzz_cbor" "$ROOT/test/fuzz/corpus/cbor"
maybe_gate msgpack-corpus "$OUT/logs/msgpack-corpus.log" '^fuzz_msgpack: ' \
    "$ROOT/test/fuzz/corpus/msgpack" "$BUILD/test/fuzz_msgpack" "$ROOT/test/fuzz/corpus/msgpack"

# The Googletest vector pins (RFC 8949 Appendix A/F/canonical, MessagePack
# spec/canonical, JSON-Schema draft 2020-12 corpus) ride test_unit.
if [ -x "$BUILD/test/test_unit" ]; then
    run_gate cbor-vectors "$OUT/logs/cbor-vectors.log" '^\[  PASSED  \]' \
        "$BUILD/test/test_unit" --gtest_filter='Cbor.*:CborEncode.*:CborDiag.*:CborDiagParse.*:CborSeq.*:CborSax.*:CborMarshal.*'
    run_gate msgpack-vectors "$OUT/logs/msgpack-vectors.log" '^\[  PASSED  \]' \
        "$BUILD/test/test_unit" --gtest_filter='MsgPack*.*'
    if [ -d "$DATA/json-schema-test-suite" ]; then
        run_gate jsonschema-corpus "$OUT/logs/jsonschema-corpus.log" '^\[  PASSED  \]' \
            "$BUILD/test/test_unit" --gtest_filter='JsonSchemaCorpus.*'
    else
        record jsonschema-corpus skip "-" \
            "corpus absent: test/conformance/data/json-schema-test-suite (scripts/fetch-corpora.sh)"
    fi
else
    record cbor-vectors skip "-" "binary not built: test/test_unit"
    record msgpack-vectors skip "-" "binary not built: test/test_unit"
    record jsonschema-corpus skip "-" "binary not built: test/test_unit"
fi

# ---- aggregate report -----------------------------------------------------

json_escape() {
    sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' | tr -d '\r'
}

{
    echo "{"
    echo "  \"suite\": \"yeptris conformance matrix\","
    echo "  \"version\": \"$VERSION\","
    echo "  \"baseline\": \"test/conformance/matrix-baseline.json\","
    echo "  \"gates\": ["
    first=1
    while IFS=$'\t' read -r name state code summary; do
        sep=","
        if [ "$first" -eq 1 ]; then
            sep=""
            first=0
        fi
        es_name=$(printf '%s' "$name" | json_escape)
        es_summary=$(printf '%s' "$summary" | json_escape)
        printf '    %s{"name": "%s", "state": "%s", "exit": "%s", "summary": "%s"}\n' \
            "$sep" "$es_name" "$state" "$code" "$es_summary"
    done <"$GATES"
    echo "  ]"
    echo "}"
} >"$OUT/report.json"

{
    echo "# Conformance matrix — v$VERSION"
    echo
    echo "Generated by \`scripts/conformance-matrix.sh\`; see"
    echo "\`docs/CONFORMANCE-MATRIX.md\` for what each gate measures and how"
    echo "to reproduce it."
    echo
    echo "| gate | state | summary |"
    echo "|---|---|---|"
    while IFS=$'\t' read -r name state code summary; do
        md_summary=$(printf '%s' "$summary" | tr '\t|' '  ')
        printf '| %s | %s | %s |\n' "$name" "$state" "$md_summary"
    done <"$GATES"
    echo
    echo "The three-axis YAML matrix (per-case rows, failing cases):"
    echo "\`yaml-matrix.json\` / \`yaml-matrix.md\`."
} >"$OUT/report.md"

cat "$OUT/report.md"
echo
echo "conformance-matrix: report at $OUT/report.json"
exit "$RC"
