# yeptris — YAML at library speed

An ultra-performance YAML 1.2 parser/writer/streamer in pure C11 —
the YAML counterpart of
[libleptris](https://github.com/leptris/leptris). Zero required
runtime dependencies, a stable C ABI, opaque handles.

The bar we hold: **the best YAML/JSON parser/builder ever built — on
every axis at once, in C, Ruby, Rust, and JavaScript.** Conformance
(the suite bar, every divergence documented), performance (every
claim carries harness numbers), safety (nightly fuzzing across every
harness; every catch fixed and pinned), APIs (the right idiom per
language), transport correctness (pinned FFI/ABI contracts, lockstep
release trains, byte-stable roundtrips), and trust (published
corpora and reproducible releases). The achievement program lives in
[`PLAN.md`](PLAN.md) ("The best-ever program"); the bindings live in
their own repos — see "The ecosystem" below.





















**Latest release: v0.6.121 — live across all five runtimes** (C +
ruby `0.6.121.0` + py `0.6.121.0` + rs `0.6.121`/ts `0.6.121`, registry-checked
2026-12-29; the rs crate number met the engine line at 0.6.121 — release-plz
bumps from the crate's own version — and its vendored snapshot IS the
v0.6.121 engine, per ENGINE_REF). **v0.6.121** — the tape carve and the
query/events faces: the JSON tape's carve reserves only what the route
touches (the column region is a lazy auxiliary carved on first touch —
8 B/input byte on the record-primary routes), the JSON tape write's loop
spells its scalar from the record in registers behind a cursor, and the
CBOR DOM pre-sizes its node array — JSON document parse lenient
**1.13x** / DOM **1.17x**, the tape write 1.21x/1.25x medium/large, the
generation lane 1.12-1.15x medium/large, CBOR parse 1.46x/1.49x
medium/large; plus JSON Pointer (RFC 6901), JSON Patch (RFC 6902) and
JSON Merge Patch (RFC 7396), a strict-JSON pull/event streaming face
(`yeptris_json_pull_*`, #1960), and the UTF-16LE/BE emit encoding option
(#1951); the long-number conversion fix (#1962) and the GCC 4.8
toolchain support. The same wave landed binding-side: the Ruby
direct-ABI `Yeptris::NativeNode` face (#522) and the gem-namespaced
per-minor bundle, the Python async iterator faces and chunk feeder
(#253), the TypeScript Web Streams + async iterator faces (#101) and the
strict-JSON DOM door (`parseJson`/`serializeJson`, #103), and the Rust
compiled JSON Schema validation face (#231) with borrowed
deserialization and the events/recorder face. The cut before it:
v0.6.120 — the small-document
faces (#1935; #1936): the parser engine is created only for the route
that runs it (its 205 KiB create memset was half of a small YAML
parse), the fused block runner owns the leading `---` marker and the
symbol-shaped plain keys (`:config: v`), the DOM's per-frame depth
stacks are no longer zeroed per document, and the JSON tape write
spells its typed tokens from the record kind behind a bounded clean
probe — YAML parse small **7.08x**, YAML generation small **2.94x**,
CBOR parse small **1.43x**, the JSON serialize walk 1.31x/1.22x and the
generation lane 1.18x/1.14x on medium/large, byte-identical on 2,980
corpus files x 10 faces. The same wave landed binding-side: the wasm
tape's small-document path (yeptris-ts #97/#98), the Ruby object-graph
CBOR dump/load walk (yeptris-ruby #514/#515) and the Python
document-sized key cache + reused wire encoder (yeptris-py #249/#250).
The cut before it: v0.6.119 — big-endian hosts (s390x): the SWAR walks
load their words in canonical little-endian lane order
(`yep_load_le64`/`yep_load_le32` — the s390x wheel hang), and nametab's
`load_small` handles 8-byte anchor names and packs canonical bytes
(#1932). The cut before it: v0.6.118 — the win32 build: `yep_ctz64`
scans word by word on 32-bit MSVC (#1929). The cut before it: v0.6.117
— the ILP32 layout pins: the `sizeof(YeptrisValue)` assert states its
real invariant and the plan result's str-lane discriminator is an
explicit parameter (#1927). The cut before it: v0.6.116 — a long block
double-quoted scalar folds at `best_width` like libyaml (#1923; #1924).
The cut before it: v0.6.115 — the `prefer_single_quotes`
emit option (#1919): an appended, size-versioned `yeptris_emit_options`
field that routes a scalar the default routing double-quotes through
libyaml's single_quoted_allowed law — `'a: b'` the way Psych.dump spells
it, control bytes and multiline values staying double-quoted, recorded
styles kept (exposed as `EmitOptions::prefer_single_quotes(true)` in
yeptris-rs, #203); and two value-drain fixes: untagged floats with
unsigned exponents now answer PyYAML's string through every drain under
11_COMPAT (#1907), and the tape classify's tab defer-scan gains the CR
arm (#1913). The cut before it: v0.6.114 — two round-trip fixes and the
last two emit lanes: an empty value inside a flow collection that is a
sequence item was spelled `~`, changing the tree on every emit face —
1,545 DATA rows repaired with 0 regressions (#1904); an alias node no
longer accepts preceding anchor or tag properties, which every schema
silently swallowed (1.2.2 7.1 [104]; #1905); and the scalar-heavy and
flow-single emit lanes caught up with rapidyaml (#1902; projected
1.31-1.48x and 1.19-1.24x, provisional pending the quiet-box ledger
run). The cut before it: v0.6.113 — one root cause in the emitter's
column derivation, `best_indent >= 5` heap overflow and indent-4
continuation column (#1894; 2026-12-14). The cut before it:
v0.6.104 — the glibc floor fix, the block carve and the batch API (three
cuts 0.6.102-0.6.104, 2026-12-02). The cut before it:
v0.6.101 — the r417 marshal-reader hardening (the length-scaled pre-pass
allocation bounded by the input). The cut before it:
v0.6.100 — the r416 comparator round (the anchor-charset split face
carried at its measured 4KiB line-scale, the arm threshold-gated on the
clamp). The cut before it:
v0.6.99 — the CBOR decoder's three key-handling fixes (STRICT rejects
every simple-value map key; the nint `-1-n` conversion; the null-key
drop refuted as engine-side — the py loader's sentinel, fixed in
0.6.99.0 with the typed-key gate). The cut before it:
v0.6.98 — the r414 round: the alias name-charset/colon family excluded
on its measured density with the MODELED-CARRY arm covering the
grammar (the COMPACT 16-byte floor; the DIFFER the conjunction of two
individually-clean cells). The cut before it:
v0.6.97 — the r413 round: the NEL/PS-in-plain fold family rode the 64KiB
threshold (the first SIZE-coupled DIFFER on the books — no compact floor
exists; the comparator's threshold is now a measured fact). The cut before it:
v0.6.96 — the r412 round: the TAG-URI directive-prefix NUL-escape cell
on the SPEC-SIDE basis (the first adjudication where the spec sides
with fy against BOTH engines; libyaml's C-string truncation the
owner-escalation datum). The cut before it:
v0.6.95 — the r411 round: the raw-BOM-byte riders excluded (the
chain 61 → 63: the mid-name `*utf16*` catch and the CASE `*BOM*`
catch; the breeder measured at seed 412 before the glob was
written). The cut before it:
v0.6.94 — the r410 round: the fc-claimed anchor-cut pool excluded
wholesale (the quote NOT load-bearing; the second props run the
composition) with the ladder-caught harness heap-buffer-overflow
fixed by the counting-argument bound. The cut before it:
v0.6.93 — the plan fix (map-kind walks emit one row over a scalar-map
leaf — the first engine `src/` fix since 0.6.78) and the r409
pin-bred pool exclusion (a green comparator pin is a mutation source;
the density measurement makes the exclusion call). The cut before it:
v0.6.92 — the r408 round: the escape-arm anchor run shapes carried at
the waiver's declined backslash corner (fy dual-consensus over a
36-face matrix; the LANE LAW — the waiver's seed corpus defines its
lane, the two-gate double-claim pinned shut). The cut before it:
v0.6.91 — the r407 round: the flow-anchor-colon arm admitted the
alias-cut composition on the FIFTH governing-row basis
(Y2GN/2SXE/W5VH; fy byte-consistent 26 passes over 13 faces; the
byte-exact props-cut relation). The cut before it:
v0.6.90 — the r405-r406 rounds: the gluefold-qhash WHOLE-POOL
exclusion (the density measurement's wholesale verdict, 104
seeds swept, the naming-gap class closed forward) and the whole
BOM-named family excluded (the token-based `*bom*` glob form
closing the r375 leading-anchor gap). The cut before it:
v0.6.89 — the r402-r404 rounds: the stream-start-BOM charset skip
(the FOURTH governing-row carry, Y2GN/2SXE/W5VH), the bom-line-start
family ending its treadmill by exclusion, the FIRST breeding-seed
round identifying its seeds by measurement (the chain-gap law), and
the r404 neg-control glob defect fixed (#1722) and verified by the
nightly's clean INITED walk. The cut before it:
v0.6.88 — the r400-r401 rounds: the root-block-scalar face on the
ledger's second and third governing-row bases (the suite's
M7A3/DK3J/FP8R rows with spec 1.2.2 §8.1.1.1 fetched as canonical;
2SXE/W5VH pinning the riding-name law) and the NEL-run carry
widening. The cut before it:
v0.6.87 — the r395-r397 waiver-era rounds (the rider-arm
glued-colon boundary row closing the composition axis; the
realworld-splice anchor-PS arm-carry; the flow VALUE-slot rider
declined-by-design), the ledger at n=12 across four territories.
The cut before it:
v0.6.85 — the r392-r394 waiver-era rounds (the BOM-lead arm-carry;
the whole tag:-prefix rider family in one widening; the
treadmill-breaking prop-charset row), the growth ledger at n=9
KEEPING PACE with the auto-dict trend + gate-policy option 1 as
owner evidence. The cut before it:
v0.6.84 — the r390-r391 waiver extensions (the glued-charset name
cut measured by the yepdiff probe matrix with the alias-cut source
rule joining the content-set and the fingerprint widened; then the
glued-`#` tail via ONE in-place `fw_alias_source` widening), the
growth ledger at n=6 KEEPING PACE. The cut before it:
v0.6.83 — the glue-fold composition family's **ledgered-waiver
gate** (r386, all zero-`src/`): four consecutive nightly
re-derivations with no seed names to exclude proved per-spelling
arms cannot hold, so `yd_family_waiver` (law w) declines the
composition class as a documented comparator split — gated by the
measured member grammar (anything unmeasured declines), the
byte-exact yeptris-side derivation, the head-split fingerprint, and
multiset-exact content accounting; the firewall's 108 dump-tamper
cases and 7 negative controls never waive, and no member class
exists where libfyaml sides with libyaml against yeptris. It proved
itself live the same day: 27 would-be-red re-derivations absorbed
before one red outside its documented scope. The cut before it:
v0.6.80 — the r378-r384 comparator roll (all zero-`src/`): the `!!`
tag-glue wrapper pair, the glued-`?*L` alias-EVENT-in-key-slot face,
the BOM-stripped value twin and ate-run adjacency with the tag-soup
exclusion gap closed, the colon-ride head with the clamp-prefix
correction and the `root-anchor-colon-ride-*` exclusion entry, the
flow-tab steal arm's colon-led VALUE boundary, and the dump-cap cut
arm with the clamp-tail multibyte branch. The cut before that:
v0.6.79 — the r374-r377 comparator roll plus the binding faces wave
(all five runtimes now expose the plan/schema/pull/tape family: the
Python binding's plan/tape/events (#192), the TypeScript/WASM
binding's plan+tape (#48), and the Ruby binding's org native-layer
contract adoption (#409) alongside its pull/iterparse and tape faces
(#411)). The cut before that: v0.6.78 — the feed-contract fold-line
fix (#1615): the fold-line state machine rode `\n` only, a
CR-terminated fold line swallowed the next line's flow openers, and
the `norm_next_fold_break` SSOT restored whole-vs-chunked identity
byte-for-byte. The cut before that: v0.6.77 — the roundtrip
guarantee's empty-inline anchor twin (#1584): the emitter spells
`k: &n: ''` whenever the anchor name's last byte is `:`, byte-stable
round-trips, over the r351-r359 roll (eight pinned escapes).
The cut before that: v0.6.76 — the character-column emitter (#1490,
PR #1493): the fold column rides code points with the purity fact as
a parse product, all emitter lanes at-or-above the pre-change
levels, over the r314-r350 comparator roll (~37 pinned nightly
escapes).
The cut before that closes the six long-horizon competition fronts
with measured verdicts (#474/#739/#742/#331/#352 + the binding faces
#862/#857, every attempt ledgered): anchor-heavy — the last DOM
shape that trailed — rides the per-line memo to 1.34x vs rapidyaml;
the emitter's DQ cells +21.6%/+17.7% on parse-time style facts; the
Psych-compat ruby facade beats stdlib Psych on every lane (5.6x
clean safe_load / 1.7x gated; the node-free dump face 1.71x at
-55.7% allocations); the JSON write leg +23% (referee) / +84-88%
(campaign); CBOR SAX decode reads 1.29-1.41x past tinycbor; and the
#474 arm64 verdict is recorded structural — a flat walk with no hot
target, NEON engaged on both CI legs. The fuzz side shipped the
classifier era: the #1310 law-verifying classifier replaced member
enumeration and the r272 mining harvest closed the decline surface
(48 pins + the [?::] model extension) — zero engine defects since
r248 (#1281).

## Build, test, validate

```sh
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release   # LTO on by default
cmake --build build
ctest --test-dir build --output-on-failure
```

`scripts/validate.sh` is the pre-completion gate: clean
warnings-as-errors build → full tests → CLI smoke → leak check.
Sanitizer builds: `build-asan`, `build-ubsan`, `build-tsan`.

## The verification matrix

| corpus | pin | standing |
| --- | --- | --- |
| yaml-test-suite | `da267a5` | 395/395 pass |
| psych-pure `.tml` | ported | 67/67 |
| JSONTestSuite (YAML mode) | `1ef36fa` | 95/95 accept, 188/188 reject (strict) |
| libyaml emission goldens | `279` snapshots | 0 divergences (4 ledgered libyaml bugs waived) |
| libyaml parse differential | 405 inputs | full-record equality |
| fuzz corpora | 689 tracked inputs | record-stream equality across chunkings |

Corpora are fetched pinned by `scripts/fetch-corpora.sh`. Unit +
port + flow suites run beside them; TSAN enforces the one-document-
per-thread contract.

The three-axis YAML 1.2.2 matrix (verdict / event stream / JSON value)
with its failure ratchet, the per-gate corpus list and the reproduce
steps are in [`docs/CONFORMANCE-MATRIX.md`](docs/CONFORMANCE-MATRIX.md);
`scripts/conformance-matrix.sh` regenerates the aggregate report, and
ctest `conformance-matrix` gates the committed baseline
`test/conformance/matrix-baseline.json`.

The fuzz nightly is the safety campaign: 360+ rounds so far, every
catch drilled the same day — genuine engine fixes are rare and loudly
reported (the latest: r358's roundtrip-guarantee repair, #1584,
released in v0.6.77; before it #1468's CBOR strtab use-after-free in
v0.6.75 and #1411 in v0.6.71) — the rest comparator-side
carries where libyaml diverges from the suite (the suite-pinned law
wins, the carry documents the exact shape; since the r250–r254
treadmill fix the comparator leg fuzzes its own corpus snapshot).
The classifier era: the soup family proved measured-unbounded
(five consecutive nightly carries r263–r267), so PR #1346's
law-verifying classifier replaced member enumeration — it derives
both engines' expected event dumps and requires them byte-exact,
one unplaced byte staying DIFFER — and the r272 mining harvest
(#1355) closed the decline surface: 72 shapes dispositioned as
48 EXACT-BYTES pins + 10 classifier-claimed composites (the [?::]
model extension), the rest documented-skipped soup density — 235
fuzzing-gated pins and six roundtrip seed pins and counting, every
pin green.

## Performance (the referee numbers — interleaved h2h medians, CI fresh runners)

DOM parse vs the references (the 2026-11-09 round; ratios are
machine-relative — the bands below are the honest platform caveat,
and the two runners disagree in both directions: scalar-heavy leads
on macOS, the nested/flow shapes lead on ubuntu):

| reference | standing |
| --- | --- |
| libyaml | DOM 5.8x–11.6x per shape; emit 4.7x–21.5x (ubuntu) |
| rapidyaml | ubuntu 1.8x–8.5x on all nine shapes; macOS 1.5x–4.0x on the rest; anchor-heavy — the one parity cell at that round (0.98x mac / 1.8x ubuntu) — has since moved to 1.34x (the per-line memo, PR #1329) |
| simdjson (JSON routes, json-doc) | strict tape 0.95x mac / 1.13x ubuntu; lenient 0.82x mac / 1.02x ubuntu |

Named state, from the ledger — the six long-horizon competition
fronts are CLOSED with measured verdicts (#474/#739/#742/#331/#352
+ the binding faces #862/#857; every attempt ledgered):

- anchor-heavy is past its wall — **1.34x vs rapidyaml** after the
  per-line memo fused the lane's three caches behind one key (PR
  #1329, max-perf item 02; the 2026-11-09 re-derivation had
  exonerated the anchor table — L2-resident on Apple silicon — and
  named exactly these shared per-line lanes).
- the emitter's DQ cells ride parse-time style facts (PR #1328):
  **+21.6% / +17.7%** — `plain_ok`/`json_clean` set at the
  `dom_set_value` SSOT, byte-identical outputs.
- the binding faces: the Psych-compat ruby facade beats stdlib
  Psych on every lane — safe_load **5.6x** clean / **1.7x** gated
  (yeptris-ruby#386) — and the dump face rides the bulk build
  node-free: **1.71x** per dump at **-55.7%** allocations
  (yeptris-ruby#385).
- the JSON write leg lands skip_col + the json_clean fact + the
  fused pair walk (PR #1331): write **+23%** (referee) / **+84-88%**
  (campaign), generation +19%; the parse leg verified at its
  ledgered floor (95.8% one fused symbol).
- the CBOR decode lane pays only for the bytes it reads (PR
  #1330): SAX decode reads **1.29-1.41x past tinycbor** on every
  serialbench fixture, verdict-identical over 2.06M differential
  cases.
- the #474 arm64 verdict is recorded structural (PR #1332): the
  strict tape stops carrying the record region it never touches
  (17 → 9 bytes/input byte), and the per-instruction profile is a
  FLAT walk (max lane 4.21%) with NEON engaged on both CI legs —
  no targeted kernel rewrite has a hot target.
- deep-nesting is back in its class — 2.24x local A/B (DOM
  ~1071 MB/s M1 Max) after the chained same-column pendings
  re-entered the fused walk (the 0.6.33 correctness bail was wider
  than the bug); ubuntu referee reads 2.6x–3.0x.
- flow-single rides 2.9x–3.5x vs ryml on ubuntu across the recent
  rounds (the flow-rooted fast path + the fused lenient walk under
  the recorder's classification).
- The JSON routes' residual vs simdjson is per-ISA codegen: on
  fair rounds it is single-digit percent on x86, and the named
  lever is the NEON arm codegen question (the in-place front vs
  ported kernels) plus item 06's codegen shape arms — not another
  walk-level arm (three dispatch-level attacks measured dead).

Every number is from the benchmark harness; every attempted lever —
shipped or dead — is recorded in `benchmarks/PERF-LEDGER.md`.

## The ecosystem

| repo | what |
| --- | --- |
| `yeptris-ruby` | Psych-compatible FFI gem (no C extension) |
| `yeptris-py` | PyYAML-compatible ctypes package |
| `yeptris-rs` | Rust binding (crates.io; links `libyeptris`) |
| `yeptris-ts` | TypeScript/WASM binding (npm; emcc build of the engine) |

**A release is not a release until every runtime ships.** Every C
release publishes ALL FOUR binding runtimes at the lockstep version
— five runtimes live in total — ruby
(`{c-semver}.0` via the RubyGems trusted-publisher train), py
(`{c-semver}.0` via the PyPI trusted publisher on the tag push), rs
(the `yeptris` crate on crates.io via the release-plz trusted-
publishing pipeline), and ts (`yeptris` on npm via the emcc build).
A cut that lands the C tag alone is incomplete.

Version shapes follow each registry's law: rubygems and PyPI take the
four-component `{c-semver}.{binding-patch}` (`0.6.62.0`); crates.io
and npm enforce strict three-component semver, so rs and ts carry the
EXACT C semver (`0.6.62`) — the maximum lockstep their registries
accept. A binding-only fix on ruby/py bumps the fourth component
(`0.6.62.1`); on rs/ts it rides the next engine patch release.

Architecture: `PLAN.md`. FFI contract: `docs/FFI.md`. ABI pins:
`docs/ABI.md`. Streaming & zero-copy faces: `docs/STREAMING.md`. Security &
resource bounds: `docs/security.md` (policy: `SECURITY.md`). Board: `TODO.md`
(+ `TODO.impl/`, `TODO.restructure/`).
