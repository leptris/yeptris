#!/usr/bin/env bash
# repro-native-bundle.sh — the reproducible native-bundle proof (issue
# #1956). Builds the release native asset TWICE from clean state at the
# same canonical workdir path (the extension's rpath and debug paths
# are workdir-relative) with a fixed SOURCE_DATE_EPOCH and a pinned
# yeptris-ruby ref, then compares the two tarballs byte-for-byte.
#
# Usage: scripts/repro-native-bundle.sh
# Env: YEPTRIS_RUBY_REPO (default the GitHub repo),
#      YEPTRIS_RUBY_REF (default: resolved lockstep tag, else the
#      remote HEAD commit), SOURCE_DATE_EPOCH (default: HEAD's commit
#      timestamp), YEPTRIS_REPRO_WORKDIR (default: a temp dir).
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"

V="$(sed -n 's/^    VERSION \([0-9][0-9.]*\)$/\1/p' CMakeLists.txt | head -1)"
if [ -z "$V" ]; then
    echo "repro-native-bundle: cannot read project(VERSION) from CMakeLists.txt" >&2
    exit 2
fi

RUBY_REPO="${YEPTRIS_RUBY_REPO:-https://github.com/leptris/yeptris-ruby}"
RUBY_REF="${YEPTRIS_RUBY_REF:-}"
if [ -z "$RUBY_REF" ]; then
    TAGS="$(git ls-remote --tags --refs "$RUBY_REPO" "v$V.*" 2>/dev/null | sed 's#.*refs/tags/##' || true)"
    LOCKSTEP="$(printf '%s\n' "$TAGS" | grep -E "^v${V//./\.}\.[0-9]+$" | sort -V | tail -1 || true)"
    if [ -n "$LOCKSTEP" ]; then
        RUBY_REF="$LOCKSTEP"
    else
        RUBY_REF="$(git ls-remote "$RUBY_REPO" HEAD | awk '{print $1}' | head -1)"
    fi
fi
if [ -z "$RUBY_REF" ]; then
    echo "repro-native-bundle: cannot resolve a yeptris-ruby ref" >&2
    exit 2
fi

EPOCH="${SOURCE_DATE_EPOCH:-$(git -C "$ROOT" log -1 --format=%ct)}"
if [ -z "$EPOCH" ]; then
    echo "repro-native-bundle: cannot determine SOURCE_DATE_EPOCH" >&2
    exit 2
fi

BASE="${YEPTRIS_REPRO_WORKDIR:-$(mktemp -d)}"
rm -rf "$BASE"
mkdir -p "$BASE"
WORK="$BASE/work"

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

echo "repro-native-bundle: v$V ref=$RUBY_REF epoch=$EPOCH workdir=$WORK"
for pass in 1 2; do
    rm -rf "$WORK"
    mkdir -p "$WORK"
    echo "::group::repro pass $pass"
    if ! YEPTRIS_ENGINE_SRC="$ROOT" YEPTRIS_RUBY_REF="$RUBY_REF" \
        SOURCE_DATE_EPOCH="$EPOCH" \
        "$ROOT/scripts/build-native-asset.sh" "$V" "$RUBY_REPO" "$WORK" \
        >"$BASE/pass$pass.log" 2>&1; then
        cat "$BASE/pass$pass.log" >&2
        echo "repro-native-bundle: build pass $pass FAILED" >&2
        exit 1
    fi
    cp "$WORK"/yeptris-native-*.tar.gz "$BASE/pass$pass.tar.gz"
    echo "pass $pass: $(ls -l "$BASE/pass$pass.tar.gz" | awk '{print $5}') bytes sha256=$(sha256_of "$BASE/pass$pass.tar.gz")"
    echo "::endgroup::"
done

SHA1="$(sha256_of "$BASE/pass1.tar.gz")"
SHA2="$(sha256_of "$BASE/pass2.tar.gz")"
if [ "$SHA1" != "$SHA2" ]; then
    echo "repro-native-bundle: FAILED — the rebuild is not byte-identical" >&2
    echo "  pass1 sha256=$SHA1" >&2
    echo "  pass2 sha256=$SHA2" >&2
    if command -v cmp >/dev/null 2>&1; then
        cmp "$BASE/pass1.tar.gz" "$BASE/pass2.tar.gz" >&2 || true
    fi
    exit 1
fi
echo "repro-native-bundle: OK — byte-identical rebuild sha256=$SHA1"
