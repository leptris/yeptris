#!/usr/bin/env bash
# cli-smoke.sh — the CLI smoke rows (scripts/validate.sh + CI's "CLI
# smoke" step + the cli-smoke ctest). Usage: cli-smoke.sh <yeptris-cli>
set -euo pipefail
BIN="${1:?usage: cli-smoke.sh <path-to-yeptris-cli>}"
"$BIN" version

# capabilities manifest smoke row (#2032): one JSON line naming the build
out="$("$BIN" capabilities)"
printf '%s' "$out" | grep -q '"library":"yeptris","version":"' || {
    echo "cli-smoke: capabilities manifest -> '$out'" >&2; exit 1;
}
printf '%s' "$out" | grep -q '"json.strict":true' || {
    echo "cli-smoke: capabilities manifest lacks json.strict -> '$out'" >&2; exit 1;
}

# jmespath query smoke rows (#1945): stdin JSON, a filter, a YAML file,
# and a compile-error row
out="$(printf '{"foo":{"bar":[1,2,3]}}' | "$BIN" query 'foo.bar[1]')"
[ "$out" = "2" ] || { echo "cli-smoke: query foo.bar[1] -> '$out'" >&2; exit 1; }
out="$(printf '{"items":[{"a":1,"b":"x"},{"a":3,"b":"y"}]}' | "$BIN" query 'items[?a > `1`].b')"
[ "$out" = '["y"]' ] || { echo "cli-smoke: query filter -> '$out'" >&2; exit 1; }
tmp="$(mktemp)"
dir="$(mktemp -d)"
trap 'rm -f "$tmp"; rm -rf "$dir"' EXIT
printf 'root:\n  name: demo\n  n: 3\n' > "$tmp"
out="$("$BIN" query 'root.{name: name, doubled: n}' "$tmp")"
[ "$out" = '{"name":"demo","doubled":3}' ] || { echo "cli-smoke: query yaml -> '$out'" >&2; exit 1; }
if "$BIN" query 'foo.' "$tmp" >/dev/null 2>&1; then
    echo "cli-smoke: a syntax error must exit non-zero" >&2
    exit 1
fi

# convert / validate / fmt smoke rows (#1979): one happy path and one
# error path per command, each with its documented exit code.
printf 'a: 1\nb: [1, 2]\n' > "$dir/in.yaml"
printf '{"a":1,"b":[1,2]}\n' > "$dir/in.json"
out="$("$BIN" convert --to json "$dir/in.yaml")"
expected='{
  "a": 1,
  "b": [
    1,
    2
  ]
}'
[ "$out" = "$expected" ] || { echo "cli-smoke: convert yaml->json -> '$out'" >&2; exit 1; }
rc=0
"$BIN" convert --from nope "$dir/in.yaml" >/dev/null 2>&1 || rc=$?
[ "$rc" = 2 ] || { echo "cli-smoke: convert bad --from rc=$rc (want 2)" >&2; exit 1; }

# json5 input smoke rows (#2000): the extension is inferred, the
# comments/trailing commas/hex/identifier keys normalize into JSON,
# --to json5 is refused (parse-only), and invalid json5 exits 1.
printf '{a: .5, b: [1,], /* c */ k: 0x10,}\n' > "$dir/in.json5"
out="$("$BIN" convert --to json "$dir/in.json5")"
exp5='{
  "a": 0.5,
  "b": [
    1
  ],
  "k": 16
}'
[ "$out" = "$exp5" ] || { echo "cli-smoke: convert json5->json -> '$out'" >&2; exit 1; }
out="$(printf '// c\n{v: .5,}\n' | "$BIN" convert --from json5 --to json)"
exp5='{
  "v": 0.5
}'
[ "$out" = "$exp5" ] || { echo "cli-smoke: convert --from json5 stdin -> '$out'" >&2; exit 1; }
rc=0
"$BIN" convert --from json5 --to json5 "$dir/in.json5" >/dev/null 2>&1 || rc=$?
[ "$rc" = 2 ] || { echo "cli-smoke: convert --to json5 rc=$rc (want 2)" >&2; exit 1; }
printf '{a: }\n' > "$dir/bad.json5"
rc=0
"$BIN" convert --from json5 --to json "$dir/bad.json5" >/dev/null 2>&1 || rc=$?
[ "$rc" = 1 ] || { echo "cli-smoke: convert invalid json5 rc=$rc (want 1)" >&2; exit 1; }

printf '{"type":"object","required":["a"],"properties":{"a":{"type":"integer","minimum":3}}}\n' > "$dir/schema.json"
printf 'a: 5\n' > "$dir/ok.yaml"
printf 'a: 2\n' > "$dir/low.yaml"
"$BIN" validate --schema "$dir/schema.json" "$dir/ok.yaml" || { echo "cli-smoke: validate valid doc failed" >&2; exit 1; }
rc=0
"$BIN" validate --schema "$dir/schema.json" "$dir/low.yaml" 2>"$dir/err" || rc=$?
[ "$rc" = 1 ] || { echo "cli-smoke: validate invalid rc=$rc (want 1)" >&2; exit 1; }
grep -q 'minimum' "$dir/err" || { echo "cli-smoke: validate violation not reported" >&2; exit 1; }
rc=0
"$BIN" validate "$dir/ok.yaml" >/dev/null 2>&1 || rc=$?
[ "$rc" = 2 ] || { echo "cli-smoke: validate missing --schema rc=$rc (want 2)" >&2; exit 1; }

out="$("$BIN" fmt "$dir/in.json")"
[ "$out" = "$expected" ] || { echo "cli-smoke: fmt json -> '$out'" >&2; exit 1; }
printf 'a:   1\nb: [1, 2]\n' > "$dir/messy.yaml"
out="$("$BIN" fmt "$dir/messy.yaml")"
[ "$out" = "$(printf 'a: 1\nb: [1, 2]')" ] || { echo "cli-smoke: fmt yaml -> '$out'" >&2; exit 1; }
out="$("$BIN" fmt --canonical "$dir/messy.yaml")"
[ "$out" = '---
{"a": 1, "b": [1, 2]}' ] || { echo "cli-smoke: fmt canonical -> '$out'" >&2; exit 1; }
rc=0
"$BIN" fmt --width 40 "$dir/in.json" >/dev/null 2>&1 || rc=$?
[ "$rc" = 2 ] || { echo "cli-smoke: fmt --width on json rc=$rc (want 2)" >&2; exit 1; }

# toml convert / fmt smoke rows (#1997): yaml -> toml, toml -> json,
# fmt on a .toml file, and the null refusal (exit 1)
out="$("$BIN" convert --to toml "$dir/in.yaml")"
[ "$out" = "$(printf 'a = 1\nb = [1, 2]')" ] || { echo "cli-smoke: convert yaml->toml -> '$out'" >&2; exit 1; }
printf 'a = 1\n[t]\nb = "x"\n' > "$dir/in.toml"
out="$("$BIN" convert --from toml --to json "$dir/in.toml")"
[ "$out" = "$(printf '{\n  "a": 1,\n  "t": {\n    "b": "x"\n  }\n}')" ] || { echo "cli-smoke: convert toml->json -> '$out'" >&2; exit 1; }
out="$("$BIN" fmt "$dir/in.toml")"
[ "$out" = "$(printf 'a = 1\n\n[t]\nb = "x"')" ] || { echo "cli-smoke: fmt toml -> '$out'" >&2; exit 1; }
printf 'a: null\n' > "$dir/null.yaml"
rc=0
"$BIN" convert --to toml "$dir/null.yaml" >/dev/null 2>"$dir/err" || rc=$?
[ "$rc" = 1 ] || { echo "cli-smoke: convert null->toml rc=$rc (want 1)" >&2; exit 1; }
grep -q 'toml emit' "$dir/err" || { echo "cli-smoke: convert null->toml error not reported" >&2; exit 1; }
# jsonpath query smoke rows (#1978): stdin JSON, a filter with a
# function, a YAML file, and an invalid-query row
out="$(printf '{"foo":{"bar":[1,2,3]}}' | "$BIN" jsonpath '$.foo.bar[-1]')"
[ "$out" = '[3]' ] || { echo "cli-smoke: jsonpath index -> '$out'" >&2; exit 1; }
out="$(printf '{"items":[{"a":1,"b":"xx"},{"a":3,"b":"y"}]}' | "$BIN" jsonpath '$.items[?length(@.b) > 1].a')"
[ "$out" = '[1]' ] || { echo "cli-smoke: jsonpath filter -> '$out'" >&2; exit 1; }
out="$("$BIN" jsonpath '$.root.name' "$tmp")"
[ "$out" = '["demo"]' ] || { echo "cli-smoke: jsonpath yaml -> '$out'" >&2; exit 1; }
if "$BIN" jsonpath '$[?@.a==.1]' "$tmp" >/dev/null 2>&1; then
    echo "cli-smoke: an invalid jsonpath query must exit non-zero" >&2
    exit 1
fi
# CBOR deterministic encoding + CDDL validation smoke rows (#2018):
# convert --canonical and fmt --canonical emit the RFC 8949 s4.2.1 core
# deterministic form (map keys sorted bytewise on their encodings), and
# `yeptris cddl` exits 0 valid, 1 invalid with the instance pointer, 2
# usage/schema error.
printf '{b: 1, a: 2}\n' > "$dir/unsorted.yaml"
"$BIN" convert --to cbor --canonical "$dir/unsorted.yaml" > "$dir/in.cbor"
hex="$(od -An -tx1 "$dir/in.cbor" | tr -d ' \n')"
[ "$hex" = "a2616102616201" ] || { echo "cli-smoke: convert --to cbor --canonical -> $hex" >&2; exit 1; }
"$BIN" fmt --canonical "$dir/in.cbor" > "$dir/out.cbor"
hex="$(od -An -tx1 "$dir/out.cbor" | tr -d ' \n')"
[ "$hex" = "a2616102616201" ] || { echo "cli-smoke: fmt --canonical cbor -> $hex" >&2; exit 1; }
rc=0
"$BIN" convert --to json --canonical "$dir/unsorted.yaml" >/dev/null 2>&1 || rc=$?
[ "$rc" = 2 ] || { echo "cli-smoke: convert --canonical --to json rc=$rc (want 2)" >&2; exit 1; }
printf 'root = {a: uint}\n' > "$dir/schema.cddl"
printf 'a: 1\n' > "$dir/one.yaml"
"$BIN" convert --to cbor "$dir/one.yaml" > "$dir/ok.cbor"
"$BIN" cddl --schema "$dir/schema.cddl" "$dir/ok.cbor" || { echo "cli-smoke: cddl valid doc failed" >&2; exit 1; }
printf 'a: -1\n' > "$dir/neg.yaml"
"$BIN" convert --to cbor "$dir/neg.yaml" > "$dir/bad.cbor"
rc=0
"$BIN" cddl --schema "$dir/schema.cddl" "$dir/bad.cbor" 2>"$dir/err" || rc=$?
[ "$rc" = 1 ] || { echo "cli-smoke: cddl invalid rc=$rc (want 1)" >&2; exit 1; }
grep -q '/a' "$dir/err" || { echo "cli-smoke: cddl violation path not reported" >&2; exit 1; }
rc=0
"$BIN" cddl "$dir/ok.cbor" >/dev/null 2>&1 || rc=$?
[ "$rc" = 2 ] || { echo "cli-smoke: cddl missing --schema rc=$rc (want 2)" >&2; exit 1; }
# adversarial resource-bound rows (#2020): the CLI carries the engine's
# guards — exit 1 with the guard's message on depth / charset / tag-
# expansion bombs, and bounded output on a billion-laughs document
i=0
while [ "$i" -lt 1001 ]; do printf -- '- '; i=$((i + 1)); done > "$dir/deep.yaml"
printf 'leaf\n' >> "$dir/deep.yaml"
rc=0
"$BIN" fmt "$dir/deep.yaml" >/dev/null 2>"$dir/err" || rc=$?
[ "$rc" = 1 ] || { echo "cli-smoke: fmt deep nesting rc=$rc (want 1)" >&2; exit 1; }
grep -q 'depth' "$dir/err" || { echo "cli-smoke: deep nesting error not reported" >&2; exit 1; }

cat > "$dir/bl.yaml" <<'YAML'
a: &a [l,l,l,l,l,l,l,l,l]
b: &b [*a,*a,*a,*a,*a,*a,*a,*a,*a]
c: &c [*b,*b,*b,*b,*b,*b,*b,*b,*b]
d: &d [*c,*c,*c,*c,*c,*c,*c,*c,*c]
e: &e [*d,*d,*d,*d,*d,*d,*d,*d,*d]
f: &f [*e,*e,*e,*e,*e,*e,*e,*e,*e]
g: &g [*f,*f,*f,*f,*f,*f,*f,*f,*f]
h: &h [*g,*g,*g,*g,*g,*g,*g,*g,*g]
YAML
"$BIN" fmt "$dir/bl.yaml" > "$dir/bl.out" 2>"$dir/err" || { echo "cli-smoke: fmt billion laughs failed" >&2; exit 1; }
bl_size=$(wc -c < "$dir/bl.out" | tr -d ' ')
[ "$bl_size" -lt 4096 ] || { echo "cli-smoke: billion laughs emit grew to $bl_size bytes" >&2; exit 1; }
"$BIN" convert --to json "$dir/bl.yaml" > "$dir/bl.json" 2>"$dir/err" || { echo "cli-smoke: convert billion laughs failed" >&2; exit 1; }
grep -q 'null' "$dir/bl.json" || { echo "cli-smoke: alias not projected as null" >&2; exit 1; }
blj_size=$(wc -c < "$dir/bl.json" | tr -d ' ')
[ "$blj_size" -lt 8192 ] || { echo "cli-smoke: billion laughs json grew to $blj_size bytes" >&2; exit 1; }

printf '\377\376a\0:\0 \0\0\330' > "$dir/bad16.yaml"
rc=0
"$BIN" fmt "$dir/bad16.yaml" >/dev/null 2>"$dir/err" || rc=$?
[ "$rc" = 1 ] || { echo "cli-smoke: fmt malformed utf16 rc=$rc (want 1)" >&2; exit 1; }

printf 'a: 1\0b: 2\n' > "$dir/nul.yaml"
rc=0
"$BIN" fmt "$dir/nul.yaml" >/dev/null 2>"$dir/err" || rc=$?
[ "$rc" = 1 ] || { echo "cli-smoke: fmt NUL injection rc=$rc (want 1)" >&2; exit 1; }
grep -q 'UTF-8' "$dir/err" || { echo "cli-smoke: NUL injection error not reported" >&2; exit 1; }

awk 'BEGIN { printf "%%TAG !e! tag:example.com,2026:"; for (i = 0; i < 2000; i++) printf "x"; printf "\n"; for (i = 0; i < 8000; i++) print "k: !e! v" }' > "$dir/tagbomb.yaml"
rc=0
"$BIN" fmt "$dir/tagbomb.yaml" >/dev/null 2>"$dir/err" || rc=$?
[ "$rc" = 1 ] || { echo "cli-smoke: fmt tag expansion bomb rc=$rc (want 1)" >&2; exit 1; }
grep -q 'bounded-parse' "$dir/err" || { echo "cli-smoke: tag expansion cap error not reported" >&2; exit 1; }

awk 'BEGIN { printf "["; for (i = 0; i < 100000; i++) { if (i) printf ","; printf "0" } printf "]\n" }' > "$dir/wide.yaml"
"$BIN" fmt "$dir/wide.yaml" > "$dir/wide.out" 2>"$dir/err" || { echo "cli-smoke: fmt wide flow failed" >&2; exit 1; }
wide_size=$(wc -c < "$dir/wide.out" | tr -d ' ')
[ "$wide_size" -gt 100000 ] || { echo "cli-smoke: wide flow output truncated ($wide_size)" >&2; exit 1; }
echo "cli-smoke: OK"
