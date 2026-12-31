# Security & Resource-Bound Model

yeptris reads untrusted documents. This document is the tested contract for
how it behaves on hostile input: what is bounded, what is not, how failures
are reported, and the limits we recommend for untrusted input. It is
enforced by `test/unit/test_adversarial.cpp`, `test/security_probe.c`, the
CLI rows in `scripts/cli-smoke.sh`, and the adversarial fuzz seeds under
`test/fuzz/corpus/parse/adv-*.bin`. How to report a vulnerability is in
[SECURITY.md](../SECURITY.md).

The 2026 parser-security thesis found 14/16 YAML parsers timing out on at
least one adversarial input, two scaling non-linearly on deep nesting and
two stack-overflowing. yeptris's contract is that every such input either
parses in time and memory linear in the input, or fails with a documented
error status — never a crash, never a hang, never an unbounded expansion.

## 1. The bounds

### 1.1 Nesting depth guard

The YAML parser is a single-pass, non-recursive state machine with an
explicit indentation stack. Nesting past the guard fails with
`YEPTRIS_ERROR_DEPTH`:

| face | default cap | boundary |
|---|---|---|
| YAML (`yeptris_parse`, `yeptris_parse_ex`, `stream_iter`, `validate`) | 1000 collections | 1000 accepted, 1001 rejected (`YEPTRIS_ERROR_DEPTH`) |
| `YeptrisParseOptions.max_depth` | input to the guard | 1..1000 honored on every route (engine, fused block-map runner, flow-rooted fast path); values above 1000 clamped to 1000; `<= 0` = default |
| property-chain recursion (`!t` lines at the root) | `max_depth` | capped by the same guard (`PropsChainRecursionCapped`) |
| JSON5 (`yeptris_json5_parse` / `_ex`) | 1000 | 1000 accepted, 1001 `YEPTRIS_ERROR_DEPTH` |
| CBOR, MessagePack, TOML | 1000 | 1001 nested containers `YEPTRIS_ERROR_DEPTH` |
| strict JSON (`yeptris_parse_json`) | 256 | 256 accepted; 257+ `YEPTRIS_ERROR_PARSE` ("not strict JSON"); the strict grammar validator and the JSON pull face reject the 256th opener |
| JSON Schema `$ref` / `$dynamicRef` chain | 64 | `DIAG_REF` diagnostic, no expansion loop |
| validation diagnostics | 256 | report caps at 256 enumerated diagnostics |

The boundary is pinned on both sides: exactly-at-limit is accepted,
one-past is rejected with the documented status, never a crash. The
guard holds for block and flow nesting alike, and every face is covered
(`DepthGuardThroughEveryFace`, `OtherFacesDepthGuards`).

### 1.2 Bounded-parse memory law

A parse over `N` input bytes (the bytes the engine sees: after a BOM
strip, UTF-16/32 transcoding and NEL/LS/PS normalization) may allocate
`O(N)`, never `O(N²)` and never an unbounded expansion. The caps live in
one place, `src/yeptris/memory/bounded.h`:

- **nodes**: at most `N + 1024` (every node consumes at least one input
  byte, so the bound is airtight for valid documents);
- **expanded bytes**: at most `128 × N + 1 MiB`. This covers two
  independent buffers on the parse path:
  - the DOM string arena (folded/escaped scalars, anchors, tags) — the
    eager DOM route;
  - the engine's finish-pool resolved-tag compositions — the default
    lazy tape route, where `%TAG` prefix composition (`prefix + suffix`
    once per node) is otherwise quadratic in the input.

Past a cap the parse fails with **`YEPTRIS_ERROR_MEMORY`** — the same
status on every route, so the eager DOM build and the lazy tape build
cannot disagree. The tag-expansion budget is cumulative over the
engine's runs, so a multi-document stream cannot reset it per document.

Everything else on the parse path is `O(N)` by construction: scalar
unescaping and folding only shrink or copy each source byte once (the
fold-line array for multi-line plain/block scalars grows on demand, one
entry per content line — never a fixed line cap that rejects a valid
document), the break-normalizer and encoding-transcode copies are at
most `N`, anchors and aliases are views into the input, and the event
buffer is bounded by nesting depth. The bounded-parse caps are parse-only: the document
mutation/build API has no source input (`input_len == 0`) and is uncapped.

### 1.3 Anchors, aliases and merge keys

YAML anchors and aliases are **referenced, never expanded**. The DOM
stores one node per anchor definition; an alias node points at its target.
A billion-laughs document costs `O(input)` nodes and bytes on every face:

- **YAML emit** keeps the alias spelling (`*name`);
- **JSON emit** writes `null` for an alias and never dereferences it
  (documented lossy projection; the output is bounded by the document);
- **Ruby Marshal** keeps alias identity as object links, or declines with
  `YEPTRIS_ERROR_UNSUPPORTED` for merge keys and timestamps;
- **events** emit one `ALIAS` event, not the target's subtree;
- **merge keys** (`<<`) are grammar-level tags and are not applied at
  parse time, so a merge bomb is equally linear.

Alias cycles (`&a [*a]`) are accepted and serialized without looping; an
undefined or forward alias (`*a` before `&a`) is `YEPTRIS_ERROR_PARSE`;
duplicated anchors follow YAML's last-definition-wins; repeated alias
resolution is O(1) through the anchor name table.

### 1.4 Encoding and charset

Input encoding:

- UTF-8 is native. A UTF-8 BOM at the head is stripped; a U+FEFF in
  content is content.
- UTF-16LE/BE and UTF-32LE/BE are transcoded from their BOM to UTF-8.
  Output is always UTF-8.
- Malformed UTF-16/32 (odd byte count, lone surrogate, bad pair,
  truncated unit, scalar above U+10FFFF) is `YEPTRIS_ERROR_ENCODING`.
- UTF-8 well-formedness is enforced: overlong sequences, surrogates,
  continuation bytes without a lead, and code points above U+10FFFF are
  `YEPTRIS_ERROR_ENCODING`.
- The YAML charset is the YAML 1.2 c-printable set (the same set libyaml
  enforces): TAB, LF, CR, `0x20..0x7E`, NEL U+0085, `U+00A0..U+D7FF`,
  `U+E000..U+FFFD`, `U+10000..U+10FFFF`. Raw NUL, the other C0 controls,
  DEL (`0x7F`), the C1 controls except NEL, and U+FFFE/U+FFFF are
  `YEPTRIS_ERROR_ENCODING` wherever they appear (plain, quoted, key,
  comment, flow) — an embedded NUL never truncates a document.
- Escaped controls (`\0`, `\xNN`, `\uNNNN`, `\UNNNNNNNN`) are legitimate
  scalar content: they decode into the value, are re-escaped by the YAML
  and JSON emitters, and round-trip.
- Strict JSON has its own charset (RFC 8259): UTF-8 is validated
  (`YEPTRIS_ERROR_ENCODING`), raw C0 in strings is a grammar violation
  (`YEPTRIS_ERROR_PARSE`), and DEL and the noncharacters are legal. The
  strict-JSON faces do not transcode UTF-16/32; their input must already
  be UTF-8.
- JSON5, TOML, CBOR and MessagePack text strings require well-formed
  UTF-8 (`YEPTRIS_ERROR_ENCODING`).

Every text face applies the charset gate — a NUL or ill-formed byte
never slips through an event or value face (`CharsetGateOnEveryTextFace`):

| face | malformed UTF-16/32 | ill-formed UTF-8 / non-printable | depth guard | bounded-parse cap |
|---|---|---|---|---|
| `yeptris_parse` / `parse_ex` | `ENCODING` | `ENCODING` | `DEPTH` | `MEMORY` |
| `yeptris_stream_iter_next` | `ENCODING` | `ENCODING` | `DEPTH` (per document, iterator resyncs) | `MEMORY` (stream-fatal) |
| `yeptris_validate` | `ENCODING` | `ENCODING` | `DEPTH` | `MEMORY` |
| `yeptris_push_parse` | `ENCODING` | `ENCODING` | `PARSE` | `MEMORY` |
| `yeptris_pull_new` / `pull_status` | `ENCODING` | `ENCODING` | `PARSE` | `MEMORY` |
| `yeptris_recorder_feed` | `ENCODING` | `ENCODING` (per parsed document slice) | `PARSE` | `MEMORY` |
| `yeptris_iterparse_next` | `ENCODING` | `ENCODING` | `PARSE` | `MEMORY` |
| `yeptris_marshal`, `yeptris_visit`, value drains | `PARSE` | `PARSE` | `PARSE` | `MEMORY` |
| `yeptris_parse_json` | — (UTF-8 only) | `ENCODING` / `PARSE` (grammar) | `PARSE` (grammar cap 256) | `MEMORY` |
| `yeptris_json5_parse` | — (UTF-8 only) | `ENCODING` | `DEPTH` | `MEMORY` |

Notes: the event faces report a depth-guard failure as
`YEPTRIS_ERROR_PARSE` with the message `nesting depth exceeds the limit`
(the depth guard's own error text); the DOM, stream-iterator and
validation faces report `YEPTRIS_ERROR_DEPTH`. The value faces
(`yeptris_marshal`, `yeptris_visit`) document `PARSE`/`MEMORY`/`ARG`/
`UNSUPPORTED` only, so charset and depth failures surface as `PARSE`
there and `YEPTRIS_ERROR_MEMORY` only for the bounded-parse cap and
allocation failure. `yeptris_recorder_feed` is chunked: the charset gate
runs on every complete document slice it parses, so the verdict and the
emitted event count do not depend on how the transport split the bytes
(`ChunkedRecorderGateIsTransportInvariant`); UTF-16/32 cannot be decoded
across arbitrary chunk boundaries and is rejected as `ENCODING`.

## 2. What is not bounded

- **Input size.** There is no maximum input length (other than the JSON
  tape faces' 4 GiB − 16 byte record limit; the strict-JSON entry refuses
  a longer buffer with `YEPTRIS_ERROR_ARG`, and a token of 16 MiB or more
  falls from the lazy tape to the eager DOM). Memory and time are linear
  in the input; the cap on *document count or size* is the caller's.
- **Wall-clock time.** The library has no internal timeout. Linear bounds
  make a budget predictable, but a very large input still takes
  proportional time — wrap untrusted parses in a worker with OS-level
  CPU and memory limits.
- **Host-language object graphs.** The Ruby/Python/JS/Rust bindings
  materialize their own object graph from the DOM or value stream; that
  memory is host-side and not bounded by the engine arena. Cap input size
  or node/event count on the host if the graph is a concern.
- **The mutation/build API.** `yeptris_document_new`, `yeptris_node_map_set`
  and friends have no source input and therefore no bounded-parse cap
  (the mutation depth guard still applies: 1000 levels).
- **Alias semantics in JSON.** An alias is projected as `null` in JSON
  output; this is a documented lossy projection, not an expansion.
- **Large emitted documents.** Serialization is linear in the document;
  the emitter does not cap output size.

The engine performs **no file or network I/O**: there are no external
entities, no implicit file includes, and no remote `$ref` fetching (the
JSON Schema registry is caller-built).

## 3. Recommended limits for untrusted input

1. **Cap input bytes at the service edge** (for example 1–10 MiB for
   documents; reject earlier). Every bound below is linear in that cap.
2. **Set `YeptrisParseOptions.max_depth` to the document's expected
   depth** (for example 32–128 for configuration/data documents). The
   default is 1000; it cannot be raised above 1000.
3. **Use `yeptris_stream_iter` for untrusted multi-document streams** —
   a malformed or over-deep document fails per document and the iterator
   resyncs, instead of aborting the whole stream. Or frame documents at
   the edge and parse each separately.
4. **Rely on the engine's charset gate, not on host decoding:** ill-formed
   UTF-8 or a raw NUL is rejected before any value is produced. If a
   binding's object graph is the risk, validate/reject at the binding
   boundary on the engine's status.
5. **Run untrusted parses in a bounded worker** (rlimit / cgroup / thread
   with a timeout). Budget memory at roughly a few times the input for
   normal documents and at most `2 × (128 × input + 1 MiB)` plus the
   process baseline for adversarial expansion shapes.
6. **Keep aliases as aliases.** If a consumer needs a tree, expand under
   its own limits; do not rely on the JSON projection (`null`) for alias
   resolution.
7. **Treat re-emitted output as untrusted too** when it crosses a trust
   boundary; the emitter escapes controls and quotes, and canonical mode
   is byte-stable, but the content came from the input.
8. **Keep the engine current:** the latest `0.6.x` patch carries the
   latest hardening and the tests below.

## 4. Evidence

### 4.1 The tested gate

- **Functional pins:** `test/unit/test_adversarial.cpp` — billion laughs
  and merge bombs stay linear; deep block/flow nesting boundaries and
  `max_depth` clamping; depth guards on JSON/JSON5/CBOR/MessagePack/TOML;
  malformed UTF-16/32; NUL and control injection across every text face
  (including the chunked recorder's transport invariance); escaped-control
  round-trips; simple-key budget and huge explicit keys; huge
  anchors/aliases; duplicated anchors; undefined/forward aliases; the
  tag-expansion bomb on every face; wide flow collections; and
  pathological plain scalars (including 20,000-line folded scalars and a
  100,000-unit colon/dash plain scalar).
- **Resource evidence gate:** `test/security_probe.c` (ctest
  `security-probe`; `./build/test/security_probe`). Every case runs in a
  fresh exec'd child; the parent reads CPU time from `clock(3)` (medians
  of three runs) and peak RSS from `wait4(2)`'s `ru_maxrss`. Two laws are
  asserted for every scalable family at sizes `N`, `2N`, `4N`:
  - **time is linear:** `CPU(2N) ≤ 3.5 × CPU(N)` and
    `CPU(4N) ≤ 3.5 × CPU(2N)` (a ratio is judged only when the smaller
    size took at least 1 ms of CPU);
  - **memory is bounded by the arena cap:** peak RSS at most
    `2 × (128 × input + 1 MiB) + 8 MiB` for every case, including the
    quadratic `%TAG` expansion point (a 200,031-byte input whose
    unbounded expansion would be ~400 MiB; it is refused with
    `YEPTRIS_ERROR_MEMORY` at ~45 MiB peak RSS).
- **CLI rows:** `scripts/cli-smoke.sh` runs `yeptris fmt` / `convert` on
  the deep-nesting bomb (exit 1), the billion-laughs document (exit 0,
  bounded output), malformed UTF-16, a raw NUL and the tag-expansion bomb
  (exit 1 with the guard's message).
- **Fuzz corpus:** `test/fuzz/corpus/parse/adv-*.bin` seeds the nightly
  parser legs (parse, roundtrip, feed, transcode, batch) with the
  adversarial shapes; the differential comparator leg excludes them by
  name because they are engine-limit and encoding cases, not grammar
  splits.

### 4.2 Measured numbers

A representative run of `security_probe` (Release build, macOS arm64, a
shared and heavily loaded machine; CPU time is robust to load, absolute
milliseconds are indicative). `ratio` is `CPU(4N)/CPU(2N)`; every judged
ratio stayed under the 3.5x law with the linear 2.0x ideal.

| family | N → 4N | input bytes at N | CPU ms at N / 2N / 4N | ratio (2N→4N) | peak RSS at 4N |
|---|---|---|---|---|---|
| wide-flow-seq | 200k → 800k items | 400,002 | 1.99 / 4.49 / 11.26 | 2.51 | 9.4 MiB |
| wide-flow-map | 50k → 200k pairs | 677,782 | 7.44 / 18.20 / 33.99 | 1.87 | 11.2 MiB |
| wide-block-map | 50k → 200k pairs | 677,780 | 1.21 / 2.62 / 7.16 | 2.73 | 9.1 MiB |
| long-plain-scalar | 512 KiB → 2 MiB | 524,292 | 0.21 / 0.43 / 0.82 | (fast) | 3.6 MiB |
| long-double-quoted | 100k → 400k escapes | 200,006 | 1.99 / 2.96 / 5.96 | 2.01 | 3.4 MiB |
| comment-storm | 50k → 200k lines | 750,005 | 0.59 / 1.18 / 2.38 | 2.01 | 4.4 MiB |
| alias-pairs | 10k → 40k pairs | 324,450 | 1.95 / 4.32 / 9.38 | 2.17 | 11.7 MiB |
| merge-keys | 10k → 40k pairs | 228,906 | 2.07 / 3.97 / 7.97 | 2.01 | 21.0 MiB |
| deep-block-nesting | 250 → 1000 levels | 505 | 0.08 / 0.15 / 0.38 | (fast) | 2.4 MiB |
| deep-flow-nesting | 250 → 1000 levels | 502 | 0.01 / 0.10 / 0.14 | (fast) | 2.1 MiB |
| utf16-valid | 20k → 80k lines | 200,002 | 0.70 / 1.91 / 3.82 | 2.00 | 8.0 MiB |
| utf16-malformed | 20k → 80k lines + lone surrogate | 200,004 | 0.09 / 0.18 / 0.35 | (fast) | 2.5 MiB |
| emit-yaml-wide | 100k → 400k items | 200,002 | 4.35 / 6.65 / 14.19 | 2.13 | 25.6 MiB |
| emit-json-wide | 100k → 400k items | 200,002 | 4.01 / 8.45 / 18.24 | 2.16 | 26.8 MiB |

Fixed adversarial cases (single size):

| case | input bytes | status | CPU ms | peak RSS | RSS bound |
|---|---|---|---|---|---|
| billion-laughs (9 levels) | 306 | `OK` (emit ≤ 8×input) | 0.20 | 3.7 MiB | 10.2 MiB |
| tag-bomb (%TAG prefix × 8000 nodes) | 74,031 | `MEMORY` | 14.3 | 20.5 MiB | 29.1 MiB |
| tag-bomb-quadratic (20 KiB prefix × 20k nodes) | 200,031 | `MEMORY` | 27.6 | 45.2 MiB | 61.3 MiB |
| depth-bomb-block (5000 levels) | 10,005 | `DEPTH` | 0.37 | 2.3 MiB | 12.6 MiB |
| depth-bomb-flow (5000 levels) | 10,002 | `DEPTH` | 0.09 | 1.8 MiB | 12.6 MiB |
| nul-injection (`a: 1\0b: 2\n`) | 10 | `ENCODING` | 0.007 | 1.3 MiB | 8.3 MiB |

## 5. Reporting a vulnerability

See [SECURITY.md](../SECURITY.md) for the reporting channel (GitHub
private vulnerability reporting), the supported versions, the scope and
the advisory/CVE path. Do not open a public issue for a security report.
