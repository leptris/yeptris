#!/usr/bin/env bash
# cli-smoke.sh — the CLI smoke rows (scripts/validate.sh + CI's "CLI
# smoke" step + the cli-smoke ctest). Usage: cli-smoke.sh <yeptris-cli>
set -euo pipefail
BIN="${1:?usage: cli-smoke.sh <path-to-yeptris-cli>}"
"$BIN" version

# jmespath query smoke rows (#1945): stdin JSON, a filter, a YAML file,
# and a compile-error row
out="$(printf '{"foo":{"bar":[1,2,3]}}' | "$BIN" query 'foo.bar[1]')"
[ "$out" = "2" ] || { echo "cli-smoke: query foo.bar[1] -> '$out'" >&2; exit 1; }
out="$(printf '{"items":[{"a":1,"b":"x"},{"a":3,"b":"y"}]}' | "$BIN" query 'items[?a > `1`].b')"
[ "$out" = '["y"]' ] || { echo "cli-smoke: query filter -> '$out'" >&2; exit 1; }
tmp="$(mktemp)"
trap 'rm -f "$tmp"' EXIT
printf 'root:\n  name: demo\n  n: 3\n' > "$tmp"
out="$("$BIN" query 'root.{name: name, doubled: n}' "$tmp")"
[ "$out" = '{"name":"demo","doubled":3}' ] || { echo "cli-smoke: query yaml -> '$out'" >&2; exit 1; }
if "$BIN" query 'foo.' "$tmp" >/dev/null 2>&1; then
    echo "cli-smoke: a syntax error must exit non-zero" >&2
    exit 1
fi
echo "cli-smoke: OK"
