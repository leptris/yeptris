#!/usr/bin/env bash
# abi-gate.sh — the libabigail ABI gate (issue #1956).
#
# Mechanically enforces the append-only ABI law (docs/ABI.md): build
# the shared library at the base ref (default: the latest reachable
# release tag) and at HEAD with debug info, fail on any removed or
# changed exported symbol, any incompatible type change, or any struct
# layout change that is not an end-appended field (the size-versioned
# options law). Added exports are legal (--no-added-syms).
#
# Usage:
#   scripts/abi-gate.sh [base-ref]
#   scripts/abi-gate.sh --selftest
#
# Exit codes: 0 clean, 1 ABI violation, 2 setup/usage error.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
SUPPR="$ROOT/scripts/abi-suppressions.txt"

# The scratch dir is cleaned by ONE EXIT trap over a global. A RETURN
# trap set inside a function stays armed after it returns and fires
# again when the caller returns — at which point the function's local
# is out of scope and `set -u` aborts the script ("tmp: unbound
# variable", the ubuntu-26.04 run that caught this).
ABI_TMP=""
cleanup_tmp() {
    if [ -n "${ABI_TMP:-}" ]; then
        rm -rf "$ABI_TMP"
    fi
}
trap cleanup_tmp EXIT

need_abidiff() {
    if ! command -v abidiff >/dev/null 2>&1; then
        echo "abi-gate: abidiff not found (Ubuntu: sudo apt-get install -y abigail-tools; libabigail-tools before the rename)" >&2
        exit 2
    fi
    if ! command -v nm >/dev/null 2>&1; then
        echo "abi-gate: nm (binutils) not found" >&2
        exit 2
    fi
}

run_abidiff() { # base-so head-so
    abidiff --no-added-syms --suppressions "$SUPPR" "$1" "$2"
}

build_shared() { # src-dir build-dir -> echoes the .so path
    local src="$1" bdir="$2" so
    cmake -B "$bdir" -S "$src" -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DYEPTRIS_ENABLE_LTO=OFF \
        -DBUILD_TESTING=OFF \
        -DYEPTRIS_BUILD_CLI=OFF \
        -DYEPTRIS_BUILD_STATIC=OFF \
        -DYEPTRIS_BUILD_JSONC_COMPAT=OFF \
        -DYEPTRIS_BUILD_YAJL_COMPAT=OFF \
        -DYEPTRIS_BUILD_SHARED=ON >/dev/null
    cmake --build "$bdir" --target yeptris_shared >/dev/null
    so="$bdir/src/libyeptris.so"
    if [ ! -e "$so" ]; then
        echo "abi-gate: no libyeptris.so in $bdir/src" >&2
        return 1
    fi
    echo "$so"
}

exported_syms() { # so-file -> sorted symbol list on stdout
    nm -D --defined-only --extern-only "$1" | awk '{print $NF}' | sort -u
}

selftest() {
    need_abidiff
    local tmp cc="${CC:-cc}"
    tmp="$(mktemp -d)"
    ABI_TMP="$tmp"
    cat >"$tmp/v1.c" <<'EOF'
struct S { int a; };
int use(struct S *s) { return s->a; }
int gone(int x) { return x; }
int keep(int x) { return x; }
EOF
    cat >"$tmp/added.c" <<'EOF'
struct S { int a; };
int use(struct S *s) { return s->a; }
int gone(int x) { return x; }
int keep(int x) { return x; }
int added(int x) { return x; }
EOF
    cat >"$tmp/append.c" <<'EOF'
struct S { int a; int b; };
int use(struct S *s) { return s->a; }
int gone(int x) { return x; }
int keep(int x) { return x; }
EOF
    cat >"$tmp/break.c" <<'EOF'
struct S { int a; };
int use(struct S *s) { return s->a; }
int keep(long x) { return (int)x; }
EOF
    local v
    for v in v1 added append break; do
        "$cc" -g -shared -fPIC -o "$tmp/lib$v.so" "$tmp/$v.c"
    done

    local fail=0
    check() { # label base head want-zero(1/0)
        local label="$1" base="$2" head="$3" want="$4" rc=0
        set +e
        run_abidiff "$base" "$head" >"$tmp/$label.log" 2>&1
        rc=$?
        set -e
        if [ "$want" = "1" ] && [ "$rc" -eq 0 ]; then
            echo "selftest: $label: ok (clean)" >&2
        elif [ "$want" = "0" ] && [ "$rc" -ne 0 ]; then
            echo "selftest: $label: ok (fails as required)" >&2
        else
            echo "selftest: $label: FAIL (rc=$rc, want $([ "$want" = 1 ] && echo clean || echo fail))" >&2
            sed -n '1,40p' "$tmp/$label.log" >&2
            fail=1
        fi
    }
    check identical "$tmp/libv1.so" "$tmp/libv1.so" 1
    check added-function "$tmp/libv1.so" "$tmp/libadded.so" 1
    check appended-field "$tmp/libv1.so" "$tmp/libappend.so" 1
    check changed-signature "$tmp/libv1.so" "$tmp/libbreak.so" 0

    if [ "$fail" -ne 0 ]; then
        echo "abi-gate selftest: FAILED" >&2
        return 1
    fi
    echo "abi-gate selftest: OK"
}

main() {
    if [ "${1:-}" = "--selftest" ]; then
        selftest
        return $?
    fi
    need_abidiff
    local base_ref="${1:-${ABI_BASE_REF:-}}"
    if [ -z "$base_ref" ]; then
        base_ref="$(git describe --tags --abbrev=0 2>/dev/null || true)"
    fi
    if [ -z "$base_ref" ]; then
        echo "abi-gate: no base ref (give one, set ABI_BASE_REF, or fetch tags)" >&2
        return 2
    fi
    if ! git rev-parse --verify "$base_ref^{commit}" >/dev/null 2>&1; then
        git fetch --quiet --tags origin || true
    fi
    if ! git rev-parse --verify "$base_ref^{commit}" >/dev/null 2>&1; then
        echo "abi-gate: base ref '$base_ref' not found" >&2
        return 2
    fi

    local tmp
    tmp="$(mktemp -d)"
    ABI_TMP="$tmp"
    mkdir -p "$tmp/base" "$tmp/head"
    git archive "$base_ref" | tar -x -C "$tmp/base"
    git archive HEAD | tar -x -C "$tmp/head"

    echo "abi-gate: base $base_ref ($(git rev-parse --short "$base_ref^{commit}")) vs HEAD ($(git rev-parse --short HEAD))"
    local base_so head_so
    base_so="$(build_shared "$tmp/base" "$tmp/base-build")"
    head_so="$(build_shared "$tmp/head" "$tmp/head-build")"

    # 1) exported symbol set: base must be a subset of head (nm)
    exported_syms "$base_so" >"$tmp/base.syms"
    exported_syms "$head_so" >"$tmp/head.syms"
    comm -23 "$tmp/base.syms" "$tmp/head.syms" >"$tmp/removed.syms"
    if [ -s "$tmp/removed.syms" ]; then
        echo "abi-gate: exported symbols REMOVED since $base_ref:" >&2
        cat "$tmp/removed.syms" >&2
        return 1
    fi

    # 2) abidiff: signatures/types/harmful changes (appends + adds allowed)
    local log="$tmp/abidiff.log" rc=0
    set +e
    run_abidiff "$base_so" "$head_so" >"$log" 2>&1
    rc=$?
    set -e
    if [ "$rc" -ne 0 ]; then
        echo "abi-gate: abidiff reports a non-append-only ABI change (rc=$rc):" >&2
        cat "$log" >&2
        return 1
    fi
    echo "abi-gate: OK — $(wc -l <"$tmp/base.syms" | tr -d ' ') base exports intact, $(wc -l <"$tmp/head.syms" | tr -d ' ') at HEAD"
    return 0
}

main "$@"
