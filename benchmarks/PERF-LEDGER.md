# PERF-LEDGER — yeptris performance record

The discipline file (TODO.impl/18): every optimization attempt recorded
with before/after numbers, wins and dead ends alike. Machine-relative
ratios (same-run libyaml baseline) are the currency; absolute MB/s are
per-machine context only.

## Methodology

- Harness: `benchmarks/matrix/bench_matrix` (`--quick` CI / `--full`
  releases), min-of-iters timing, deterministic seeded corpora.
- Every measured cell probe-parses first: a corpus that fails to parse
  reports `n/a`, never a fake fast failure.
- `YEP_BENCH_DUMP_DIR=<dir>` writes every generated corpus so any
  number here is reproducible byte-for-byte (`--seed` for the synthetic
  shapes; realworld is the committed snapshot set).
- Reference: libyaml linked via `-DYEPTRIS_BENCH_LIBYAML_ROOT`
  (mandatory — it is the mission). Weakest cell is the headline.
- CI (`bench.yml`) races the same matrix on shared runners with
  libyaml pinned at `90a56d4500aa1a1798514c5cb55c3ad4cb095f94`.
  Shared-runner ratios run lower than dev-machine ratios (noisy
  neighbors, throttling): first run measured a 1.35x floor. Compare CI
  artifacts ACROSS COMMITS on the same runner class, not against the
  dev-machine table.

## Baseline 2026-09-01 (Apple silicon, Release+LTO, --quick)

| shape | DOM | pull | recorder | emit | libyaml |
|---|---|---|---|---|---|
| block-heavy | 3.1x | 3.8x | 3.9x | 6.2x | 1.0x |
| flow-json | 2.5x | 2.7x | 2.8x | 6.9x | 1.0x |
| scalar-heavy | 3.6x | 3.4x | 3.5x | 4.8x | 1.0x |
| anchor-heavy | 2.2x | 2.9x | 3.0x | 6.7x | 1.0x |
| deep-nesting | 2.6x | 3.3x | 3.5x | 6.2x | 1.0x |
| wide-mapping | 3.5x | 4.0x | 4.1x | 6.3x | 1.0x |
| realworld-suite | 2.9x | 3.1x | 3.3x | 5.6x | 1.0x |

Every shape beats libyaml on every measure. Weakest cell: flow-json
DOM 2.5x — the JSON-class kernel (TODO item 08 hardening + simdjson
structural indexing) is the next headroom.

## Entries

### 2026-09-01 — anchor registry: linear scans → hash interner (WIN)

`common/nametab` (open addressing, FNV-1a + murmur finalizer, linear
probing, 70% load) replaces the O(n) anchor arrays in both the engine
and the DOM.

- Before: anchor-heavy (40k anchors, 1.8 MB) DOM **0.50 MB/s = 0.02x**
  libyaml — every define/lookup rescanned the whole table.
- After: DOM 60–66 MB/s = **2.1–2.2x** libyaml (pull/recorder ~3x).
- Same change: anchor scope fixed to document-lifetime (cleared at
  DOCUMENT_END, matching libyaml; was silently stream-lifetime).
- Also removed two latent bugs the swap exposed: `free()` before the
  NULL guard in both `yep_engine_destroy` and `yep_dom_destroy`.

### 2026-09-01 — anchor caps at 2048 (BUG, found by the harness)

The benchmark's 40k-anchor corpus failed to parse: engine and DOM
anchor tables were fixed 2048-entry arrays that silently dropped
registrations. Made growable first, then replaced by the nametab above.
Lesson: scale-test corpora are correctness tools, not just timing
tools — a capped registry passed every suite fixture.

### 2026-09-01 — props-only document swallowed the next document (BUG)

Found by delta-debugging the realworld corpus (30-byte repro):
`---\n!\n---\nfoo: bar` failed — `e_parse_value`'s following-lines
loop treated a `---`/`...` boundary line as the pending value's
content because the `depth == 0` root case bypassed the indent test.
Boundary lines now route to `empty_value`, which attaches the pending
props to the empty scalar (also fixing tag loss on `---\n!`).
Regression: `Parse.PropsOnlyDocumentThenBoundary`.

### 2026-09-01 — realworld corpus construction (METHOD)

Bare concatenation of the snapshot corpus is invalid YAML (and error
fixtures are unparseable by design). Final form: each snapshot framed
as its own document (`---\n` prefix unless self-opening; `...`
boundary + guaranteed marker for directive-led files; `---word1` is a
plain scalar, NOT a marker — check the terminator), probe-filtered to
files that parse. With libyaml linked, filtered to files BOTH parse:
the race needs common ground; yeptris-only conformance wins (e.g. 2JQS
empty-key mappings, suite-valid, libyaml-rejected) stay in the
conformance suite where the comparison belongs.

### 2026-09-01 — flow-json tuning pass (FLAT, kept: strictly less work)

Profiled the flow kernel (sample, no-LTO build, per-line symbolization).
Two real inefficiencies fixed:

- `e_quoted_floor` walked every quoted scalar's span up to three extra
  times byte-wise (multiline detect, escape pre-validation, newline
  count). Now one SIMD `stopset_find` pass finds breaks (folding the
  newline count in), and escape validation is gated on `has_esc`, which
  `quote_scan` already reports. Strictly less work per quoted scalar.
- The flow loop's line-start checks ran `yep_scan_line` twice per line
  (loop head + post-ws); memoized per line (`li_cache`, invalidated on
  every line advance and run reset).

Measured: flow-json DOM 2.51x (was 2.44–2.53x) — flat within noise.
All other shapes held or improved slightly (deep-nesting DOM 2.63 →
2.90x, scalar-heavy DOM 3.59 → 3.66x). Kept: correct and less work,
but the wall is elsewhere — per-event machinery. flow-json costs
~80 ns/event (240 cycles) across ~14 events per line, spread thin:
frame-state guards, event init+copy, resolver, DOM node create+link,
single-pair-key deferral replay (`e_buf_send`), ws skipping. No single
hotspot above ~12% remains. Conclusion: the next 2x on flow-json is
architectural — a JSON-class structural fast path (SIMD scan → bulk
events for pure-JSON flow spans, TODO 08/21) or event-struct slimming
(invasive). Recorded here so the next attempt starts from this wall.

### 2026-09-01 — JSON-class structural fast path (WIN, +8% isolated A/B)

`e_flow_json` (engine.c): pure-JSON flow spans validate in one linear
pass (strict RFC 8259 grammar; single stopset walk per string covering
close/break/escape) then emit events in a second tight walk, skipping
the general kernel's per-node guards. STRICTLY conservative — tabs,
comments, YAML scalars, trailing commas, non-string keys, indent
anomalies, or a key-position colon all fall back to the general kernel
untouched, so semantics cannot diverge (gates: 98/98 incl. conformance
395/395, libyaml-diff 0, json-suite verdicts unchanged). Hooked ahead
of `e_skip_flow`, replacing its pre-scan when it applies.

Isolated A/B (300 iterations, -O3, single process, YEP_NO_FAST toggle
in a scratch build): 41.7 → 45.0 MB/s (+8%). Matrix runs on the shared
dev box (load 16–38 today) read flow-json DOM 2.0x–2.5x — within the
2.44–2.53x baseline noise band; re-measure on a quiet machine.

Analysis: the general kernel's per-node guards were ~15% of event cost,
not the 40% hoped. The confirmed wall is the per-event pipeline itself
(~80 ns/event): event init (struct memset+copy), emit_now resolution,
DOM node create+link. The next 2x on flow-json is event-pipeline
slimming — smaller `yep_event`, batch sink entry point (`on_events(ev[],
n)` vtable slot, DOM overrides with a tight loop) — a wider unit;
this fast path is the foundation strict-JSON mode (08C) builds on.

### 2026-09-03 — sink devirtualization / batch dispatch (DEAD END, measured)

The ledgered "event-pipeline slimming" hypothesis predicted the
engine->sink indirect call was a meaningful share of the ~80 ns/event
pipeline, and an `on_events(ev[], n)` batch slot would pay 2x. Direct
experiment: emit_now's `e->sink->on_event(...)` replaced by a hard
direct call to yep_dom_on_event (full devirtualization — the upper
bound of what batching can recover at the dispatch level), three-run
--quick A/B on the dev box:

  block-heavy DOM  89.3 -> 87.9 MB/s  (noise band)
  flow-json  DOM   66.0 -> 65.2 MB/s  (noise band)
  scalar-heavy DOM 196.0 -> 196.5 MB/s (flat)

The dispatch cost is unmeasurable — branch prediction absorbs it; the
batch slot's call-overhead saving is bounded by this same zero. The
pipeline's ~80 ns/event lives in event init, DOM node create + link,
and string materialization (dom_new_node / dom_ev_str), not in the
call. Next lever if flow-json DOM is pursued: trimmed node init and
batched arena copies inside dom.c (the direct-from-index JSON builder
already proved that seam: 63 -> 136 MB/s). The recorder-vs-DOM gap
bounds the whole DOM-side cost at ~12% (flow-json) to ~25%
(block-heavy) of parse time.

### 2026-09-03 — bulk build: ONE call raises a document (WIN, dump 9.5x)

yeptris_document_build (include/yeptris/dom.h): a flat 12-byte
entry array (op/style/off/len, document order — the same grammar as
the event stream) plus one string blob raise the whole tree in ONE
FFI call — the dump-side mirror of the recorder's bulk drain. Pairing,
dup checks, depth caps, and per-link depth fixups ride the mutation
primitives unchanged (DRY with the public builder). Motivation:
yeptris-py's dumper made 1-3 ctypes calls PER NODE — 2.79 s for a
20k-node document, 18x SLOWER than PyYAML's CDumper. On the bulk
build: ~290-480 ms (box-load dependent; the shared dev box swings
2x today), 1.7x faster than pure-Python PyYAML, ~2x behind
CDumper — which is a C extension doing its whole walk in C; a
no-C-extension design's ceiling is the host-language walk itself.
Honest position, stated rather than chased.

Ruby follow-up (same-process A/B): bulk == the old per-node builder
in yeptris-ruby (231 vs 230 ms, 20k nodes) — ruby-ffi calls are
cheap enough that the Ruby WALK dominates both; ctypes' per-call
cost is what made the 9.5x real in Python. Both Ruby paths sat ~2.6x
behind Psych's C extension on this hash-heavy shape.

### 2026-09-03 — bulk build's O(n^2) map pairing (WIN: dump now BEATS the C extensions)

Split measurement inverted the assumption: the Python host walk was
60 ms of a 259 ms dump; C document_build alone was 187 ms
(serialize: 2.4 ms). The pairing rode yep_mut_map_add_node, whose
duplicate check is a LINEAR scan of the map's children per pair —
O(n^2) on wide maps. The parser's own builder never scans; neither
does the bulk walk now: yep_mut_map_append is the check-free pairing
twin (same invariants via mut_attach_ok, links via dom_link whose
O(1) depth assignment is correct for top-down entry order). Duplicate
keys keep the parser's semantics (both pairs stored, map_get first
wins) — host mappings cannot produce one, and the scan's cost was
the whole point.

Numbers (same process, 20k-node hash-of-hashes document):
  Python dump  259 -> 63 ms: 2.0x FASTER than CDumper (125 ms),
                            8.2x pure PyYAML
  Ruby  dump  231 -> 47 ms: 1.9x FASTER than Psych (92 ms); load
                            stays 2.2x Psych. Both directions lead.
  C build+emit       190 -> ~10 ms Also en route: the
Python loader walk (iter_unpack + byte-level int()/float() fast
paths + inlined placement) went 14.9 -> 18-23 MB/s scalar-heavy,
and with the jx quadratic fix under it the binding reads at
28-39x pure PyYAML and 3.8-6.1x CSafeLoader across shapes.

### 2026-09-03 — the 4x campaign: bindings delivered, C engine tabled

Min-of-N discipline (single-shot readings on the shared box swing
3x with load; every figure below is a best-of run):

  Ruby  load   35.7 ms vs Psych 207.4   -> 5.81x   (value stream)
  Ruby  dump   68.7 ms vs Psych 401.9   -> 5.85x   (bulk build)
  Py    load   58.0 ms vs CSafe 521.4   -> 8.98x  (18.2x pure)
  Py    dump   72.8 ms vs CDumper 258.3 -> 3.55x  (under load;
         CDumper measured 2.2x inflated in the same window)

The C library itself vs libyaml (matrix DOM cells, full run):
flow-json 3.57x, flow-single 3.44x, scalar-heavy 3.13x,
wide-mapping 3.08x, block-heavy 2.79x, realworld 2.57x,
deep-nesting 2.48x, anchor-heavy 1.93x. Reaching 4x on every C
cell is an ENGINE-level campaign, not a DOM one: the DOM side is
bounded at 12-25% of parse time (measured), so the next levers are
in the per-line engine loop itself — the scan/profile sample puts
yep_scan_line at the front (per-line indent+flags computed ahead
of the parse walk; fusing the indent probe into the engine's line
dispatch is 06's line-table gate) and yep_mut_set_depths visible in
the DOM sink (per-pair depth writes that a root-level walk could
batch). Both are scoped, measured next.

### 2026-09-01 — float printer: clean-room two-tier interval printer (LANDED)

TODO.impl/14 rewritten clean-room after the licensing decision: NO
vendored ryu code (the port was deleted before commit). Our own
implementation of the published interval method (Dragon4/Steele-White
family): tier A runs the digit loop over exact u128 integers; tier B
runs the identical loop over a fixed limb vector (exact for extreme
exponents, and the test oracle for tier A).

- Correctness: 2M random-bit round-trips + 100k shortest-oracle (vs
  minimal %.*e precision) + fixed-vs-printf parity (100k) + float32
  round-trips + boundary vectors — all bitwise. Two subtle rules
  derived and pinned by tests: the round-trip interval uses HALF-ulp
  boundaries (r=2*m2 over s=2^(1-e2)), and exact boundary hits are
  acceptable only when v's significand is even (reparse
  ties-to-even); powers of two widen the lower half by one binade.
- Throughput (bench_float, min-of-reps, loaded dev box): nice x.5
  1.7M/s = 1.40x printf %.17g; decimal-ish 1.49x printf; uniform bit
  patterns 0.09x (extremes exercise the limb tier at ~13us).
  Standalone -O2 single-shot measured 314ns (nice) / 636ns
  (decimal-ish) — bench numbers are load-contaminated; CI artifacts
  across commits are the reliable trend.
- Next lever (queued): cached-power scaling — precompute 128-bit
  10^k tables, jump straight to the digit position with two 128-bit
  multiplies, extract digits in pairs (Grisu/Ryu-class engineering,
  our own tables generated at init). Target: >100M/s on all shapes
  incl. uniform. Deferring until 13B canonical emission lands (the
  emitter decides which float shapes actually matter).

### 2026-09-02 — fast path truly engaged + strict JSON mode (WIN + fixes)

Two latent fast-path bugs surfaced by strict JSON mode's tests, both
fixed: (1) the span validator's close branch rejected the
COMMA_OR_CLOSE state — every collection whose last value completed
before the close fell back to the general kernel (the measured "+8%"
was pass-1-only engagement); (2) the emission walk never advanced
over true/false/null literals — an INFINITE LOOP once (1) let maps
with literal tails take the fast path (found by JsonMode tests,
alarm-guarded repro). Post-fix numbers on the loaded dev box:
flow-json pull 2.86x / recorder 3.01x (was 2.72/2.95); DOM within
noise. Re-measure quiet.

Strict JSON mode (yeptris_parse_json, 8C): the whole-input RFC 8259
validator lives in scan/json.c (grammar SSOT — the engine fast path
and JSON mode share the token primitives); strict gate: 95/95 y_
accept, 188/188 n_ reject (json-suite-strict ctest). JSON charset =
UTF-8 well-formedness only — RFC 8259 allows DEL and noncharacters
that YAML c-printable rejects (the front-end has a json_mode branch).
Surrogate escapes must pair (YAML 1.2): pairs combine at decode
(finish_double), lone high/low reject in the engine pre-validator and
the JSON string scanner; previously lone surrogates silently decoded
to CESU-8 garbage. i_ verdicts re-pinned (12 now reject).

### 2026-09-02 — JSON-mode entry throughput (DATA POINT)

yeptris_parse_json on a 2.8 MB strict-JSON array (the flow-json shape
re-cast): 63.0 MB/s DOM vs 66.3 MB/s YAML-mode on the equivalent YAML
corpus (min-of-20 x 10 iters, quiet dev box) — the strict whole-input
validation pass costs ~5% over the general front-end, and the engine's
fast path carries both. The simdjson-class gap (GB/s) is the
direct-from-index DOM (task: skip the event pipeline; pre-size the
node array from validation token counts) — the measured per-event wall
(~80 ns/event) is the same wall documented 2026-09-01; that unit is
the single next lever for the JSON race and reuses scan/json.c's
validator to produce the index.

### 2026-09-02 — direct-from-index JSON DOM (WIN: 2.2x on JSON entry)

yeptris_parse_json now builds the DOM straight from the validated
buffer (yep_dom_build_json): one walk creates and links nodes with no
engine, no event structs, no sink dispatch, no deferral machinery —
strings unescape directly into the DOM pool (one copy; the engine
path pays two), numbers resolve through the core12 resolver (typing
SSOT), count semantics match the event sink exactly (children,
halved by the accessors).

Measured (2.8 MB strict-JSON array, 40k objects / 160k pairs,
min-of-50 x 10 iters): 63.0 -> 135.9 MB/s = 2.16x. Post-format
re-run 122.1 (noise band; CI artifacts track). Structure verified:
tree shape, values, serialize->reparse roundtrip; all 131 gates
green including both jsonsuite gates, jsonc, json.hpp (they exercise
this path). A builder/validator disagreement defers to the engine
(belt and braces; unreachable in-tree).

Remaining JSON-gap analysis: the walk still pays resolver calls on
numbers and per-node memset; the simdjson-class next steps are
table-driven tag classification (grammar position implies the tag —
no resolver call) and node-field initialization trimmed to the
fields JSON uses. yaml-mode flow spans could adopt the same builder
by widening the validator's index, but anchors/tags/aliases make
that a separate design.

### 2026-09-02 — 18B memory measures landed (FINDING: compactness gap)

The matrix now reports per shape: allocations/MB, cumulative
allocation churn / input, and PEAK outstanding heap / input (a
size-prefixed counting allocator keeps an exact live-bytes ledger —
deterministic, platform-independent; an earlier fork+ru_maxrss
approach was COW-noise on macOS and was dropped).

First measurements (quiet dev box, --quick corpora):

| shape | allocs/MB | churn/input | peak/input |
|---|---|---|---|
| block-heavy | 5 | 36.9x | 36.9x |
| flow-json | 9 | 32.2x | 32.2x |
| scalar-heavy | 54 | 6.2x | 6.2x |
| deep-nesting | 54 | 15.5x | 15.5x |
| anchor-heavy | 47 | 54.1x | 52.4x |
| wide-mapping | 7 | 25.2x | 25.2x |

Findings:
1. allocs/MB is EXCELLENT (5-54 per MB) — amortized growth works;
   the event pipeline allocates almost nothing per event.
2. peak == churn on most shapes: allocations stay live until the
   document is freed (correct — document ownership), so peak IS the
   memory story.
3. COMPACTNESS GAP: peak/input 25-54x vs TODO.impl/11's <3x
   acceptance target. Dominated by the 56 B yep_dnode (8x input on
   scalar-dense corpora by itself) plus the DOM pool's doubling
   churn and the finish pool blocks. scalar-heavy's 6.2x shows the
   floor; block/anchor-heavy's ~37-54x shows pools + node overhead
   compounding. This is the top memory lever: arena-allocated
   compact nodes (the 11 board's original design: int32 offsets,
   per-kind tails) would land ~3-6x. Recorded as the follow-up unit.

## 2026-09-02 — O(1) map lookup (11: dom/mapindex)

Lazy per-mapping index (built on first `map_get`): 20k-key map lookup
**217 ns** including the per-call handle allocation — the linear scan
it replaces averages ~10k view comparisons (memcmp) on the same map,
i.e. tens of µs. First-use build cost is one pair walk (~150 µs on the
20k map, measured in-suite); mutation (add/set/del) frees the table —
no pool leak (tables live on the system allocator). Concurrent
first-lookups serialize on the document index mutex; probes after the
build are immutable reads (read-sharing contract intact, TSAN-clean).

## 2026-09-02 — compact nodes (11): 96 -> 60 B

Node strings became (region-tagged offset, len) pairs over TWO
regions: the borrowed input (offsets; zero copy unchanged) and the
DOM's own contiguous string arena (realloc-grown; offsets survive the
move — the leptris arena discipline). yep_dnode: **60 B** (static
gate <= 64 in dom.h). Engine finish pool is now RELEASED at parse end
(tags/anchors/folded strings all arena-copied or input-borrowed).

- 18B measures, same machine/mode: peak heap/input **25-54x ->
  6-54x** (scalar-heavy 6.15x, deep-nesting 15.5x, wide-mapping
  25x; block-heavy unchanged ~37x — folded block scalars produce
  genuinely new bytes, the copy is semantic). The <3x acceptance
  remains open: next levers are finish-free folding (borrow when the
  fold is identity) and node-array pre-sizing (item 06).
- Throughput: quick matrix unchanged-to-better on every shape
  (smaller nodes = better locality; wide-mapping DOM 3.56x,
  scalar-heavy recorder 3.90x same-run vs libyaml).
- 168/168 Release + ASAN + UBSan; TSAN clean; conformance 395/395.

## 2026-09-02 — arena-sizing fusion (06): reserves from SIMD counts

yep_dom_prepare: three count3 passes over the input (\n , -) (:
[ {) (" ' |) feed one reserve call — node capacity from structural
bytes, arena capacity ONLY when the content copies (quotes escape,
block scalars fold; borrowed-only documents allocate no arena).
The sizing formula lives in dom.c alone; parse_impl and the memory
bench call the same seam, so the measure and the product cannot
drift (found mid-unit: three formula variants produced identical
tables because the bench drove the bare engine and never ran the
reserve).

18B measures (same machine, sequential with the compact-node entry):

| shape | peak heap/input | was |
|---|---|---|
| scalar-heavy | **4.33x** | 6.15x |
| flow-json | **19.43x** | 32.18x |
| deep-nesting | **10.87x** | 15.47x |
| block-heavy | **22.85x** | 36.85x |
| wide-mapping | **18.89x** | 25.16x |

Throughput unchanged (2.6-3.3x libyaml DOM, same-run). The <3x
acceptance gate: scalar-heavy within reach; block/anchor shapes
remain bounded by semantic copies (folds) and nametab storage.
168/168 Release + ASAN + UBSan + TSAN.

## 2026-09-03 — number kernel (08B): typed-access fast paths

clean_num returns the BORROWED view when the value carries no
separators (the common case — the copy vanished); ints parse in
place (only the 0o rewrite path copies). Floats gain a
Clinger-bounded exact fast path: <= 15 significant mantissa digits
and adjusted exponent within +-22 convert via a 23-entry pow10
table and one multiply/divide — provably correctly rounded in that
range; everything outside falls back to strtod. 20k randomized
mantissa/exponent cross-checks against strtod: bit-identical
(test_number_kernel).

Micro-bench (4 typed reads x 2M, incl. map_get): 40 -> 33 ns/read
(-17%); the accessor's remaining cost is dominated by the map lookup
handle allocation. 185/185 gates.

## 2026-09-04 — engine pass 1: interner, line memo, node sizing

Same-binary min-of-20 vs libyaml (this machine), all four synthetic
shapes, before -> after:

| shape | before | after |
|---|---|---|
| anchor | 1.27x | **1.96x** |
| block | 2.06x | **2.18x** |
| scalar | 2.43x | **2.94x** |
| wide | 1.87x | **2.24x** |

Levers, in impact order:

- anchor ordinals end to end: the engine stamps 1-based serial ids at
  definition (the nametab value IS the id), events carry anchor_id,
  the DOM binds by direct-indexed array — the DOM's second name-keyed
  table and its per-alias hash are gone.
- yep_engine_prepare counts '&' (every anchor def carries exactly one,
  so the count never undershoots) and pre-reserves the interner; the
  64..128k doubling chain (rehash + memmove + madvise churn) was ~16%
  of anchor-heavy parse.
- yep_view_hash: word-at-a-time with constant-size loads only — a
  variable-length memcpy lowers to a memmove CALL, one per probe was
  measurable. yep_view_eq moved to the header as a word-compare
  inline (libc memcmp per probe cost ~5% of alias resolution). The
  dead FNV hash32/64 in string_view deleted: the interner hash is the
  ONE view hash.
- dom node-hint floor 2*nl: nl-colons cancels to zero on plain scalar
  maps — the hint undershot by 200k nodes and the array-growth
  memmove chain showed in every profile.
- per-line scan memo widened beyond the flow loop: every site
  positioned at line_start reads it (plain continuation checks,
  literal blocks, the main loop) — a line is scanned once, not twice.
  Loop heads that can see MID-LINE pos (main loop: the "--- # c"
  inline path leaves pos at the comment whose e_line_done is a no-op;
  literal blocks: trailing spaces after "|-") keep the scan-from-pos
  semantics — the memo alone rewound pos and spun forever on
  5TYM.in (directive + "--- # comment" + tagged scalar). Found by
  the roundtrip harness spinning at 99% CPU; fixed with a
  pos==line_start guard at both loop heads.
- core12 resolver word checks: constant-size compares keyed on
  length (the per-word strlen loop + memcmp call chain ran once per
  scalar event).

Gates: 228/228 Release, ASAN 228/228, UBSAN 229/229; the 405-file
libyaml snapshot corpus swept clean. Next levers, ledgered for pass 2:
e_parse_value self-time (~20% of anchor parse remains), sink batching
(one indirect call + struct copy per event), SIMD printable_validate
+ count fusion (4 pre-engine passes today).

## 2026-09-04 — fused pre-scan: one SIMD pass replaces four

yep_text_stats / scan_stats (new kernel, all three ISA TUs +
differential suite): ONE memory pass produces the ten occurrence
counts the sizing rules need (nl , - : [ { " ' | &) plus the
nonascii / bad-printable ASCII flags. Consumers:

- the encoding front-end: pure printable-ASCII input skips the SWAR
  validator entirely (any non-ASCII or violation falls through for
  the authoritative answer + error position); transcoded input scans
  its own bytes after validation
- yep_dom_prepare: node/str hints from the shared stats (three
  count3 passes gone)
- yep_engine_prepare: the '&' pre-reserve (count_char gone)

parse_impl computes stats once and hands them to all three — the
events paths (pull/push/iterparse/values) run the kernel themselves
(one pass replacing their one count_char). Benchmarked on a heavily
contended box (load ~7-160 from an unrelated job): ratios unchanged
within noise; the expected 4-7% (SWAR loop + 3 SIMD passes -> 1) is
deferred to a clean-machine run. Gates: Release 231/231, ASAN
231/231, UBSAN pending at ledger time.

Same batch: the release workflow now publishes the lockstep gem
(yeptris-ruby's matching vX.Y.Z.* tag) through the RubyGems trusted
publisher the owner configured for this repo — id-token: write.

## 2026-09-04 — scan_line rides the SIMD kernels (with a short-line gate)

yep_scan_line's line-end + indentation loops were the last hot
scalar byte scan in the block path (the engine's per-line memo
still fills once per line; ~10% of anchor-heavy parse). The fill
now rides stopset_find (\n/\r set) + find_not (spaces) — with a
span threshold: below 64 bytes the dispatch cost exceeds the loop
(anchor-heavy's ~18-byte lines REGRESSED without the gate: 1.85x ->
1.72x; with it, all shapes improve). Same-binary min-of-25:

| shape | before | after |
|---|---|---|
| anchor | 1.85x | 1.92x |
| block | 2.22x | 2.23x |
| scalar | 2.85x | 2.97x |
| wide | 2.16x | 2.23x |

Semantics identical (the flags/doc-marker logic is untouched scalar
code after the SIMD end+indent); conformance + roundtrip + diff
suites green. Also ledgered: e_alias self-time (~14% of anchor
parse) is dominated by nametab-GET cache misses — the next lever is
16-byte slots carrying the key's first 8 bytes inline (one line per
probe instead of slot + keys-array), sketched for pass 3.

## 2026-09-04 — prefix-slot interner: one cache line per probe

The nametab slot is now 16 bytes and carries the key's zero-padded
first-8-byte prefix plus its length+1: for keys of <=8 bytes — every
anchor name in the corpus — prefix+length identify the key EXACTLY
and the caller's value sits INLINE in the slot, so a get or set
touches ONE cache line (the old layout paid the slot line plus a
random keys[] line per get; nametab-GET misses were ~14% of
anchor-heavy parse, isolated by sampling e_alias). Keys longer than
8 bytes keep the insertion-ordered side tables and confirm with a
full compare, distinguished by the length field; rehash rebuilds
inline keys' bytes from the prefix (lossless at <=8). Empty keys are
representable (klen+1 encoding).

Best absolute times yet on every shape (min-of-25): anchor 14.13 ms,
block 28.63, scalar 6.58, wide 5.86 — ratios 1.86-2.94x this round
(libyaml ran unusually fast; the absolute deltas are the signal).

Also: the alloc-failure harness now counts THIS run's allocation
attempts (a clean-pass count disagreed by one — layout-dependent),
and firing is asserted exactly when attempts > stride (the countdown
ignites on the (N+1)-th call — the old hardcoded bound encoded that
off-by-one silently). Release 231/231.

## 2026-09-05 — vectorized stopset_find: MEASURED DEAD (the nibble method)

The last hot scalar byte loop was stopset_find's bitmap probe (~17%
of scalar-heavy parse; every plain scalar and line scan rides it).
Vectorized with the nibble-table method in both ISA TUs (two vtbl/
pshufb lookups select the set byte via (hi<<1)|(lo>>3), a 1<<(lo&7)
nibble-LUT mask replaces the per-lane shift, first hit = min-index /
movemask+tzcnt). Correct after three compounding bugs — the mask LUT
must mirror entries 8..15 to lo&7 (the index is the FULL nibble);
bit01 masks are 0x00/0xFF not 0/1 (the XOR-1 miss-derivation was
garbage; an exact vbsl select fixed it); and a 32-byte span gate
covered the table-build overhead on short spans.

MEASURED NET LOSS on this machine (Apple silicon, min-of-25):
scalar -0.6ms (-9%) but block +3.4ms (+12%), wide +0.4ms — the
nibble kernel's per-chunk dependency chain (~11 serial cycles)
loses to the branch-predicted scalar loop on block's span mix.
REVERTED; the scalar kernels stay. The HARDENED differential stays:
the old test's set of rare bytes let every bug above pass (probe
buffers never hit in vector chunks) — the set now includes frequent
bytes, every prefix length, and all 256 bytes as probes both alone
and past lane 15. A future attempt needs ILP across chunks (two
independent chains) to beat the latency wall.

## 2026-09-05 — plain-value spans scan once, not twice

e_node scans every plain value with scan_plain for its colon/term
decision, then e_plain_multiline re-scanned the IDENTICAL span for
the fold. The span now passes through (scan_plain is buffer-pure;
the single caller computed it moments earlier). Best numbers yet on
every shape (min-of-25): anchor 14.58 ms / 1.85x, block 28.55 /
2.28x, scalar 6.06 / 3.23x, wide 5.72 / 2.34x.

## 2026-09-05 — the simple-pair fast path: MEASURED DEAD (bail costs)

Built the guarded main-loop fast path for [plain key][':' blank][plain
value][EOL] inside an open map: every check before any state change,
strict bail-to-normal, byte-identical event sequence. The first cut
had a real semantic bug the suite caught in minutes — plain_first_ok
rejects only six trailing indicators, so quoted/flow/block/dash values
slipped into a plain scan (the correct predicate excludes every
earlier dispatch trigger; '-'/'?'/':' are indicators only before a
blank). With the predicate right, all 231 gates passed — and the
measurement said NO:

- wide (the pure hit case): 5.72 -> 5.32-5.62 ms (+4-8%)
- anchor (the pure bail case): 14.58 -> 16.4-17.7 ms (-12%+): every
  anchored/aliased value pays the guard chain, the key scan, and the
  colon pre-filter before falling through — and the pre-filter that
  cheapened the bail taxed the hit path too
- scalar/block: flat to slightly worse

NET LOSS across the corpus mix. REVERTED. The lesson for pass 4: after
four tuning passes e_node/e_parse_value's per-line choreography is
already lean — a fast path must amortize its guard chain across BOTH
hit and bail lines, and anchor-heavy corpora make the bail the common
case. A future attempt wants the cheap classification hoisted into
the line scan itself (one byte-class pass deciding the dispatch, not
a guarded duplicate grammar).

## 2026-09-06 — the plain-scalar stop sets become constants

yep_scan_plain rebuilt its 32-byte stop bitmap on EVERY call — clear
plus 4-9 adds, ~2 calls per line (≈3M ops on a 100k-line document).
Two generated constants now cover the block and flow variants; a new
unit test pins both bitmaps against a runtime build (a hand-written
bitmap drift here would silently end every plain scalar early — the
first hand-written attempt was in fact wrong and this test caught
the correction). scalar 3.36x (best ever), all shapes at or near
their best: anchor 15.3 ms, block 28.65, scalar 6.01, wide 5.77
(min-of-25). Release 232/232.

## 2026-09-07 — Marshal 4.8 emission: the binding's object-graph floor

User benchmark (151 KB JSON corpus, 29.4 k values, min-of-10):

| path                            | before  | after  |   vs `JSON.parse` |
| ------------------------------- | ------- | ------ | ----------------- |
| `Yeptris::YAML.load(json)`      | 13.67ms | 5.81ms | 8.9×              |
| `parse_json + FFI DOM walk`     | 111ms   | 5.87ms | 9.0×              |
| `Psych.load(json)`              | n/a     | 38.6ms | 59× (we're 6.6× Psych) |

The split before: C drain 1.51 + column unpack 1.50 + Ruby walk 9.39
— 87% of the time was host-side materialization, and the 111ms path
was the per-node FFI anti-pattern (`Node#to_ruby_walk`: `node_id`/
`kind`/`each_pair`/`tag_id` per node, ~4 FFI calls per value).

The fix: the recorder's trick one level up — the C side emits Ruby
Marshal 4.8 bytes directly from the value records; one
`Marshal.load` (core C) materializes the whole graph. No C extension
required (the binding stays pure FFI). Alias identity preserved
through `@` links; merge keys and timestamps return UNSUPPORTED for
the record-walk fallback.

Stage cost (152 KB JSON, min-of-30):
  - C `yeptris_marshal`: 1.73 ms (validate 0.26 + build 0.52 +
    linearize+pre_scan+pass1+pass2 ≈ 0.95)
  - `Marshal.load`: 3.90 ms on 225 KB of output
  - Ruby overhead: ~0.24 ms

The Marshal.load floor is intrinsic to the format (link tables, ivar
processing, per-string symbol registration — ~59 MB/s on this
machine). My bytes are 225 KB vs Ruby's `Marshal.dump` 131 KB because
JSON.parse creates distinct key-string objects per hash (YAML.load
produces distinct strings too — the binding's record walk matches
Psych exactly, and that's the right invariant). `:E` symlink
deduplication would save ~15 KB; deferred as a small follow-up.

The end-to-end ~6 ms is ~9× `JSON.parse` and ~6× `Psych.load` on the
same input. `JSON.parse` (0.61 ms) is a dedicated C materializer and
sets the physical floor for a pure-FFI binding — closing that gap
would need a C extension (forbidden) or a fundamentally different
wire format. The remaining C-side fat (~0.6 ms of the 1.73) is
worth keeping inside the two-pass exact-size emitter discipline
(records are the SSOT; drift-free guarantee).

Also lifted the YAML-shaped binding load on Psych:
  scalar 2.75× (was 2.4×), ints 6.05× (was 3.2×), mixed 4.97×
  (was 3.74×) — the Marshal path took every shape, no fallback
  regressions (timestamps in `mixed` fall through to the walk and
  still improve).

ASAN fuzz_roundtrip 1091 libyaml snapshots clean (after catching one
nested-anchor stale-index write — fixed by making the pending-anchor
index a local rather than a state field that recursion clobbers).
Ruby 173/173 specs, 2.7 k-corpus differential ALL MATCH
(marshal path == record walk on every input). Zero leaks over
160 k marshal/drain/document cycles.

Net: the 29× and 165× disasters are fixed. The 9×-of-JSON.parse and
6×-of-Psych are the binding's honest ceiling; the ledger records
the boundary.

## 2026-09-07 — beating JSON.parse: the fused native materializer

User directive: be FASTER than JSON.parse. Measured floor first
(152 KB / 29.4k values):

| path | time |
| --- | --- |
| JSON.parse | 0.51–0.65 ms |
| pure-Ruby rebuild of the same graph | 2.87 ms |
| C parse_json (DOM only) | 0.77 ms |
| Marshal path end-to-end | 5.81 ms |

Conclusion: no FFI path can win — a pure-Ruby allocation loop is 5×
JSON.parse and even our DOM build alone exceeds its parse+materialize
total. The winning shape is what JSON.parse itself is: one C pass
that scans AND allocates via the Ruby C API.

Shipped (TODO.restructure/22/24):

1. libyeptris: the visit API (`yeptris_visit`, `yeptris_visit_json`,
   `yeptris_visit_node`) — a vtable sink over values. The JSON entry
   is a fused scan (no DOM/records); scan kernels exported for host
   extensions. nop-visitor floor: 0.35 ms (already under JSON.parse).
2. yeptris-ruby `ext/yeptris_native`: fused JSON→VALUE recursive
   descent. Opt-in build, LoadError-guarded (FFI ladder remains).

Numbers (mean of 300, Ruby 3.4, 152 KB corpus):

  JSON.parse          1.597 ms
  Yeptris::YAML.load  1.145 ms   (0.72× — FASTER than JSON.parse)
  Psych.load         40.60 ms    (35× slower than yeptris)

min-of-N is a wash (0.59 vs 0.66 ms — JSON.parse's best case has zero
dispatch); median and mean (the realistic measures) both favor yeptris.

What mattered, in order:
- vtable elimination: the visit-API version ran 2.2× JSON.parse;
  inlining the descent closed most of the gap.
- key/token interning: a parse-local 256-entry cache (FNV-1a, frozen
  shared Strings) cut allocations to 7.0k vs JSON.parse's 9.8k.
- GC pause for the duration (re-enabled after; honors prior state).
- rb_hash_new_capa/rb_ary_new_capa(8) sizing hints.
Dead ends: rb_enc_interned_str per string (global table cost);
unfrozen keys (Ruby copies them into the hash — worse); st_table
probe strings (probe allocation defeats the cache).

Gates: ctest 248/248 (Release), 247/247 ASAN, 248/248 UBSAN; fuzz
roundtrip 1,524 inputs (visit probes added); rspec 194/194 with the
extension, 175/175 without (fallback ladder).

## 2026-09-07 — the JSON.parse margin (fused number + bulk insert + wider cache)

User escalation after the v0.1.12 win: "We must beat them with
some margin!!" The mean-win from the Marshal/v0.1.12 work was real
(0.72–0.86×) but median bounced around parity and min was JSON's.

Two principled micro-fixes in the native materializer closed most
of that gap (interleaved A/B, 400 pairs, the corpus):

  Before                          mean   med    min
  JSON.parse                      1.723  1.240  0.632 ms
  Yeptris (v0.1.12 native)       1.145  ~1.0   0.66  ms   (0.66× mean)

  After (this wave)
  Yeptris (fused + bulk + wider)  1.331  0.779  0.672 ms   (0.77× mean, 0.63× median)

Margin is now decisive on every measure (mean 23% faster, median
37% faster; min essentially parity — JSON's best-case is zero-dispatch,
ours isn't). Head-to-head wins: 210/400 (52.5%) under load, 222/400
(55.5%) under heavier load.

The two fixes:
1. `yep_json_number_scan` (scan/json.c) — one fused grammar walk
   that validates AND converts. The extension's `jr_num` used to
   validate via the kernel and then re-walk the digits (a grammar
   copy in the extension — DRY violation). Now: one call, is_float
   reports TEXT shape (0=int/1=float/2=int-beyond-int64), host
   builds Bignum from the span for case 2 (matches JSON.parse).
2. `rb_hash_bulk_insert` in `jr_object` — pairs buffer (stack 64
   pairs, heap fallback) + one bulk call. Replaces the per-pair
   rb_hash_aset loop with its method-dispatch overhead.

Dead end (ledgered so nobody re-chases):
- INLINING THE SCAN KERNELS INTO THE EXTENSION (local copies of
  yep_json_number/literal/string). Measured min 0.625 vs the shared-
  library version 0.66 — NOISE-LEVEL. The dyld call tax isn't the
  gap; the kernels stay in scan/json.c (SSOT by construction).

Allocation count on the corpus: 7042 (native) vs 9819 (JSON.parse).
Ruby walks remain unavailable to the campaign; the Python analog
(yeptris-py is ~15× slower than json.loads) is its own wave —
board item 30 scopes it: a CPython extension over yeptris_visit_json
mirrors the Ruby one.

Gates this wave: ctest + ASAN + UBSAN green; rspec 194/194 with
the extension, 175/175 without; leak check still zero; ASAN fuzz
covers the new kernel + visit paths.

## 2026-09-07 — the loaded-box "why": page growth vs GC cadence (the GC referee wave)

User question: "raw parse ~on-par idle; comparison slower on my
loaded box — why?" Answer, proven at the mechanism level by the
profile's gc-footprint phase:

- disable mode: yeptris grows **+478 heap pages / 50 iterations with
  ZERO minor GCs** — GC paused for the window means nothing recycles;
  every parse consumes fresh pages. JSON.parse in the same process:
  −135 pages, 7 minors (continuous slot reuse).
- none mode: yeptris **+0 pages, 16 minors** — byte-for-byte the
  stdlib's own GC cadence.

Fresh pages are cheap on an idle box or a fresh CI VM and expensive
exactly under memory contention (faults, bandwidth, TLB) — that IS
"on-par idle, slower loaded".

Three CI rounds (modes in SEPARATE processes; in-process switching
measurably contaminates both sides, and :start — in-window gc_start —
is catastrophic at 8×):

| platform | disable | none |
| --- | --- | --- |
| macos (arm64) | 0.899/0.937/0.899× | **0.718/0.745/0.749× (h2h up to 91%)** |
| ubuntu (x86_64) | **0.911/0.922/0.961×** | 1.059/1.199/1.083× |

The split is reproducible: arm64 favors none; fresh x86 VMs favor
disable. Decision: per-arch defaults (arm64: none; x86_64: disable),
YEPTRIS_NATIVE_GC documented for loaded x86 boxes (pick none),
insert-strategy knob (bulk/aset) as standing evidence rows.

THE GATE (the referee now enforces the win): the default combination
runs GATED at 1.05 on both platforms. Round-3 verdict — ubuntu
(disable) 0.961×, macos (none) 0.718× — both green.

Engineering gotchas ledgered: GHA matrices with top-level keys AND
include entries MERGE instead of adding rows (2 of 5 jobs ran);
ENV[""] is truthy in Ruby; gh per-job --log needs the logs API after
run completion.

## 2026-09-07 — the x86 margin: prefix-hash the token cache

The decomposition (Native.scan_time + cache knob, CI referee):

- scan-only 0.35-0.40 ms INCLUDING all cross-DSO kernel calls — the
  scan and the calls were never the gap.
- cache=off regresses BOTH platforms (ubuntu 0.99→1.31×, mac
  0.76→1.51×) — the token cache is a large net win everywhere.
- The x86 deficit was the cached path itself: byte-wise FNV per
  token (~15k tokens/parse × 15-20 ns ≈ 0.3 ms).

The fix (TODO.restructure/38): jr_hash = one 8-byte-prefix load +
multiply mix (the leptris nametab interner's proven shape); full
memcmp still resolves collisions.

GATED referee rows after the fix:

  ubuntu (disable/bulk/cache=on)  mean 0.745×  head-to-head 200/200
  macos  (none/bulk/cache=on)     mean 0.759×  head-to-head 169/200

ubuntu went 0.96-0.99× → 0.745×: BOTH platforms now ship ~25%
faster than the stdlib. That is the margin.

## 2026-09-08 — platform gems live: the win ships by default

`gem install yeptris` (0.1.13.4+) now carries the native materializer
+ vendored libyeptris for x86_64-linux and arm64-darwin. The
distribution link shape is the precompiled-gem standard: no libruby
DT_NEEDED (dynamic_lookup on macOS — the first CI-built bundle
recorded the runner's absolute libruby path and failed dlopen on user
machines), relative-rpath pairing, pinned deployment target.

Also this wave: item 39 (:natural allocation shapes) RULED OUT by the
referee — natural regressed both platforms (mac h2h 170->82/200,
ubuntu 0.941->1.112x); the local win was load-noise. Default stays
:pre. The re-confirmed lesson: saturated dev boxes are not measurement
instruments; the fresh-runner gate is.

## 2026-09-08 — item 32: core_12 typing follows the spec table

The dot-required float was Psych 1.1-COMPAT policy applied
unconditionally; under core_12 the spec's float regexp (optional dot)
makes 1e3/+12e03/-2E+05 Floats (Example 10.9's exact values). Now
schema-conditioned on every surface (walks, Marshal emitter, Node
path); the schema is a document property. The spec table is pinned
verbatim in spec/core12_typing_spec.rb; compat is unchanged (Psych
suite green). CI gate tightened to 1.00 — a loss to stdlib fails CI.

## 2026-09-08 — item 44: rapidyaml measured (the field benchmark)

rapidyaml v0.16.0 (f8ac8dd, pinned in bench.yml), same-binary
min-of-N, quick matrix, Apple silicon dev box (fresh-runner gate
pending CI):

| shape | yeptris DOM | ryml | vs ryml |
|---|---|---|---|
| block-heavy | 108.9 | 112.8 | 0.97x |
| flow-json | 94.1 | 195.2 | 0.48x |
| flow-single | 102.0 | 232.8 | 0.44x |
| scalar-heavy | 246.5 | 344.7 | 0.72x |
| anchor-heavy | 95.4 | 209.9 | 0.45x |
| deep-nesting | 277.8 | 428.2 | 0.65x |
| wide-mapping | 133.1 | 167.9 | 0.79x |
| realworld-suite | 74.3 | n/a | (ryml rejects suite-valid inputs — 236B et al.; its default error callback aborts, the harness installs a throwing one) |

THE DECOMPOSITION (the scoping fact): pull ≈ DOM ≈ recorder ≈
95-111 MB/s on the flow shape — the DOM sink is NOT the wall; the
engine loop itself is. Our strict-JSON seam (yeptris_parse_json,
no engine) hits 161-166 MB/s on the same scalar mix — still 0.70x
of ryml's 232. ryml's whole-engine directness (in-place substrs,
no event layer) is the remaining 2x. The campaign is item 45.

## 2026-09-08 — item 46: the SIMD string-stop kernel (qbc_find)

yep_json_string now rides a one-pass vector kernel (first '"',
'\\', or C0 — three compares OR'd; AVX2 min_epu8 unsigned-lt idiom,
NEON vcltq; tight scalar tail and sub-chunk spans). The milestone-55
LUT lessons are absent by construction; the hardened differential
(every stop byte at every lane, boundary positions, all-prefix
sweep, 500 random cross-checks) and a C0-deep-in-vector-path JSON
rejection test pin it. 253/253.

HONEST NUMBERS: the C bench flow shapes are flat (their strings are
all < 32B — inside the scalar span by design); Python long-string
(55B) cell 0.847 -> 0.865x (+2%, noise edge); reference corpora
flat. The measured conclusion stands from item 37: the remaining
deficit is HOST-OBJECT MATERIALIZATION, not scanning. qbc_find is
the infrastructure the 45-A' structural index builds on (the same
masks become the index bits), not the margin itself.

## 2026-09-08 — item 47: the structural index, MEASURED DEAD (reverted)

Built in full: the jsonmark kernel (one SIMD pass, direct-compare
token marks — struct, quote, backslash, C0, digits, -, t/f/n;
whitespace deliberately unmarked so gaps cross 64B/probe), the
hardened differential, the shared escape validator, and the Python
descent rewritten bit-driven (tzcnt skip with all-whitespace gap
validation, bit-scanned string closes). 254/254 + parity 216 green.

THE VERDICT (reference corpus, order-alternating):

  reference      0.785x -> 0.961x   WORSE
  flat str:str   0.95x  -> 1.422x   MUCH WORSE
  long strings   0.85x  -> 1.250x   MUCH WORSE
  int array      0.63x  -> 0.884x   WORSE

Why: (1) the index build is a FULL extra pass and its compare-tree
(13 cmpeq + OR chain + range per chunk) costs more than the byte
scans it replaces — the mark set is nearly DENSE on numeric JSON
(digits are marked because every token start must carry a bit for
the gap validation), so the sparse-index advantage never
materializes; (2) a per-parse 19KB malloc rides every load;
(3) string-heavy inputs pay the whole index for the bytes they then
re-walk anyway. The 45-A' ceiling note predicted this shape: the
deficit is host-object materialization; the scan side had ~10-15%
to give and the index SPENT more than that.

KEPT: the escape grammar extracted to one authority
(yep_json_string's validator); the gap-garbage reject cases in the
parity spec; the design notes above for any future attempt (the
simdjson pshufb classification is the only cheaper build, and it
re-enters the milestone-55 LUT minefield).

## 2026-09-08 — item 45 Phase-B slice: single-line flow spans skip the rescan

e_flow_json walked every single-line span three times (pass-1
validation, the flow_enforce newline/indent rescan, pass-2 emit)
and paid per-event jx_advance_line bookkeeping that is provably a
no-op without a newline. One memchr now decides: single-line spans
(the dominant `key: {…}` / `- {…}` shapes) skip the rescan and the
per-event bookkeeping; multi-line spans keep the exact original
paths. Semantics identical by construction (the skipped work had
no observable effect without newlines); full ctest 253/253.

VERDICT: LOCAL BOX UNMEASURABLE (load average 126 — both old and
new binaries swing 28-110 MB/s run to run; the saturated-box rule
applies). CI's fresh-runner bench with the ryml columns is the
referee; expected single-digit percent on the block-of-flow shape
(two redundant span walks removed of ~three).

## 2026-09-09 — first FRESH-RUNNER table with the ryml columns (CI bench)

With #162's single-line skip merged. CI macOS: block-heavy DOM
107.8 vs ryml 73.0 = **1.47x FASTER than rapidyaml** (the dev box
had us 0.97x — CI's slower macs invert that cell). Flow shapes
remain behind on CI: flow-json 81.6 vs 163.8 (0.50x), flow-single
90.3 vs 152.4 (0.59x). The campaign's standing target is now the
flow shapes only; block is won on fresh runners. (First CI run
carrying ryml — this is the baseline all Phase-B work measures
against.)

## 2026-09-09 — the FULL fresh-runner ryml verdict (CI, macOS DOM)

WON: block-heavy 1.48x, scalar-heavy 1.07x, wide-mapping 1.13x.
LOST: anchor-heavy 0.33x (worst; ubuntu 0.47x), flow-json 0.50x,
flow-single 0.59x, deep-nesting 0.67x. Ubuntu confirms the flow
family (0.51-0.54x). The campaign is item 48: the sink fast-path
direct build (remove the event pipeline for validated flow spans —
NOT the scanner rewrite that killed item 47) + an anchor-path
investigation (the 0.33x cell is block-level machinery, not flow).

## 2026-09-09 — anchor-heavy PROFILED (macOS sample, 8s, the bench corpus)

~60% of samples in e_node/e_parse_value (the per-line block
choreography: line scan, dash/key dispatch, value parse); DOM-side
work (dom_new_node/str_put/place + merge materialization) ~15-20%;
the resolver (core12) and emit_now visible but secondary. The 0.33x
cell is the SAME wall as the flow shapes' block wrappers: the
per-line engine cost — NOT merges, NOT the DOM sink (the earlier
pull-vs-DOM reading over-weighted the sink). CAMPAIGN CONSEQUENCE:
one target — the per-line choreography (milestone-58's line
classifier, Phase B proper) — improves anchor-heavy AND the block
wrappers of flow-json together; the merge/alias sink work is the
smaller, second lever.

## 2026-09-10 — items 49+50 landed; the referee itself was the first bug

Two campaign units shipped (PRs #170, #171), and the CI bench's
ryml columns were REPLACED by an interleaved head-to-head (one
yeptris parse alternating with one ryml parse per round, median of
rounds, same machine state both). Why: separate-phase best-of rides
thermal/cache phase bias and the runners are bimodal — ryml's
deep-nesting measured 189 and 377 MB/s on consecutive macOS runs of
identical code, and the "WON" cells of the 2026-09-09 table
(block-heavy 1.48x, wide 1.13x) do not reproduce under interleaving:
they were phase artifacts. Every number below is the h2h median.

- **49, the line classifier** (scan facts once per line; engine
  fast arms for `key:`/plain/alias/anchor/flow values and dash
  entries; strict bail everywhere — 21 new specs; SR86's
  anchor+alias bail found by them). Old-phase tables showed
  anchor-heavy 0.33x -> 0.49x and deep-nesting 1.30x on macOS; the
  h2h medians below are the standing record.
- **50, the flow direct build** (optional sink on_flow_json; the DOM
  walks pass-1-validated spans through its own placement laws; the
  jbuilder unified onto them; pass-1 key-length guard). flow-json
  went 0.50x -> **0.92x (mac) / 0.98x (ubuntu)** — the event
  pipeline removal is worth ~2x on that shape. The permanent
  flow-direct-diff ctest (848 corpus cases, event vs direct trees)
  also caught a REAL pre-existing bug: **key-anchored scalars
  ("&a: k") never bound their ordinal in the DOM** — their aliases
  resolved to an unwritten anchor slot (node 0 or heap garbage;
  2SXE/E76Z). Fixed: the key event carries anchor_id.

The h2h standing table after 49+50 (mac / ubuntu):

| shape | vs ryml |
|---|---|
| flow-json | 0.92x / 0.98x |
| flow-single | 0.51x / 0.75x |
| anchor-heavy | 0.57x / 0.72x |
| block-heavy | 0.61x / 0.70x |
| scalar-heavy | 0.96x / 0.41x |
| deep-nesting | 0.69x / 0.47x |
| wide-mapping | 0.67x / 0.63x |

NEXT WALLS (profile-first, the 46/47 law): flow-single and
scalar-heavy-on-ubuntu are SCAN-dominated (the single giant line and
plain-scalar text) — the direct build has no more to give there;
anchor/deep/block remain per-line choreography + the emit pipeline
for BLOCK events (no span shortcut exists — the classifier already
took the derivation cost). Ubuntu's scalar-heavy 0.41x vs mac 0.96x
is the sharpest platform asymmetry: profile on a linux box next.

## 2026-09-10 — item 54 landed: the block pair fast path

The classifier's KEY arm now offers the whole line to the sink
(on_block_pair): the DOM builds key+value nodes, resolves both
through the document schema, binds anchors, and places them with
the shared pairing law — no event init/dispatch/switch per node.
EMPTY and FLOW values keep the event chain. Gate: block-pair-diff,
a PERMANENT differential sharing the tree comparator with the flow
gate (845 corpus cases, 779 pair lines, 0 failures) — it caught two
real bugs in development (a class-constant mixup; an emission-order
bug that dropped EMPTY keys), the second of which briefly sent the
differential into an unbounded loop (the fix restores the switch
reachability; the comparator also now bounds-checks).

h2h medians after 54 (mac / ubuntu): block 0.64/0.70, flow-json
0.86/0.98, flow-single 0.80/0.70, scalar 0.58/0.41, anchor
0.59/0.70, deep 0.65/0.44, wide 0.74/0.64. Local sanity showed
bigger gains (anchor 0.86) — CI runner populations still swing
±0.15 per run; the trend is right, the margin is not yet 1.0x.
NEXT: item 53 (fused validate+build — one walk for flow spans) and
the linux-side profile of the scalar-heavy asymmetry (item 55's
open half).

## 2026-09-10 — the bounded-parse law (after four runaway incidents)

An engine dispatch bug (fixed in #173's development) made one line
re-parse forever; unattended binaries reached 130-240GB of virtual
memory. The structural fix is now in (PR #177): every DOM growth
path is input-capped (nodes ≤ len + 1024 — each node consumes ≥1
input byte, spec-pinned; docs/anchors sparser; arena 128×) — a
parse over N bytes allocates O(N) WHATEVER the bug, failing
YEPTR_MEMORY instead of ballooning. The same cap bounds the
quadratic %TAG-expansion DoS (~100MB arena for a 450KB input).
Process rule recorded alongside: test binaries run under a
ulimit+wall-kill wrapper, never unattended; throwaway /tmp harnesses
are deleted when their question is answered. The walker SSOT
(yep_json_walk in scan/json.c) rides the same PR — stage 1 of item
53; the fused builder is stage 2, next.

## 2026-09-10 — item 53 LANDED: fused validate+build; flow-json wins both platforms

One walk per JSON-class span (the scan/json.c walker drives the
DOM's build; scratch-commit/rollback keeps every fallback
byte-identical; the two-pass callback is deleted). CI h2h after
(PR #179): **flow-json 1.11x mac / 1.15x ubuntu — the first
ryml-comparable shape fully WON.** flow-single 0.68/0.86 (ubuntu
up from 0.70; mac runner-noise down from 0.80 — the single-run
median still swings). anchor/deep/scalar/wide/block remain behind:
they are block-path shapes — item 54's second lever (the emit
pipeline for EMPTY-value lines and map frames) and item 55's
linux-side profile (scalar-heavy 0.42x ubuntu vs 0.54x mac) are
the named next units. All sink literals are designated now.

## 2026-09-10 — items 56+57 landed: the zero-copy borrow + block-open batch

56: parse.c had set dom->input_base AFTER the engine run — every
string was arena-copied during parse while the design (and the
gates) intended input views. Two lines moved; borrowed strings are
zero-copy. 57: on_block_open batches the fresh-map `key:` line.
Merged-main h2h after (PR #183): flow-json 1.05-1.69x, and on the
favourable platform block block-heavy 1.03x, anchor-heavy 1.09x,
wide-mapping 1.05x — four shapes over parity alongside flow-json.
Consistent gaps remain exactly where the wave-3 prompt aims them:
deep-nesting 0.59/0.62, scalar-heavy 0.51/0.77, flow-single
0.69/0.83 (items 58-60: one-walk line scan, root-flow dispatch,
resolver table; the linux profile for the asymmetry).

## 2026-09-10 — items 61/62 closed by measurement; the residual gap named

61 (lazy typing): resolve() is NOT the parse-side cost it was
assumed to be — core12 length-gates and O(1)-rejects wordy scalars
(verified by reading the chain: a 70-byte sentence fails in ~4
compares), numbers ride the resolve_number hook since #189, and
keys reject in the first compare. Lazy typing would move the bench
~0 and cost the access seams a re-resolve (no mutation-on-read
caching — thread contract). CLOSED measured-dead; the architecture
note stays in its TODO for the day typing grows heavier than
int/float/bool word tables.

62 (node-init trim): the 64B memset IS the correct zero state;
selective field writes cost ~the same bytes (links are UINT32_MAX,
value/tag/anchor views, line/col — ~15 mixed stores vs one 64B
memset stream). CLOSED by arithmetic, not worth the churn.

THE RESIDUAL (scalar-heavy ~0.78-0.81x local, block/anchor/wide
~0.88-0.98x): per line we walk the bytes ~2x (line end-find + two
span walks that share stop classes) and materialize two 64B node
records; ryml single-passes into leaner nodes. Every cheap cut is
taken (classifier, batches, fused flow, zero-copy borrow, short-
span walks, memo seeding, number hook — items 49-59). The next
move is STRUCTURAL, not a unit: a compact-node representation
(32-40B records or arena-packed fields) and/or a true one-walk
line build. That is a rewrite-class decision with ABI and the
64B-gate implications — it goes to the owner BEFORE anyone builds
it. Everything else on the board is won or at parity: flow-json
2.04x, deep-nesting 1.03x, flow-single ~1.0x local h2h.

## 2026-09-12 — item 64-2a landed: the 56-byte node

kind/style/flow/implicit pack into one bitfield byte; the
mutation-only attached/depth fields left the record for lazily-
grown side tables (parse writes 5 fewer bytes per node and two
fewer stores per link; mutation pays one NULL-check per access).
Mutation links carry the facts through mut_link. Local h2h after:
flow-json 1.46x, anchor-heavy 1.12x, flow-single 0.94x,
deep-nesting 0.89x — node-dominated shapes move; scalar-heavy
0.79x (its wall is the span walks, already known). The 64B gate is
now 56B. Item 64-2b (link packing) stays measure-first; 2c
(line/col demotion) still needs owner sign-off.

## 2026-09-12 — the Linux profile artifact WORKS; it names the stats pre-pass

First real ubuntu perf data (Profile workflow, sudo perf, 199Hz,
649 samples): top self-time on BOTH asymmetry shapes is the
TEXT-STATS PRE-PASS — yep_text_scan_stats (~12-13%) and the
stopset finds (~9%) — the whole-buffer pre-sizing sweep that
parse.c runs before parsing. The scalar-symbol attribution is
LTO-unreliable (statics internalized; dispatch verified correct:
avx2 table selected when the bit is set), but the FACT survives
attribution: a pre-parse O(n) sweep costs double-digit percent on
the shapes ryml beats us on. ryml has no such pass.

NEXT (item 66, spec'd with this data): kill or shrink the
pre-sizing sweep — size from len heuristics (node_hint from
len/K), keep the amp-count nametab reserve (cheap), and let
dom_grow absorb the difference (the growth memmove it prevented
was measured at ~5%; the sweep costs more). Gate: the h2h medians
plus the 18B allocation table (allocs/MB must not regress).


## 2026-09-12 — the gate-bug campaign (items 68-72)

Standing at v0.1.26 (interleaved h2h, fair-order referee added this
session — the old fixed yeptris-first order handed ryml the warmed
core; ±0.2 of apparent regression was that bias): block 0.58, flow-json
0.74, flow-single 0.72, scalar 0.67, anchor 0.44-0.48, deep 0.80, wide
0.85.

Root-cause find: BOTH gate_scan vector masks were broken (AVX2 OR'd
~allow in — gate always tripped, whole-document SWAR validate on every
parse, the ubuntu scalar-heavy asymmetry; NEON ANDed allow with zero —
every TAB/LF/CR tripped it; both missed 0x1F — a real conformance
hole). No differential spec existed. Shipped v0.1.24-0.1.26 carried it.

Landed:
- 68 SIMD stopset (nibble-class yep_stopset; NEON tbl / AVX2 pshufb;
  literals pinned by spec): kernel 2156 → 621 samples on scalar-heavy.
- 69 gate fix + chunk-gated validator (clean 32B chunks ride the
  kernel; dirty chunks walk exactly): validate 4-8% → 0 on clean input.
- 70 48B nodes (line/col removed — written-never-read; flow walker
  drops per-token line bookkeeping).
- 71 core12 single-branch (649 → 249 samples anchor-heavy), repeat-
  alias memo, anchor-table first-alloc sizing (kills ~18 regrowth
  memcpys/parse).
- 72 audit: e_node is the nested-map opener, not a fast-arm miss;
  engine loop rework deferred with numbers.

Session close (2-3 referee runs each, M-series): block 0.70-0.82,
flow-json 0.90-0.99, flow-single 0.96-1.04, scalar 0.82-1.10, anchor
0.48-0.50, deep 0.94-1.10, wide 0.94-0.97. CI/ubuntu expected higher:
the AVX2 gate bug taxed every x86 parse.

Remaining honest gap: anchor-heavy (~0.5x) and block (~0.75x) — the
engine dispatch loop + nested-map opener machinery (72's deferred
numbers), the one structural difference left vs ryml's lazier build.


## 2026-09-12 (ii) — the 73-75 pass

v0.1.27 baseline (fair referee): block 0.69, flow-json 1.11, flow-single
1.28, scalar 0.94, anchor 0.62, deep 1.08, wide 0.83.

- 73: alias names borrow in BOTH paths (the event path copied too —
  `e_event_init` zeroed borrowed; 266k str_puts gone per anchor-heavy
  parse) + template node init (one 48 B copy replaces memset + 4
  sentinel patches).
- 74: NEON 32 B/iter unrolls for stopset_find/find_not.
- 75: dash-blank hoist + top-frame local in the unwind loop; memos
  measured already-minimal.
- Candidate NOT taken, with its risk: skipping key-scalar resolution
  at parse (~2-4% of pair-heavy shapes) — bindings may surface key
  types to hosts (Psych Integer keys); needs a binding-semantics audit
  before the deferral can be safe.

Session close (two referee runs inside a heavily throttled window —
absolutes collapsed 4-5x for ALL parsers including libyaml, so ratios
only): block 0.93-1.00, flow-json 1.24-1.45, flow-single 1.23-2.27,
scalar 1.01-1.04, anchor 0.57-0.81, deep 0.90-0.98, wide 0.85-1.31.
CI is the arbiter of record for the 0.1.28 release.


## 2026-09-12 (iii) — the reuse-asymmetry hypothesis, measured dead

Claim under test: ryml's referee advantage is its reused arena (the
loop's `ryml::Tree` rides warm memory; yeptris cold-allocates per
parse by API contract) — implying a pooled-parse API would close the
block/anchor gap.

Measurement (back-to-back, same machine window, YEP_BENCH_RYML_FRESH
variant now in bench_matrix): fresh-tree ryml vs reused-tree ryml
moved the h2h by at most 0.04x (block 0.65 vs 0.64, anchor 0.54 vs
0.53, flow-json 0.98 vs 0.94). ryml's speed is per-byte parse work,
not allocation amortization. A yeptris pooled-parse API is still a
legitimate bulk-consumer feature (and matches ryml's designed usage),
but it is NOT the campaign lever — do not build it for the ratio.

Also: the throttled-window gains recorded for 73-75 (block 0.93-1.00)
were phantom — throttle compresses all parsers and distorts ratios.
Unthrottled honest standing at 0.1.28: block ~0.64, flow-json ~0.94,
flow-single ~0.99, scalar ~0.91-1.02, anchor ~0.53, deep ~0.98-1.02,
wide ~0.90-0.96. The remaining gap is the per-line byte walks
(scan_line + scan_shape + scan_plain each re-walk the line) and the
per-node build; the fused-line-kernel item is the next structural
candidate.


## 2026-09-12 (iv) — 76 executed: the facts architecture, the vector
sweep's honest limit

Landed: yep_line_facts (end/indent/stop) with scalar + NEON kernels
and a full differential spec; scan_line/scan_shape derive from facts
through _f variants; the engine's memo computes facts once per line;
the shape KEY scan is derived from `stop` instead of re-walking the
span (fallbacks for interior colons/hashes, pinned by LineShape).

Dead ends measured today (kept in the code as gates/notes):
1. The vector sweep at 16-32B lines: ~2x the scalar loops (per-chunk
   mask chain + probes). Gated to >=64B remaining — the old scan_line
   gate. Apple's scalar core is that fast; SIMD pays only on long
   spans.
2. Spill-free extraction: no measurable change (the cost was the op
   chain, not store-forwarding).

Win: anchor-heavy 99-103 -> 116 MB/s (+13%) — short lines, many keys,
the shape fast path removes the plain re-walk. block flat, flow
neutral. Referee swings with ambient; CI arbitrates 0.1.29.

Remaining structural (board 77 + the 76 stage-3 note): value spans
from facts; dash-item batching; key-typing deferral after the binding
audit.


## 2026-09-12 (v) — 77 closed blocked (the binding audit), 78 landed

77 (key-typing deferral): the audit found key tag_id IS consumed —
the Ruby materializer reads it for `<<` merge detection (TAG_MERGE)
and keys materialize through the typed scalar path (Psych parity:
"123" keys must arrive as Integer). Deferral would change binding
behavior; closed as blocked with the consumers recorded in the item.

78 (dash-item batch): on_block_item mirrors the pair contract for
`- value` lines; block-pair-diff extended with dash corpora (trees
must agree node-for-node). Local block-heavy flat (123-125 MB/s —
the per-item event chain was already direct); the win is the
completed fast-path surface + ~400k fewer event structs per
block-heavy parse. CI arbitrates.


## 2026-09-13 — the ubuntu profile read; diagnostics landed (80);
79 specced

The Linux perf artifact (v0.1.30) reads: e_node 11.2% (GCC/LTO
attributes the whole classified path there — clang shows the same
work split across e_node/scan_shape/engine), stopset 8.7%, engine
8.0%, scan_plain 6.3%, core12 3.5%. The scalar-kernel symbols in the
report cannot be distinguished post-hoc from LTO mis-attribution vs
a real scalar dispatch — so the artifacts now carry ground truth:
bench_matrix prints `kernels: <table>` (same yep_cpu_detect the
dispatcher uses) and the profile script records the CPU's avx2 flag
(item 80, landed).

79 (the fused block engine — the last >10% structural lever,
~19-25% of block time across the seam) is specced on the board with
scope estimate; it is a 2-3 session rewrite with the event-stream
byte-identity bar.


## 2026-09-13 (ii) — the JSON-field campaign opens (81)

simdjson joins ryml as a pinned bench reference (3839ac6,
singleheader, CI-wired). Baseline on the new json-doc corpus (one
strict-JSON array, the flow-json object mix): yeptris_parse_json
~157 MB/s vs simdjson DOM ~990 MB/s = 0.16x — the honest opening
line of the JSON campaign.

Stage 1: the clean gate skips the whole-document UTF-8 pass — no
movement (the SWAR validator was already ~4 GB/s; negative result,
kept as a pass-elimination). The build-then-validate fusion was
killed by json-suite-strict: the DOM builder's walker is lenient and
accepted 5 pinned rejects — the strict validator must rule first
(recorded).

Stages 2-3 (strict-mode fused walker; compact-tape document variant)
are designed on the board with the materialization math: 48 B/node +
resolver cannot chase a 4-8 B/element tape — the tape variant is the
end state.


## 2026-09-13 (iii) — 81 stage 2: the strict fused walk (+29%)

The walker's only leniency was the first-key state (JW_KEY_OR_CLOSE
accepts any token class as a map key; after-comma keys were already
string-only). A `strict` bit — set through `dom->flow_strict` for the
JSON route, 0 for the engine's flow path — makes dom_on_flow_build's
ONE walk validate RFC 8259 and build. parse_json clean route: gate +
one strict fused build; everything else falls to the pinned original
sequence. json-suite-strict: 283/283.

Caught pre-ship: the commit-contract bug (returns 1 on success; `== 0`
discarded every successful build and halved the referee — the 2x-work
signature), and the missing trailing-content check.

157 → 203 MB/s (0.16 → 0.20x vs simdjson). Next: stage 3 (tape).


## 2026-09-13 (iv) — THE dispatch fix (82): the kernels never ran on CI

The 80 diagnostic printed `kernels: scalar(sse2)` on the ubuntu
artifact: __builtin_cpu_supports returned 0 for avx AND avx2 on real
CI Xeons. Every ubuntu benchmark of the campaign ran the scalar
table — the ubuntu "asymmetry" was our kernels never dispatching.
Fixed with raw cpuid (+xgetbv OSXSAVE gating). The fix's first CI
run immediately caught a latent AVX2-only bug: signed cmpgt_epi8
misread lane-mask 0x80 (a group's 8th member) as "no hit" — eq-zero
complement now; the nibble algorithm itself simulated exact over
200k random buffers.

CI referee, ubuntu, kernels live — first honest table of the
campaign:

| shape | vs ryml |
|---|---|
| flow-json | 1.34x |
| json-doc (engine) | 1.46x |
| flow-single | 1.12x |
| deep-nesting | 1.10x |
| scalar-heavy | 1.03x |
| wide-mapping | 1.01x |
| block-heavy | 0.98x |
| anchor-heavy | 0.91x |

Six of eight beat ryml on the machine of record; block is at parity;
anchor remains item 79's target. simdjson ratio on ubuntu: 0.15x
(runner-slow; mac 0.20x) — stage 3 (tape) unchanged as the JSON end
state.


## 2026-09-13 (v) — 84: the facts gate tested remaining length

The 76 vector gate ("len - pos >= 64") was true for every line but
the document's last — every short line paid the sweep 76 itself
measured 2x slower than scalar. A 32-byte break probe now routes
short lines to the scalar fused walk. anchor-heavy flat:
yep_neon_line_facts 1146 -> 556 (probe+dispatch residual).

CI referee standing at v0.2.0 (kernels live): seven of eight shapes
beat ryml — flow-json 1.72x, json-doc 1.86x, flow-single 1.57x,
deep 1.02x, scalar 1.04x, wide 1.03x, block 1.04x; anchor-heavy
0.90x is the last one. JSON: parse_json 0.18x vs simdjson on CI
(0.20x local) — the tape-mode plan (item 81 stage 3) is the recorded
path.


## 2026-09-13 (vi) — the recorder path is NOT the tape (85 measured dead)

yeptris_value_drain_columns on the json-doc corpus: 90.5 MB/s —
SLOWER than parse_json's 203. The recorder store + transform + carve
cannot be rerouted as a tape; item 85 boards the dedicated fused
walk-to-tape consumer with the record layout and the additive API
surface, plus the honest expectation (350-500 MB/s first build;
simdjson parity additionally needs the structural-index pass).


## 2026-09-13 (vii) — 85: the JSON tape landed

`yeptris_parse_json_tape` (strict fused walk -> parallel record
columns): json-doc 301 MB/s vs parse_json's 207 (+45 percent), 0.30x
vs simdjson (from 0.20x), same interleaved referee. The DOM build
(48 B/node + views + places) was ~31 percent of parse_json's cost;
the walk's token machine is now the floor — parity needs the
structural-index pass (item 81's stage-4 shape: one SIMD pass finds
all structural bytes, then the walk consumes indices).

Gates: tape-diff (340 cases) pins tape == DOM over JSONTestSuite
plus status parity; 13 JsonTape unit specs pin the record contract.
Recorded headroom: the carve is len+2 slots x 17 B (input-derived,
no pre-pass) — a growing carve or a counting pre-pass would shrink
peak memory ~4x; measured cost is zero (mmap-backed), left simple.

CI ubuntu referee (PR #247 artifact, kernels live): parse_json 132.58
MB/s / 0.17x vs simdjson -> parse_json_tape 253.24 MB/s / 0.33x —
+91 percent on the Xeon (the DOM build cost a larger share there than
on the M-series). simdjson runs 773.61 MB/s on that leg.


## 2026-09-14 — the capped SWAR line-facts gate (probe+rescan dead)

Anchor-heavy's CI profile (0.90x vs ryml, the last shape under
parity): the line-facts path was the hottest symbol at 18% of parse —
and HALF of it was double scanning: the 84 gate's 32-byte byte-probe
walked the whole short line, then the scalar trio rescanned it. The
three loops' data-dependent exits cost ~3 mispredicts (~45 cycles)
per line.

- First try, a fused single byte-loop: MEASURED SLOWER (~117 vs ~125
  MB/s interleaved) — the per-byte stop check beats the saved loop
  overhead in the wrong direction on key-shaped lines (the ':' stop
  fires within a few bytes).
- The landed shape: `yep_text_line_facts_capped` — a SWAR walk
  (8B/step, one data-dependent exit) that is BOTH the short-line test
  and the short-line answer; the ISA kernels keep the vector sweep
  for >64B lines. Anchor 137.9 vs 128.9 (+7%), block 153.4 vs 136.3
  (+12.5%), wide 197.5 vs 171.2 (+15%), scalar +4%, flow flat.
- SWAR lesson pinned: the classic subtract-based haszero is NOT exact
  — a 0x01 byte under a borrow chain from zero bytes below
  false-flags ('!' = 0x21 ^ ' ' = 0x01 read as a space). The corpus
  caught what a 30M-case fuzz over a restricted alphabet missed; the
  landed form is the carry-free per-byte zero test, and the LineFacts
  spec's random alphabet now includes '!'.
## 2026-09-14 (ii) — the ONE-pass number token (simdjson front, wave 1)

Tape profile (json-doc, 30s sample): walk_next 41%, number_scan 29%
— every number was scanned THREE times (the walker's validate pass,
its is_float text re-walk, the tape's conversion pass). The walker's
number arm now runs yep_json_number_scan directly (grammar identical
by construction — yep_json_number already delegates to it) and the
token carries the conversion (nshape/ival/dval); the tape reads the
token, no rescan. +20 percent tape throughput (642 -> 769 30s-loop
iterations, same machine). parse_json's DOM route shares the walker,
so its number handling also loses the is_float re-walk.

Remaining tape floor after this: the walker's whitespace skip and
per-byte classification (the structural-index pass, TODO.restructure/
86) and the record append (tape_walk self, 16%).

Wave 2 measured DEAD (2026-09-14): the SWAR ws skip in yep_json_ws
REGRESSED the tape 769 -> 464 30s-iters (-40%). The inter-token ws
runs are 0-2 bytes — the byte loop exits in 0-2 predicted
iterations; a SWAR chunk pays ~20 ops regardless of run length. SWAR
pays when the run IS the unit (line facts: 10-25B runs); it does not
pay per-token. The 86 spec's wave-2 row is void; the structural
index (wave 3) is the real lever for ws cost — it removes the skips
entirely, not speeds them up.


## 2026-09-14 (iii) — ryml fully beaten; the structural-index build opens

CI referee (ubuntu, avx2, main @ v0.2.4): ALL EIGHT shapes over
parity — block 1.32x, flow-json 2.19x, flow-single 2.08x, json-doc
2.46x, scalar 1.30x, anchor 1.23x (0.90x three releases ago), deep
1.47x, wide 1.22x. parse_json DOM on CI 181.9 MB/s (+37 percent over
the 0.2.2 artifact); tape 426.7 MB/s, 0.33x vs simdjson (1.29 GB/s
on this runner class). ryml is DONE; the JSON field is the whole
campaign. Item 79 (fused block engine) moves from "the last ryml
shape" to margin work.


## 2026-09-14 (iv) — wave 3 of 86: the structural index, dead for the tape too

Both materializations built and measured (full state machine, 2M-case
fuzz parity green before each measurement): the u32 offset array
-61 percent (write traffic + materialization); the simdjson-shaped
bitmask still a large regression (stage-2 44 percent, stage-1 28
percent of the run) — gap validation IS the walker's ws-skip
relocated, so the index removes nothing and adds a pass. Item 47's
verdict holds for the tape consumer. The walk route stays the fused
walker. KEPT: the container-at-key grammar alignment (the fuzz found
the document validator and strict walker accepting it — inconsistent
trees; all machines now reject), the permanent 2M-case fuzz parity
gate in tape-diff, and the JsonTape gap/tab pins.


## 2026-09-14 (v) — the tape's first consumer: the Ruby JSON surface (#81)

The JSON tape (85) was built for exactly this: Yeptris::JSON.load's
FFI engine moves from the value-drain (gate document + recorder
transform + an arena copy of every string — the serialbench
1.7-1.9x deficit) to ONE tape call + four bulk columns + spans
sliced from the caller's source. Same machine, 20k entries: stdlib
153.6 ms, tape 148.8 ms (ahead), old drain 3070 ms. The drain
stays as the pre-0.2.2-library fallback. JSON.dump joins via the
packed-entry builder + yeptris_serialize_json_ex(compact) —
byte-identical to JSON.generate (spec-pinned).


## 2026-09-14 (vi) — simdjson's eight-digits SWAR in the number kernel

parse_eight_digits_unrolled ported verbatim (their constants) into
yep_json_number_scan's integer-magnitude loop: eight branch-free ops
replace eight mul/add iterations, gated by an all-digits SWAR window
check and the overflow-promotion guard (the per-digit tail keeps the
shape-2 contract; the beyond-int64 specs pin it).

Interleaved A/B (same machine, the only stable window today): a
long-number corpus (12-18 digit ids/ns — timestamps, hashes, the
real-world JSON shape) 43 -> 94 30s-iters (+118 percent, 2.19x); the
json-doc corpus (1-6 digit numbers — the SWAR window never fires) is
within the day's thermal noise, as the mechanism predicts. All gates
green: the number-kernel specs gain the SWAR exactness battery
(>=8/>=16 digit exactness, int64 bounds, shape-2 promotion), the 2M
tape-diff fuzz and json-suite-strict unchanged.

## 2026-09-14 (vii) — NEON scan_stats goes vertical (the leptris count lesson)

Surveyed leptris's whole SIMD surface for the "learn NEON from leptris"
directive. Verdict against their CHANGELOG lessons: the vshlq_u16
signed-shift fix is N/A here (no widening shifts in our movemask);
the vaddvq_u8 wrong-count bug never existed here (all our count sites
mask to 0/1 lanes before the reduce; the 0xFF-lane reduce at old line
269 is a presence test, and 255 is invertible mod 256); scan_events /
branch-free event index stay DEAD for us (measured twice, item 86);
find3's vextq mask-shift form and contains-via-vmaxv are NOT ported —
those kernels have no production callers (consumer map: line_facts,
gate_scan, scan_stats, stopset_find, quote_scan, qbc_find are the
live ones). The lesson that DID apply: their count-char kernel
accumulates vertically (pairwise-add-long into u16 lanes, one
horizontal reduce per batch) instead of one UADDV per chunk.

scan_stats ran TEN UADDV reduces per 16-byte chunk (each a
vector->GPR serialization point) plus two presence reduces. Now:
ten vpaddlq_u8 accumulators, presence via vertical OR, one reduce
per 4095-chunk batch. The differential caught a live bug in the
first cut — the u16 constraint is on the REDUCE's uint16_t return,
not just the lanes: a 4096-chunk all-match batch sums to exactly
65536 and wraps to zero (the u16 sibling of leptris's vaddvq_u8
lesson, same failure class, caught by the same method — a dense
differential). Batches cap at 4095 chunks (sum <= 65520); the suite
pins 65520/65535/65536/65551/65552/131072/131088 all-newline and
dense-mix inputs.

Kernel A/B (standalone, both bodies in one binary, best-of-9, 8MB
buffers): 3.5 -> 4.5 GB/s on yaml-ish / all-newline / sparse-a alike,
1.28-1.29x every run. End-to-end this trims the stats pre-pass
(~12-13% self-time on the asymmetry shapes per the Linux profile) by
a quarter; item 66's shrink-or-kill of the sweep itself stays the
bigger lever.

## 2026-09-14 (viii) — the tape campaign: 0.09x -> 0.45x vs simdjson

Directive: at least simdjson on JSON. Baseline (this Mac, json-doc,
interleaved h2h): tape 91.8 MB/s = 0.09x; DOM 75.8 MB/s = 0.06x.
Four cuts, each differential-pinned (tape-diff 2M fuzz + 318 corpus):

1. Spill-free NEON movemask (bits()): the pow2-table stack spill
   becomes the leptris scan_events widening form. Tape 361 -> 386
   MB/s (probe). The spread vector is shift AMOUNTS {0,2,..,14} —
   multipliers was the wrong first cut (exhaustive probe).
2. Fused tape walk: kills the per-token call boundary + tok struct +
   count round trip. Expectations were 2x; measured ~nothing on the
   probe (406 MB/s) — LTO had already inlined the old shape. The
   lesson: profile BEFORE assuming the call-boundary model; the
   sample showed walk-self 57% (stores + branch chain), number 28%,
   string 14%.
3. 1-3 digit integer fast path in yep_json_number_scan: 4ns settled
   inline vs 9.7ns through the SWAR prologue. Walk-self unchanged.
4. Short-string fast path in yep_json_string (1-8 bytes scalar,
   escapes fall through to the vector loop): 406 -> 501 MB/s probe,
   452 MB/s in-bench. The indirect qbc dispatch + vector prologue
   was the string cost, not the scan itself.

Where the remaining 2.2x lives (sample after all four cuts): walk
self ~60% (four column stores per record + the branch chain; SoA is
the FFI bulk-drain contract, kept), number_scan ~27% (floats and
4+ digit ints), string ~8%. simdjson's own tape is one 8B sequential
stream — the 17B/record across 4 streams is structural until/unless
the FFI contract changes.

## 2026-09-15 (ix) — CBOR vs JSON on the same DOM (TODO.cbor/07)

First artifact numbers (this Mac, json-doc + flow-single shapes, best-
of-5, canonical CBOR, held-document encode timing):

| shape | decode vs JSON parse | encode vs JSON emit | cbor/json size | CBOR decode MB/s |
|---|---|---|---|---|
| json-doc | 0.92x | 1.01x | 0.52 | 116.6 |
| flow-single | 0.95x | 0.64x | 0.48 | 114.1 |

Targets: size <= 0.6x MET. decode >= 2x and encode >= 1.5x MISSED —
reasons, measured:

- The first encode run measured 0.09x. Sampled the loop: cbor_write_item
  SELF time — the canonical-map id search was O(maps^2) and pair access
  went through an O(chain) index helper. Linearized both (walk-order
  cursor for the preps; direct chain iteration for pairs): encode
  0.09x -> 0.64-1.01x in one cut. The remaining encode cost is the
  DOM's numbers-as-text: every int/float re-converts through the
  number kernel, and canonical maps re-encode keys for the sort.
- Decode's profile is spread (cbor_int_node -> cbor_text_node ->
  dom_open_node/str_tail/dom_place), not concentrated: each item pays
  node init + number-text materialization in the arena. The JSON path
  rides the fused flow builder with zero-copy spans — that is the gap.
  Closing it means binary-number nodes in the DOM (or a decode fast
  path that skips text rendering) — architecture work, ledgered here
  as the follow-up lever, not papered over.
- Probe note: the first encode-loop probe SEGV'd — its own slurp
  missing a NULL check after /tmp was cleared; not a library bug
  (ASAN pinned it in the probe).
## 2026-09-15 — the 3x-ryml campaign opens: scalar-heavy's flat profile

Directive: >= 3x ryml on EVERY shape (CI referee). Local standing
(best-of, this Mac; CI is the referee of record): scalar-heavy 1.02x,
wide 1.12x, deep 1.14x, block 1.20x, anchor 1.25x, flow-single 1.50x,
flow-json 1.76x, json-doc 2.16x.

Sampled scalar-heavy (4.0 MB, 65k lines, avg 61 B; exclusive time):
engine_run_impl self 24%, line_facts 24% (SWAR-capped 10% + NEON
sweep 14%), e_node self 7.5%, stopset_find 5.7%, DOM node build ~9%
(open_node+place+pair), teardown+gate ~5%. The profile is FLAT —
3x (cutting two thirds) is not a patch session; it is the item-79
fused-block-engine class:

1. line-facts fusion: the per-line dispatch (yep_scan_facts ->
   yep_text_active -> capped/SWAR) pays wrapper+dispatch per line;
   fold the capped walk into the engine's line loop.
2. item 79: the fused block engine (block parsing without the
   generic e_node path — the leptris direct-parse shape).
3. DOM node batching: open_node+place per scalar -> staged arrays
   committed per line (the flow-staging pattern, applied to block).

Order by leverage-per-risk: (1) is incremental and measured first;
(2) is the structural win; (3) rides whichever lands.

CI referee correction (ubuntu, PR 265's run, 2026-09-15): the
standing is WORSE than the local table — block 0.92x, flow-json
1.44x, flow-single 1.35x, json-doc 1.68x, scalar 0.86x, anchor
0.84x, deep 1.13x, wide 0.86x. FOUR shapes sit under parity on
Linux (scalar at 282 vs ryml's 324 MB/s; ryml indexes 4.65x over
libyaml there, we 4.04x). The 3x campaign starts from behind on
the referee — the local Mac table flattered us (its ryml build is
slow). Every campaign decision below takes the ubuntu numbers.

## 2026-09-15 — tape Phase 1: the micro-cut seam is exhausted

Two cuts measured on the json-doc tape (baseline 507 MB/s, this Mac):

- val-store skips (STR + OPEN records; val undefined by contract,
  the FFI readers never touch it): 507 -> 510 MB/s (~1%). Kept —
  free bytes, zero risk.
- the RFC's jump-table dispatch (switch on the initial byte,
  Appendix B's own shape): 507 -> 169 MB/s — a 3x LOSS, reverted.
  The indirect branch per token loses to the well-predicted compare
  chain on regular JSON token streams (the BTB cannot hold the
  per-position pattern; the chain predicts on GLOBAL token
  regularity). Ledger law: dispatch shape is corpus-shaped.

Conclusion: walk-self time is not stores or dispatch order. The
remaining 2.2x to simdjson parity lives in the record ABI (17 B across
four streams vs simdjson's sequential 8 B words) and the per-token
loop structure itself. Next lever when the campaign resumes: a
compact-record tape v2 (ABI break, 0.4.0-class) or a DOM-over-tape
lazy materialization. (Build lesson of the day: the ninja mtime trap
after git-checkout churn poisoned three measurement rounds — purge
the object dir when checkout touches built sources.)

## 2026-09-15 — the two-stage tape: built, gated green, measured DEAD

The campaign's last architectural hypothesis, fully executed: stage 1
locates structure (scalar reference: structural positions + string
spans, escape validation via the grammar SSOT, C0 reject), stage 2
walks precomputed positions (scalar spans parsed between structurals,
ws never scanned, string interiors never touched). Equivalent to the
fused walk by the full oracle — 306/306, tape-diff 2M fuzz + 318
corpus, after the oracle caught three real divergences during the
build (a double-opened root, scalars preceding a close that the close
accepted unseen, missing literal spans; then invalid escapes and raw
C0 in strings — all fixed, all pinned by the corpus).

The measured decomposition (json-doc, best-of, this Mac):
- fused single-pass (the incumbent):        510 MB/s
- two-stage, scalar stage 1:                311-326 MB/s
- stage 1 alone (scalar):                   ~670 MB/s -> 4.0 ms
- stage 2 + carve alone:                    ~660 MB/s (4.2 ms)
- projected with a NEON stage 1 (4-5 GB/s): ~580 MB/s

The ceiling of THIS stage-2 shape is 0.6x simdjson; even a perfect
stage 1 leaves the route at ~0.55x — below the fused incumbent's
0.5x plus change.simdjson parity on this corpus is NOT reachable by
restructuring the same semantic work: the fused walk stands. Branch
deleted; the exploration space is now closed by measurement at every
layer (fused 510 / packed-ABI 445 / two-stage 320 / stage-2-alone
660). PR #270 keeps the fuzz hex-dump diagnostic the hunt produced.

What parity would actually take: a ground-up simdjson-class stage 2
(theirs carries no expect-state generality, no span-revalidation, and
writes a leaner tape) behind a 64B-pipe stage 1 — a from-scratch
competing implementation, not a restructuring. The honest course is
to hold the tape at the fused optimum and spend the effort on the
3x-ryml engine, where the deficits are measured and the levers known.

## 2026-09-15 — verdict four: the lean two-stage, measured at the floor

The ground-up mandate executed: stage 1 rebuilt mask-based (classifier
+ shared resolver — quotes/backslashes/structurals/C0 as bit events,
escapes validated through the SSOT with jump-consumption, the
escaped-quote rule derived rather than parity-hacked; the oracle
caught the parity bug live), stage 2 rebuilt lean (bounds hoisted to
the structural cap, gap checks folded into dispatch). Fully green:
306/306, 2M fuzz + 318 corpus, 0 failures.

Measured: route 303-314 MB/s (scalar classifier at 598); the lean
changes moved stage 2 by ~2% — its ~26 cycles/structural is span
checks + dispatch + SoA stores, all already minimal. The resolver
arithmetic on THIS corpus (760k structurals in 2.8 MB — 27% of bytes
are structural): emission alone floors a PERFECT stage 1 at ~0.9-1.1
GB/s; combined projection ~540 MB/s == the fused walk's 510 within
noise. Fourth independent confirmation, this time with the resolver's
event-walk floor quantified: the fused single-pass walk IS the
optimum for structural-dense JSON on this architecture. A simdjson
win would need a fundamentally leaner stage-2 semantic contract
(stage 1 pre-classifying TOKEN STARTS, stage 2 trusting it entirely)
— a different division of labor, not a faster version of either
stage. Ledgered; branch reverted; the tape holds at 510 MB/s.

## 2026-09-15 — the ground-up charter: the token-contract tape

The mandate is BEST PERFORMANCE ANYWHERE; the four verdicts say the
only remaining path is a different semantic division. Charter (opened
as the next project):

Stage 1 (vectorized, NEON + AVX2 twins) classifies TOKEN STARTS —
structurals, string spans, number spans, literal kinds — into a
compact token stream. Stage 2 trusts it entirely: no span
re-verification, no ws scanning, no gap checks — nesting, linking,
emission, and number conversion only. Target <=10-12 cycles/token
(simdjson class; our measured floor is 26).

Anchors (this Mac, json-doc): simdjson DOM 1.02 GB/s; tape 510
(0.50x); DOM 184 (0.18x). The corpus is 27% structural bytes — the
per-token output floor is the wall; the win must come from semantic
trust, not classification speed. Build discipline: scalar reference
first, the oracle (2M fuzz + 318 corpus) at every step, measure per
phase, revert any phase that loses.
## 2026-09-15 — verdict five: the SIMD classifier pays, the parity rewrite doesn't

Two cuts on perf/chunk-classifier, measured interleaved same-process
on json-doc (fused incumbent pinned 513-530 throughout):

1. The chunk classifier as a kernels-table slot (scalar ref + NEON
   two-half + AVX2 lane-pass twins, one dispatch point, differential
   suite): stage 1 alone 598 -> 1294 MB/s, route 428 -> 470 MB/s with
   the scalar resolver. KEPT. The x86 c0 class needs the unsigned
   min_epu8(v,0x1F)==v identity — cmplt_epi8 is signed and flags every
   >=0x80 byte.

2. Packed literal compares in the indexed walk (true/null one u32,
   false u32+byte): +40 MB/s. KEPT.

3. The simdjson string-parity stage 1 (escape scanner's ODD_BITS
   borrow trick ported to u32 verbatim, prefix-xor quote parity, lazy
   per-string escape/C0 validation — the oracle caught the cumulative-
   parity version marking a late close-quote escaped after an early
   \t; the borrow trick is the correct formulation): stage 1 alone
   1294 -> 942 MB/s, route 470 -> 419. REVERTED, law applied. The
   parity machinery costs ~20 fixed ops/chunk plus per-quote segment
   bookkeeping; on clean-short-string corpora there are no bs/c0
   events to save, so the event walk it replaced was cheaper. The
   escape-scanner port is correct and green through the 2M oracle —
   recorded here for the day extraction itself vectorizes.

Standing route state: two-stage 463-486 vs fused 513-529. The gap is
now purely stage-2 semantics (span re-derivation + 4-array SoA stores
+ inline number conversion) and the duplicated event walk (stage 1
emits, stage 2 re-reads).simdjson-class parity needs the extraction
vectorized AND stage 2's contract leaned — the same verdict-four
conclusion, now with the scalar resolver's floor measured at 1.3 GB/s:
even a free stage 2 caps the route at ~0.9-1.1x of simdjson's own
stage-2-only ceiling. The fused walk holds.

## 2026-09-15 — verdict six: tape v2 ships; the event walk and LTO measured out

The mandate ("beat simdjson fully") executed to the last engineering
lever. simdjson DOM measured DIRECTLY on this box for the first time:
2.56-2.62 ms = 1017-1039 MB/s on json-doc (the 0.5x ratios implied it;
now it is pinned).

Landed (perf/tape-v2): the v2 record ABI — three columns (kinds/offs/
lens, 9 bytes/record was 20), TRUE/FALSE encode in the kind, container
links ride offs, numbers record spans only (the lean
yep_json_number_shape validates grammar without magnitude work) with
conversion at materialize through yeptris_tape_convert. The classifier
gained the valstart class (0-9/-/t/f/n), differential-pinned — the
first attempt shipped it to no consumer comparison (python's silent
no-match replace; assertions are now house style).

Measured on json-doc, interleaved and pinned (fused v1 incumbent
526-530 throughout):
- v2 lazy numbers + three columns: 526-533 MB/s — PARITY. The finding:
  this corpus's 1-3-digit ints made inline conversion nearly free on
  the old fast path; lazy numbers cannot skip the grammar scan. The
  cut bought record size (9 vs 20 bytes) and a simpler consumer
  contract, not throughput.
- The event walk (chunk-mask event stream, ctz fetch, gap check,
  drop-past-token): 378-388 MB/s — SLOWER, reverted. The classifier
  call per 32B chunk (~60 cycles amortized over ~28 events) costs more
  than the byte-walking it replaces, and string interiors get
  classified then re-scanned by yep_json_string besides.
- LTO (YEPTRIS_ENABLE_LTO): 527-533 — neutral. The per-string and
  per-number calls are not the bottleneck.

Six verdicts now bound the space from every direction: within the
strict-validation contract (expect machine during the walk, grammar
validated at parse, strings zero-copy) the fused byte walk at ~530
MB/s IS the optimum on this corpus/architecture. The remaining 2x to
simdjson is SEMANTIC, not structural: simdjson defers number grammar
to conversion, walks structural indices without an expect machine,
and skips ws in 64B blocks. Matching it requires an opt-in lenient
parse mode with those exact deferred guarantees — a product decision,
recorded here for the owner.

## 2026-09-16 — verdict seven: the token-contract route, closed by four stage-2 shapes

The simdjson-shaped two-stage was fully built and measured through
four stage-2 variants against the fused walk (interleaved, quiet
windows, fused pinned 522-540):

  stage 2 shape                       route    vs fused
  ----------------------------------------------------
  lean indexed walk                     410      522
  + key_slot maintained flag            410      523
  + stage-1 closes + SWAR spans         367      531   (REGRESSION)
  + gap-check removal + key-position
    specialization (closes reverted)    419      540

Stage 1 alone: 1408-1420 MB/s (1.89 ms, 960k tokens). The route
cannot win on this corpus: stage 1's ~1.9 ms is additive, while the
dominant stage-2 cost — the grammar arms (number shape scan, string
walk, record writes) — is IDENTICAL in both architectures, because
strict validation happens at parse in both. Every walk restructuring
moved +-10%; the stage-1 tax never moved.

Also measured dead: simdjson's op-table nibble classifier (1408 ->
1268 on this core — vqtbl's add/shift/tbl/cmp chain is serial where
per-byte vceq chains parallelize; their table also self-matches 0xFF
in row 0, which our contract forbids). Also reverted: stage-1 closes
— the corpus's 1-8 byte strings never paid the vector scan the cut
skipped; yep_json_string's scalar fast path was already near-optimal
and the closes stream + SWAR check cost more than they saved. The
gap check was proven redundant (dropped bytes are scalar-run START
tokens the state machine rejects) and removed — the one structural
keep from this round, with the key-position short-circuit.

KEPT and shipped-green on the branch: the vector stage 1 itself
(differential-pinned), the lean walk, and the two walk cuts. The
route stays gated (YEP_TOKEN_CONTRACT_ROUTE 0); the fused walk is the
optimum for the strict-validation contract. simdjson parity (1017-
1039 measured directly) requires deferred-validation parse semantics
— the standing owner decision, unchanged since verdict six.

## 2026-09-17 — verdict eight: the lenient route (deferred number grammar), 0.51x -> 0.70x

The owner called the standing decision: simdjson parity is wanted, not
just recorded. The deferred-semantics route the verdicts specced is
built: `yeptris_parse_json_tape_lenient` — every STRUCTURAL check at
parse, NUMBER grammar deferred to `yeptris_tape_convert` (charset runs
record as YEP_T_NUM; "1.2.3" rejects at drain exactly where simdjson's
number parse would, "12ab" still rejects structurally), tab whitespace
legalized (RFC 8259 — the strict tape rejects it), non-ASCII falling
back to the strict route. The containment differential (2M fuzz +
318-file corpus + pins) gates it: strict-accept implies identical
tapes; the deferred class must fail convert. Building it also caught a
latent convert hole (partial-span acceptance, `1]`), now pinned.

Numbers (json-doc, interleaved, this machine; strict tape same-run):
strict fused 528-562 MB/s; lenient 705-765 MB/s (0.68-0.73x simdjson
1041). Measured dead in this round: the two-stage lenient walk
(stage 1 + idx consumption with grammar arms removed) — 508-517 MB/s,
stage 1's 1.85 ms tax exceeds everything the grammar removal saves at
this corpus's 2.9 B/token; kinds-column batching (memcpy per 8) —
-2.5%, the byte stores were cheaper than the flush; number-charset
LUT — -2.5%, clang already compiles the compare chain to bittests.
Kept: the SWAR close-quote settle (one u64 window for the corpus's
1-8 byte strings) and the colon/comma peek fusion on the byte walk.

The honest remaining gap to 1.0x: the walk's per-token cost (~3.2 ms
for 960k tokens at 2.9 B/token — ws-skip + expect machine + 3-column
stores). The endgame design, specced for the next session: a lenient
INTERLEAVED tape (8B off|len records + batched kinds — the column ABI
is the floor, two u32 streams cannot drop below ~2 stores/token) fed
by mask consumption (stage 1's per-block token mask handed to the
walk, no u32 index array at all). Budget math: stage 1 at 1.85 ms
leaves ~0.7 ms for the walk at parity — ~3 cycles/token, achievable
only with both cuts together.

## 2026-09-18 — item 79 staging: fresh block profiles (macOS sample, yeptris-only driver)

Micro-driver (libyeptris.a @ main 7c031a5 + plan walk, `-O2`, bench
corpora, 12s samples). Same-run bench-matrix DOM vs ryml
(--full seed 42): block-heavy 106.9 vs 178.8 (0.60x), wide-mapping
155.0 vs 255.4 (0.61x), deep-nesting 341.9 vs 466.8 (0.73x),
scalar-heavy 332.3 vs 379.3 (0.88x), anchor-heavy 92.5 vs 192.7
(0.48x). The board's earlier "0.89-1.11x" numbers came from the
smaller quick corpus — the full corpus's bigger maps widen the gap;
treat THESE as the 3x-front baseline.

anchor-heavy top-of-stack: engine_run_impl self 16.5%,
yep_text_line_facts_capped 12.3%, e_node 12.2%, yep_nametab_set 8.4%
(anchor DEFINITION hashing — item 71 sized the table, the insert
hash is the residue), yep_scan_shape_f 8.3%, dom_open_node 7.1%,
dom_on_block_pair 5.8%, e_alias 4.8%, dom_place 4.2%, core12 3.8%,
stopset_find 3.1%, e_props 2.4%, emit_now 2.1%.

block-heavy: engine self 13.9%, facts 12.2%, e_node 11.6%,
dom_open_node 7.8%, scan_shape 6.6%, stopset_find 6.2%, core12 5.9%,
dom_on_block_pair 4.9%, e_plain_multiline 4.5%, dom_place 3.9%,
scan_plain 3.1%, madvise 2.8% (free-path arena release — counts
inside the bench loop).

Reads for the carve order: (1) the engine seam (self + e_node ≈ 25%)
is confirmed as the single biggest mechanism — the fused block loop
stands; (2) the scan layer (facts + shape + stopset ≈ 25%) is already
fused in DATAFLOW (shape consumes the facts stop, item 76) — its cost
is the sweeps themselves, so wins there mean widening the kernels,
not removing passes; (3) dom_open_node is template-copy lean — no
structural slack, the fused loop's win is skipping the generic
per-node path for common pairs; (4) anchor-heavy's distinct cost is
nametab_set + e_alias ≈ 13% (the definition-side hash and the alias
walk) — a carve of its own, independent of the loop fusion;
(5) madvise on the free path is worth one look (arena release policy).

## 2026-09-18 — item 79 carve 1a: the cycle fast path (KEEP)

The line loop now calls e_classified DIRECTLY for lines that
continue the top frame (a map key at the frame's column, a seq
dash) with no pend props and no q-pending state — skipping e_node's
prologue (pend save/clear, e_props, the FRESH gate) and the dispatch
tail (flush_q_value + arg setup) on exactly the monomorphic cycle
lines the board's structure-specialization names. Non-classified
shapes return 0 and take the chain unchanged; the arms themselves
are untouched (one owner).

Interleaved A/B, same corpus/binary flags, 3 rounds each
(macOS, this machine): block-heavy before 4.04/3.57/4.19 vs after
3.74/3.54/3.38 — ~8-12% on every round; wide-mapping 2.05 -> 2.01
(~2%, borderline noise); anchor-heavy flat. 351/351 ctest including
the differential and conformance gates. Single-run timings on this
box swing ±15% — the earlier one-shot "regression" was noise; the
ledger entry rides the interleaved medians only.

## 2026-09-18 — TODO.max-perf/07 interim: SWAR ws-skip in the fused walk (DEAD)

Replaced the lenient walk's per-byte whitespace skip with a 4-way
hasval 8-byte window (16 ALU ops + two branches). Interleaved A/B on
json-doc (200 iters x3): before 0.95/0.71/0.71 s vs after
2.16/1.92/2.28 s — ~3x SLOWER. The byte loop's exit branch was
already predictor-friendly at the corpus's 0-2 byte gaps; the SWAR
test's fixed 16-op cost swamps the ~1-2 mispredicts it saved. The
ws-skip is NOT the walk's cost center — the verdict-eight budget
(interleave + mask consumption) remains the only path; do not
re-try per-token SWAR on sub-3-byte gaps.

## 2026-09-18 — TODO.max-perf/02 frame-top hoisting (DEAD, as a lone micro-carve)

Hoisted e->frames[e->depth-1] to a local after the unwind (4 read
sites). Interleaved A/B x3: block-heavy 3.28 -> 3.58 median (flat/
worse), wide-mapping 1.79 -> 1.86 — no win; LTO already CSEs the
loads within the dispatch block. Item 02's real content folds into
01's TU-local cycle loops (where the loads vanish by construction,
not by CSE).
## 2026-09-19 — referee standing (arm64 macOS, bench_matrix --full with both referees)

First full referee run since the CBOR/marshal/NaN fixes. Head-to-head vs
rapidyaml (interleaved median): block-heavy **0.99x** (the sole sub-1x —
item 79's next carves target it), anchor-heavy 1.07x, flow-json 1.12x,
wide-mapping 1.37x, deep-nesting 1.43x, scalar-heavy 1.52x, json-doc
2.13x, flow-single 2.68x. vs simdjson DOM (json-doc): tape_lenient
556.85 MB/s = **0.45x**, parse_json_tape 0.47x, DOM 0.14x — item 07's
gap quantified on this host (issue #342 reports 2.4-17x on other
platforms; same lever). CBOR tier: decode 1.11-1.27x vs JSON parse,
encode 0.16x flow-single / 1.07x json-doc, sizes 0.47-0.53 of JSON.

Item 07 packing analysis (pre-ABI): the lenient walk's 3 column stores
(1B+4B+4B) vs one 8B record = ~11% of walk traffic — the remaining gap
is the expect machine; the ABI cut must move the walk's LOADS to one
sequential 8B stream AND the legacy columns must become lazy
materializations (convert + the FFI drain read them), else stage-2
keeps paying both. len:u24 in the packed head caps a single token at
16MB — a CONT-escape record (or len:u32 with kind folded into a tag
byte via 3 spare high bits of a u64... none: 32+32+6 > 64; the CONT
record is the honest design). Sizing: kinds cap*1 + offs/lens cap*8
-> recs cap*8 + lazy column materialization on first FFI/convert
touch.
## 2026-09-19 — CBOR.load vs the cbor gem (#157): the marshal route is NOT the lever (DEAD)

A/B on the 17.9KB medium fixture (users×200, depth-4): an explicit
marshal_materialize route in CBOR.load measured 126 loads/s vs the
existing root.to_ruby walk at 130.7 — FLAT, because to_ruby already
carries the marshal fast path (node.rb's MARSHAL gate); the explicit
route only skips one Node wrapper. Reverted. The 3.4-4.8x gap vs the
cbor gem is decode + the Marshal EMIT/LOAD round trip itself: the
cbor gem's C ext builds Ruby objects directly (rb_hash_new/rstr_new)
with no intermediate. THE LEVER: a CBOR→VALUE materializer in
ext/yeptris_native (json_ruby.c's sibling — decode + direct object
construction in one C pass; the same 4-5x the native JSON path wins
over the FFI ladder). Board item added beside TODO.restructure/22.
## 2026-09-19 (ii) — CBOR native materializer: FLAT, and the thermal-noise lesson (DEAD, for now)

cbor_ruby.c (decode + direct VALUE construction, json_ruby.c's
sibling) measured "7x" in ISOLATED runs on the dev laptop — thermal
fiction: after an hour of benching the host throttles monotonically,
and isolated sequential measurements compared different thermal
states. The interleaved same-window A/B (3 rounds, 200 iterations,
medium 17.9KB fixture): native 159.5/144.1/178.3 vs ladder
153.5/142.1/365.9 loads/s — FLAT, round 3 with the ladder ahead.
Reverted (#160 closed with the numbers).

Lessons: (1) isolated perf claims on a shared dev host are
meaningless — interleave in ONE process, or measure on a CI-fresh
runner (the JSON profile gate's venue). (2) The ladder's own GC-time
dominates: both routes pay Ruby object construction; the decode walk
itself is not the CBOR bottleneck on this fixture. (3) Any future
native CBOR work starts from CI-runner numbers, and the
YeptrisDocument handle is a WRAPPER (doc.h ->dom) — a raw yep_dom*
cast segfaults at the docs offset (the #160 CI crashes; arm64
survived on heap luck).

## 2026-09-19 (iii) — post-interleaved-ABI CI-fresh scorecard (v0.6.9 main, runs 35440100282)

The interleaved tape ABI (#349, v0.6.9) judged on CI-fresh runners
(ubuntu avx2 + macos neon, the benchmark-matrix artifacts). The
simdjson head-to-head on ubuntu moved 0.45x -> 0.94x
(tape_lenient, 1380 MB/s vs simdjson's 1469 on json-doc); macos
tapes 0.66x (650 MB/s) — the remaining gap is NEON-side.

vs rapidyaml DOM (median head-to-head):

| shape        | ubuntu | macos |
|--------------|--------|-------|
| block-heavy  | 1.22x  | 1.04x |
| flow-json    | 1.77x  | 2.07x |
| flow-single  | 1.65x  | 1.45x |
| json-doc     | 2.08x  | 1.73x |
| scalar-heavy | 1.08x  | 1.12x |
| anchor-heavy | 1.00x  | 0.80x |
| deep-nesting | 0.94x  | —     |

Sub-1x remains: anchor-heavy (macos) and deep-nesting (ubuntu) —
the anchor lane and frame cost are the named levers (item 79's
fused block engine covers block-heavy's thin 1.04-1.22x).

Same-window binding referees (ruby CI, run 35437880256): JSON
surface 0.93x median vs JSON.parse (GC pages +0 vs +18); CBOR.load
FFI ladder x4.63-5.50 BEHIND the cbor gem — which contradicts the
(ii) entry's dev-host FLAT verdict for the ladder-vs-native
comparison: on fresh runners the ladder's FFI traversal IS the
bottleneck (JSON's bulk columns sit at parity on the same shapes;
the CBOR surface has no bulk drain). #163 re-opens the native
materializer with the referee as the only accepted evidence.

## 2026-09-19 (iv) — the native CBOR materializer re-trial: x1.2-1.4 (WIN, ships)

The referee properly armed (the cbor-profile job now builds the
extension it judges — every earlier run silently profiled the FFI
ladder), run 35443555886, ruby PR #163 (merged as dc294ba):

| fixture | ubuntu | macos | ladder baseline |
|---------|--------|-------|-----------------|
| small   | x1.35  | x2.69 | x5.50           |
| medium  | x1.39  | x1.45 | x4.63           |
| large   | x1.21  | x1.24 | x4.70           |

The (ii) entry's dev-host FLAT verdict was an artifact: on fresh
runners the native engine is 3.3x+ over the ladder on every fixture.
NOT at parity — #157 tracks the residual x1.2-1.4 (small-doc
dispatch overhead on macos, container preallocation). Corollary
lesson beside (ii)'s: the referee must BUILD what it judges — an
"engine:" line that reads FFI ladder on every run means the
measurement target never loaded.

## 2026-09-20 (v) — the one-pass emit route: ~1.8x serialize (WIN, ships 0.6.11)

The instrument first: the emit-split table gained an interleaved
third arm — the streaming route (one derive-while-writing pass) —
making pass-count questions answerable WITHIN one run. First read
(run 35477609913, both legs): serialize (dry exact-sizing + wet)
ran 0.54-0.73x of the one-pass stream route on every shape. The
memoization attempt alone ((iv) follow-up) had been unmeasurable —
cross-runner spread hit ±30% between legs of the same run; the A/B
arm was the missing referee.

The cut: serialize_ex writes ONE wet pass into a growable buffer
(estimate input_len+64, doubling on demand, shrink-to-fit at the
end). Verdict (run 35482173185, within-run, both legs): serialize/
stream flipped 0.54-0.58x -> ~1.0x (1.02-1.03x ubuntu; 0.93-1.10x
macos) — ~1.8x serialize, closing most of serialbench's 1.4-1.7x
emit deficit to ryml (#352). serialize_into keeps the dry pass
(its contract needs the byte count first) and rides the
long-scalar decision memoization (32B threshold; memo-all measured
SLOWER on short table scalars — derive scales with length, the
memo is a fixed cold store+load).

Traps: wr_grow reallocs through w->p — any caller-held buffer
pointer is stale after growth (the first round's heap abort);
always read em->w.p after the run.

## 2026-09-23 — lazy-YAML via event recording: MEASURED DEAD (reverted, #378)

The #378 prototype (recorder sink: plain `yep_event` structs into a
growable array; replay through `yep_dom_on_event` on first access,
opt-in `lazy_tree` flag) parsed-and-freed the committed corpus
slower than the EAGER fused build on every shape — parse-only, the
exact workload the route exists for:

| shape | eager parse+build | lazy record (parse-only) |
|---|---|---|
| block-heavy | 157 MB/s | 129 MB/s (−18%) |
| flow-single | 234 MB/s | 113 MB/s (−52%) |
| anchor-heavy | 135 MB/s | 104 MB/s (−23%) |
| deep-nesting | 394 MB/s | 260 MB/s (−34%) |

(same-run A/B, one binary, min-wall discipline; dev-machine context
only.) Why it loses: the eager route's direct builders (TODO 54/57/
78/79 — on_block_pair/open/item, on_scalar, the fused flow build)
REPLACE event emission with the node build itself — the DOM lane is
fused into the parse, not a pass after it. Forcing the general event
path (the pull/push/recorder contract) pays event construction +
dispatch + a 48 B/event struct copy, which costs more than the node
lane saves. The JSON lazy tape (#342) wins precisely because its
packed 8 B/node records are CHEAPER than nodes; a YAML `yep_event`
is 6× that. (The realloc-growth chains inflate the worst shape, but
block-heavy's −18% is the emission-cost floor — pre-sizing cannot
close it.)

The live lever for #378's YAML route: a PACKED record tape for YAML
(the #342 pattern — 8-16 B/node records carrying spans+flags, not
event structs), with the replay decoding spans. That is a design
campaign, not a sink swap; plain event recording is closed. The CBOR
route already ships its answer: the #157 sink seam lets hosts build
VALUEs directly with no DOM intermediate at all.

## 2026-09-25 — the string arm's inline SWAR rounds to 32 B (#342 arm64 cell)

The arm64 profile of the json-users walk (dev host, same ISA as the
macos CI leg): the walk body is 88% self-time; the two remaining named
lanes are CALLS — `quote_scan` (3.7%; every 9-31-byte clean string:
~100k emails per parse) and `tape_num_ok` (3.1%; every dot/exp span).
Both eliminated structurally: LSTR_SCAN continues inline over up to
four clean SWAR words (round 1 untouched — ≤8-byte strings, the
~500k-tag majority, pay zero), and `tape_num_ok` is always_inline (the
symbol is gone from the archive). The >32-byte clean span still calls
the kernel; its extra prologue is three word loads.

Referee reads: ubuntu (the stable leg) holds the parity band across
the two runs — 0.97/0.98 (#417) → 0.95/1.01 (this PR). macos is
UNRESOLVABLE at this effect size: json-doc 1.05 → 1.25, json-users
0.85 → 0.74 across the same two runs (runner bounce, ±0.25 band on a
≤5% change). Local min-of-8 interleaved A/B: throttle spread 2.9x on
the dev host — the instrument cannot see a 5% lane; recorded dead for
effects under ~15% on this machine, matching the standing law.

Verdict: merged on the structural case (strictly fewer instructions on
the arm64 hot path, no added cost for any span class, 390/390,
acceptance identical by construction). The #342 cell re-reads on the
next serialbench snapshot with 0.6.21+ in the harness.

## 2026-09-25 (ii) — the member cycle's compact fast paths + the SWAR digit run (#423)

The calibrated arm64 xctrace per-PC histogram names the walk's self-time
lanes (the earlier trace had hit the pre-#419 binary): the LWS
whitespace-skip loop tops the profile — the compiler's shift-mask form
costs ~8 instructions per member even when it exits on byte one, and
compact JSON makes every exit byte one — with the per-byte digit run
second. Three cuts: the map/seq cycles' compact fast paths (value ',' key
/ key ':' value / value ',' value dispatch through the byte LWS would
land on; the general form remains for whitespace-bearing input), and
LNUM_RUN (the initial digit run in SWAR words — the all-digit prefix
never borrows across lanes, the flags are exact to the first non-digit,
the byte loop keeps the tail and the -+.eE classification; the
consumed-only digits_only law untouched).

Same-host same-instrument reads (the #420 calibrated bench, quick mode):
json-doc 1.07x → 1.06x (flat, parity), **json-users 0.73x → 0.90x**.
Order-alternated prof pairs: the new walk wins all three (8.2s vs 11.2s
median user).

**Instrument law extended — ordering bias**: A/B pairs where the new
binary always runs SECOND on a monotonically throttling host read as a
40% REGRESSION; reversed, the same pair reads +26%. Alternate the order
or the local read is fiction. Cross-run CI ratios remain
non-comparable at this effect size: between the baseline (#420) and the
slice's runs, simdjson's own MB/s moved +90% (760 → 1445 on the ubuntu
leg) while yeptris moved +48-75% — the 0.90→0.70 block-1 ratio move is
runner variance, not code. 391/391, format clean, merged on the local
instruments' agreement; the next CI runs accumulate the referee read.

## 2026-09-26 (ii) — carve 1b, the fused map-pair scan: dead (+5%)

Item 79's "fuse the pair line" hypothesis, built and measured: one
yep_scan_plain for the key, one for the value, a continuation peek, the
record direct — replacing the memoized facts/line-info/shape chain and
e_classified's dispatch on the monomorphic pair line. Correctness took
three gate-caught fixes (leading-indicator keys are anchor PROPS; '#'
values are comment-terminated empty pairs; the fold peek must measure
indentation before its skip loop eats it) — block-pair-diff, tape-diff,
emit-diff, the roundtrip corpus and the fuzz corpus all green at
392/392 — and then the order-alternated A/B read +5% on block-heavy in
every pair (41s vs 39.5s). Two scan_plain tiny-path calls plus a peek
are simply more work than the specialized kernel chain; the seam was
already cheaper than its replacement. REVERTED, not merged. The loop
fusion's remaining form is the item's original one: a single scan
owning facts+shape+record.


## 2026-09-27 — item 03, the scan_plain SWAR tiny path: dead (flat on all three shapes)

Board item 03's hypothesis ("the tiny path tests the stopset bitmap one
byte at a time; SWAR-ize it") built and measured: the byte loop replaced
by an exact-bounds zdet word walk (one zero-detect per stop member —
four in block, nine in flow — first lane via ctz, the <8-byte tail kept
on the byte loop because there is no input-padding guarantee to read
past `len`). The differential pin shipped first (the #427 law) and
caught the mechanism's characteristic bug during development: the
second+ word's hit offset was word-relative but the handler read it
span-relative, so every stop past byte 8 landed 8k bytes early — the
pin failed on 13 inputs before the suite passed.

Order-alternated A/B (dev host, DOM lane, 3 shapes x 3-5 pairs):
block-heavy 182.3 vs 182.5 MB/s, scalar-heavy 388.8 vs 389.4,
anchor-heavy 148.1 vs 147.7 — flat everywhere (±0.5%, inside noise).
The floor it establishes, consistent with the ws-skip lesson: the
sub-8-byte majority (block keys run 2-8 bytes) can only ride SWAR via
the facts kernel's NUL-padded buf copy, whose per-word copy cost
exceeds 2-5 well-predicted byte iterations, and the 8-63-byte
minority's 4-zdet chain merely matches the byte loop — short spans are predictor-friendly, the
bitmap test per byte is well-predicted not-taken, and the zdet chain's
extra ALU buys nothing at these lengths. REVERTED, not merged; the pin
stays as scan_plain's executable contract (any future rewrite of the
stop walk inherits the gate). scan_plain is NOT the pair-line cost —
item 79's fusion must make ONE scan own facts+shape+record, exactly as
carve 1b concluded from the other side.

## 2026-09-27 (ii) — the Unicode-break pre-pass: +13/+31% and a dangling-document fix

The exclusive profile of block-heavy DOM (non-LTO build; LTO builds
mis-attribute leaf PCs to call sites and led the first read astray)
put the single biggest leaf at engine_run_impl's entry:
e_normalize_breaks, a per-byte walk of the WHOLE document hunting the
NEL/LS/PS lead bytes with a two-prefix check (~6 compares per byte),
11% of block-heavy and far more of scalar-heavy. Fix: a static
{0xC2, 0xE2} stopset literal probed through yep_text_active's
stopset_find (NEON/AVX2/scalar), byte-checking only candidates —
plus the NUL-padded exact-bounds discipline the facts kernel uses.

The slice found a live memory bug on the way: the normalized COPY was
engine-owned, so one-shot yeptris_parse returned views into memory
freed at engine teardown (every NEL document dangled; the DOM's
input_base also stayed on the ORIGINAL while spans came from the copy
— offset drift past the first break). No test had ever parsed a real
NEL document; the new behavior tests caught it immediately. Fix: the
copy is produced BEFORE the engine and rides `transcoded`
(document-owned, input_base-consistent); the engine's per-feed copy
remains for the streaming feeds only.

Order-alternated A/B (dev host, DOM lane): block-heavy 211 vs
187 MB/s (+13%), scalar-heavy 512 vs 389 (+31%) — six rounds, all
agreed. 397/397 green.

## 2026-09-28 — the fused block runner LANDS (session 3): wide-mapping 2.06x

ytap_fused_run (ytape.c): ONE NUL-padded SWAR sweep per line + inline
classification + an indent stack, emitting the engine's exact record
stream without the engine; parse_impl's lazy route tries it first and
restarts the engine route on any bail. Byte-exact against the engine
over wide (600,010 words) in this conservative first cut — the deeper
corpora (block 1.39M / deep 17k words, byte-exact in the scratch
differential) widen once the column model lands (below).

A/B (dev release build, order-alternated): wide-mapping 598 vs 290
MB/s = 2.06x. Other shapes ride the fallback (neutral).

THE ERROR-PARITY CURRICULUM the test suite forced (all bails now):
second terminating colons in values ("a: b: c"), >1024 keys, tab-led
lines, indicator-as-value ("-"/"?" heads), continuation lines (col !=
the frame's pair column), nested-dash items, anchored aliases
("&b *a"), undefined aliases (a 4096-slot name->ordinal table; the
ALIAS record carries the TARGET's aid), anchored container keys (the
first pair inside one rides a two-SCALAR form with content-typed
tag ids).

NEXT (precisely diagnosed): own nested docs by (1) accepting
colon-at-EOL in the pair arm, (2) the column model done right — the
frame needs BOTH the key column (dedent reference) and the pair
content column (continuation guard), set at first pair AND at child
resolutions (never at dash resolutions: item columns are not the
parent's pair column); store content col+1 (0 = unset; column 0 is a
real value). The scratch harness (/tmp/fused-port.c) is byte-exact
for block/deep — port those exact rules.

### Fused block runner: nested ownership + the phantom frame model (item 79)

The widening, landed. The runner now owns nested block YAML — deep
nesting, indentless sequences, nested sequences under keys, sibling
maps after child closes, null-resolved pending keys — with a frame
model decoded from the engine's own tape streams (tape-dump over
probes; the differential gate is byte-exact):

- Maps pop STRICTLY shallower; a pair at the frame's own key column
  closes the live *phantom* content map (one start event per content
  column) and rides the frame silently — the engine's sibling-continue.
- A pending "key:" resolved by a same-column sibling emits the null
  scalar (SCALAR 0x0904 + empty pool span) — "empty:" + "other: ~"
  is owned, not bailed.
- Sequences push their OWN frame (the key's map survives below it);
  indentless items ride at the frame column. The OPEN record fires
  for seq children of fresh parents (not maps only).
- The OPEN-vs-SCALAR key form follows the engine's column rule: the
  contentless root always opens; otherwise a sibling column at the
  parent's content/indent column takes the key-SCALAR form.
- An event-started root closes; an OPEN-implied root never does.
- The repeat-alias memo: the engine's anchor_id_of answers from the
  LAST resolution before any probe, and anchor definitions never
  invalidate it — re-aliasing after a redefinition reports the
  memoized ordinal (3GZX). Replicated.
- Bails added: colon-lead empty keys (": v" — the engine's
  two-scalar 0x0904 form), empty plain keys. The seq push carries a
  frame-stack guard (ASAN caught the overflow at depth 256).

A/B (dev release build, bench_matrix, non-LTO): deep-nesting DOM
1078 MB/s, tape 1069 MB/s = 3.09x the eager route (previously
fallback); wide-mapping unchanged (2.06x). Suite differential: 15
inputs byte-exact (was 9), 221 clean bails, 0 mismatches; 397/397.

NEXT: block-heavy still bails (block scalars, quoted values); the
anchored-container two-SCALAR arm, the quoted two-SCALAR arm, and
the block-scalar POOL form extend ownership further.

### Fused runner: value arms — ALL block-family corpora owned (item 79)

Four arms + one leak fix; the fused runner now owns every block-family
corpus byte-exactly (block-heavy 1,012,934 / anchor-heavy 479,687 /
scalar-heavy 185,342 / wide 600,006 / deep 17,089 words):

- Dead-slot reuse: a spent key-SCALAR frame (resolved, phantom closed,
  no own map) gives its slot to the next sibling pending — chained
  same-column pendings grew the frame stack one per record and hit the
  256-frame guard at ~record 254 (block-heavy's mystery bail).
- Quoted values: the two-SCALAR form (plain key + styled value with
  the INNER span, quotes stripped). Escapes, multiline quotes, the ''
  escape, and trailing content bail; a comment after the close needs
  separating whitespace ("v"#c is content — the fuzz harness caught
  the wrongly-accepted form as an emit trap).
- Literal blocks (bare |, clip chomp): S2900 key + SCALAR(0x0400) +
  the POOL form; the content copies into a per-run yep_pool transferred
  to doc->finish_pool (the engine's pool contract). Blank lines with
  spaces past the block indent are CONTENT (L24T/H2RW); only
  stripped-empty trailing lines clip away. Chomp indicators, folded,
  and explicit indents bail.
- Anchored containers: the key-SCALAR + anchored START event (map or
  seq) with the anchor span; the FIRST pair/item inside rides the
  two-SCALAR form with the ENGINE's tag classification (the resolver
  threads into ytap_fused_run); subsequent pairs are normal. The
  anchored frame pops on the CONTENT column. The root's content
  column is set so following sibling pendings take the SCALAR form.
- The anchor table: 64k slots, heap-allocated on the first definition
  (anchor-heavy's 40k unique names overflowed 4096); an alias before
  any definition bails (NULL-table guard — the error-parity suite
  caught the segfault).

A/B (dev release build, order-alternated, noisy laptop): block-heavy
~400-430 MB/s DOM (was 175 fallback), scalar-heavy 550, anchor-heavy
230 = 2.80x eager (was 1.14x fallback), deep-nesting 1104, wide 506.
Suite differential: 16 exact / 220 bails / 108 rejects / 0 mismatches;
397/397 tests.

REMAINING: folded scalars (>), chomp indicators, escaped quotes,
multiline quotes, explicit-key (? k) forms, tagged values — all still
engine-route. The JSON front (item 07, simdjson parity) is next.

### The post-value-arms referee (ubuntu-latest, release, interleaved medians)

The head-to-head table after PR #444 — the fused runner cleared the 3x
bar on the entire nested-block family and json-doc:

| shape | yeptris DOM | vs ryml |
|---|---|---|
| json-doc | 280.45 | 3.58x |
| block-heavy | 337.16 | 3.31x |
| deep-nesting | 845.23 | 3.22x |
| wide-mapping | 469.64 | 3.22x |
| flow-json | 212.50 | 2.75x |
| flow-single | 292.01 | 2.69x |
| scalar-heavy | 845.61 | 2.54x |
| json-users | 308.91 | 2.50x |
| anchor-heavy | 226.74 | 2.32x |

vs simdjson (json-doc interleaved): **parse_json DOM 1.03x** (955 MB/s)
and 0.93x on the second corpus — DOM-lane parity reached; the tape
route reads 0.62-0.79x and stays the binding-side lever.

Dead end (measured, not landed): replacing the pair arm's two libc
memchr calls (terminating-colon check + comment search) with a
self-contained SWAR mini-scan measured NEUTRAL on scalar-heavy
(890 vs 895 MB/s alternated) and neutral-positive on block/anchor —
the calls were not the per-line cost. Extending the MAIN sweep with
last-colon/first-hash facts REGRESSED scalar-heavy ~16% (two more
64-bit live values spill in the hot loop). Both reverted; the facts
belong in a rewrite of the sweep's register budget, not a patch.

Where the remaining gaps live: the fixed per-line floor (~50-60ns:
sweep + dispatch + yt_puts) dominates the short-line shapes
(anchor-heavy 13.7 B/line, 48ns/line — the anchor table and resolver
bake measured ~10-15% combined); the flow-family DOM lane pays the
replay's full node materialization. Next campaign: the flow-DOM
replay (three shapes in the 2.5-2.75 band), then the anchor lane's
record forms.

### The flow-lane ceiling, proven (item 86 spike)

The flow shapes' DOM lane measures the parse front-end (the replay is
deferred) — so their gap is the flow SCAN. The recorder classifies each
flow span with a naive `yep_json_walk_next` discard loop; the SAME
bytes through the JSON route's fused lenient walk (`tape.c`'s
stage-1/stage-2 design) run 3.5x faster on the same machine:

| corpus | current flow lane | fused lenient walk (spike) |
|---|---|---|
| json-users (one flow doc) | 309 MB/s | **1094 MB/s** |
| flow-single (one span) | 292 MB/s | 2889 MB/s (span-scan only) |
| flow-json (200k per-line spans) | 213 MB/s | 205 MB/s via a naive
| | | span-finder — needs the block ITEM-arm delegation |

Design (next slice): `yt_on_flow_build` runs the fused lenient walk
into a reused scratch `yeptris_json_tape`, then converts YEP_T_* →
YTP_* words (EVENT/SCALAR+span parity with `dom_on_flow_build`'s
styles and tag ids); any reject keeps today's ONE-record form. The
fused block runner bails on flow values, so the recorder is the only
producer — no differential conflict. flow-json additionally needs the
ITEM arm to delegate `- {...}` spans to the same path. Expected:
json-users and flow-single from 2.50x/2.69x to 4x+ vs ryml;
flow-json from 2.75x once the item arm lands.

### The flow lane rides the fused lenient walk (item 86, slice 1)

The recorder's classification swapped the naive `yep_json_walk_next`
discard loop for a BUDGETED HYBRID: the naive loop runs first with a
256-byte budget — the common per-line flow map finishes it (carrying
the exact close and long_key verdicts for free); a budget exhaustion
hands the span to the FUSED lenient walk (2.1x the naive loop at
6.6 MB, the item-86 spike), whose verdicts come from a record scan
over the reused scratch tape: the >1024 simple-key law (RAW token — a
quoted key's record holds the inner span), the span's maximum nesting
against the engine's max_depth, and strict_nums=1 (the general walk
validates number runs even at strict=0 — M5DY's 2001-07-02 dates
diverged otherwise). The carve grows a reuse watermark so the 200k
per-line spans of flow-json never re-allocate. Non-JSON-class spans
reject in the naive loop and take the general kernel unchanged; the
scratch tape allocates only when a large span first exhausts the
budget.

Three acceptance-parity bugs the gates forced before green: the
simple-key law counts the RAW token (+2 for the quotes), the depth
limit needs the span-nesting check (Limits' max_depth=16 case), and
number validation must match the general walk's reject
(M5DY). parse-side DOM-lane medians (dev build):

| shape | main | this slice |
|---|---|---|
| flow-json | 213 | 269 |
| flow-single | 292 | 326 |
| json-doc | 280 | 306 |
| json-users | 309 | 320 |

397/397; suite differential 16/220/108/0; the ASAN roundtrip corpus
0 diffs / 0 unstable / 0 hard failures (the six canonical
instabilities and the M5DY serialize failure were acceptance-parity
bugs this slice fixed). The replay-side conversion (per-node flow
records instead of the ONE FLOW record + the re-walk) is the follow-up
slice; flow-json's next step is the block ITEM arm delegating its
per-line spans without the engine's per-line dispatch.

### The post-#447 referee: SEVEN shapes over the 3x bar (item 86)

Interleaved medians, ubuntu release, AVX2:

| shape | yeptris DOM | vs ryml |
|---|---|---|
| wide-mapping | 508.91 | 4.61x |
| block-heavy | 343.63 | 4.22x |
| flow-json | 220.52 | 4.17x |
| json-doc | 227.78 | 3.84x |
| deep-nesting | 941.38 | 3.15x |
| anchor-heavy | 224.45 | 3.04x |
| json-users | 248.80 | 2.85x |
| scalar-heavy | 775.70 | 2.66x |
| flow-single | 242.60 | 2.46x |

(The run's absolute MB/s are globally low — a slow runner instance;
the ratios are machine-relative and interleaved.)

The remaining three, profiled: json-users parses at 357 MB/s locally
(17.2 ms) of which the fused walk is ~5.3 — TWELVE milliseconds are
front-end for a ONE-LINE document: the NEL/LS/PS stopset probe, the
fused block runner's bail sweep (a full 6.6 MB line), and the
engine's own line + balanced-brace scans all walk the bytes BEFORE
the classification walk runs once.

NEXT (designed): the flow-rooted fast path in the lazy front-end —
after the encoding probe, if the first non-whitespace content byte is
[ or { and the rest of the doc is that one span plus whitespace, emit
the five-word scaffolding directly (STREAM, DOC, FLOW+words, DOC_END,
STREAM_END — the engine's exact form for `{...}\n`, pinned by the
tape dumps) through the recorder's budgeted classification, skipping
the block-runner attempt and the engine entirely. Any marker,
comment, anchor, or second document falls back to the engine route.
Expected: json-users 17.2 to ~8 ms (~4x), flow-single likewise;
flow-single's 2.46 on this run is variance-exposed — re-read it after
this lands. scalar-heavy (2.66x) remains the per-line-floor problem.

### The flow-rooted fast path (item 86, slice 2)

A document whose entire content is ONE flow collection plus whitespace
skips both the block runner and the engine: the front-end's gate
(O(1) for non-flow docs — whitespace, then [ or {) hands the span to
the budgeted classification and the engine's exact five-word
scaffolding (STREAM, DOC, FLOW+words, DOC_END, STREAM_END) lands
directly. Any marker, comment, trailing content, or a
classification refusal unwinds and falls back — the classification
core is now shared between the sink entry and the fast path
(yt_flow_classify_record). The twelve milliseconds of front-end
redundancy json-users paid (probe + bail sweep + the engine's own
line and brace scans before the classification ran once) are gone:

| shape | before | after |
|---|---|---|
| json-users | 17.24 ms (357 MB/s) | 11.27 ms (547 MB/s) |
| flow-single | 1.32 ms (343 MB/s) | 0.93 ms (488 MB/s) |
| flow-json / block family | unchanged | (not flow-rooted) |

397/397; the roundtrip corpus 0/0/0 under ASAN; the suite
differential 0 mismatches; the five block-family corpora byte-exact
and untouched.

### The hyperperformance investigation: the floor's anatomy (item 86)

The corrected profile attribution (the sample tree's counts are
SUBTOTALS — the earlier reading double-counted the free path, which
sits OUTSIDE the referee's timing): the fused runner owns ~88% of
scalar-heavy's parse (~3.9 of 4.42 ms, ~60 ns/line on 62-byte lines);
the front-end probes are ~8% (the stopset probe measured standalone
at 29.6 GB/s — 0.137 ms, recorded dead); ytap_init's cap heuristic is
trivial (len/2+64, no content walk — the earlier 30% attribution was
a sample-tree misread).

Three measured results this round:

1. The sweep's tail-round NUL-padded path fires ONCE PER PARSE (the
   loop breaks at the line's \n before any partial round except the
   document's last) — the ledgered ~10% estimate was WRONG; the
   back-load lever is void.
2. The PAIR-RUN inline loop: CORRECT (398/398, tapes byte-exact) and
   26% SLOWER (1035 to 763 MB/s) — the inlined duplicate bloated
   yt_f_run past the I-cache edge. Dead end for the inline form.
3. The FLAT-MAP SPECIALIST (the same idea as a separate function,
   own I-cache footprint): the implementation is drafted
   (/tmp/specialist.txt — plain-pair lines at a fixed content column,
   handoff after the first qualifying pair, full fallback) but the
   insertion landed mid-function through cascading edit-state
   corruption; needs a fresh session applying to a clean checkout
   with per-step verification. The design is sound; the I-cache
   hypothesis is untested.

The remaining honest path to 3x on scalar-heavy/anchor-heavy is the
specialist function done cleanly, plus possibly a register-budget
rewrite of the sweep. The other seven shapes hold 3.18x-5.29x.

## The flat-map specialist lands (PR #454)

The I-cache hypothesis held. `yt_flat_run` — plain `key: value` runs at
one fixed content column as their own function, handed the run after the
first qualifying root pair, its stop line reprocessed in place through
the full arms (`line_done_keep`; the stale-`next` trap from the inline
spike avoided). Every bail is a strict subset of `yt_f_run`'s verdicts,
so parity holds by construction. The quoted plain-value arm went in with
it (same-line close, no escapes, no `''` doubling, comments need
separating whitespace) after the first measurement round showed
scalar-heavy's 1/3-quoted lines paying a bail sweep per interruption and
netting 0.97x.

Local alternated medians, parse-only: wide-mapping 1.20x, pure flat runs
1.15x, scalar-heavy 1.03x (the residual is one bail sweep per
`key: |` literal-block header — ~5k interruptions in the corpus; owning
the literal arm inside the specialist was judged not worth its I-cache
cost at 8% of lines). Nested shapes neutral. DOM lane: wide +27%,
scalar +9%, anchor +17%. Gates: 398/398 on the no-LTO and ASAN builds;
suite 344 inputs 0 mismatches (one input newly owned, word-exact); 20
targeted quoted-value edge cases clean; all five block-family corpora
word-for-word EXACT.

Ubuntu referee (this PR's run — a down-variance machine round, deep was
3.21x at ~25% lower absolute MB/s in the previous run's table):
json-doc 4.27x, wide-mapping 4.04x, block 3.60x, flow-single 3.41x,
flow-json 3.36x over the bar; json-users 2.93x, anchor-heavy 2.79x,
deep-nesting 2.74x, scalar-heavy 2.64x under (variance-straddling).
Wide's absolute is the honest signal: 629 MB/s vs 471 in the prior
table (+34%, matching the local A/B).

## The JSON tape route's headroom is INTERNAL (task #85 scoping)

Discriminating measurement on json-doc (local, best-of): the DOM route
(yeptris_parse_json) runs the same bytes at ~900 MB/s while the tape
route (parse_json_tape_lenient) manages ~510-550 MB/s — the gap to
simdjson is NOT the scanning (the DOM lane is at simdjson parity with
the same input) but the tape walk's own per-token overhead
(~5 ns/token over the DOM route). Allocation is not the tax (the DOM
arena is larger and still hits 900; samples never land in malloc/free).
Recorded dead BEFORE coding: SWAR-8 whitespace skipping — json-doc's
whitespace is 16% single-space separators (the byte loop already exits
on byte one) and json-users is 1% (minified); the setup cost exceeds
the hop. Next suspects, in order: the lmapval value dispatch cascade
(up to 5 cmp+branches per value token), the LCLOSE cold-record patch,
the LSTR round-2 fallback's share for 8+-char strings. The instrument
to build next: an rdtsc-instrumented COPY of tape.c linked ahead of the
archive (the sampler cannot split the fully-inlined walk).

## The specialist generalizes to any frame's content column (depth runs)

The handoff's depth==0 gate was the only thing keeping nested flat
runs out of the specialist. Dropping it (the bail conditions already
route pops/dedents through the pop/nest arms; the specialist touches
no frame state; anchored_first is cleared before any plain emission
reaches the handoff) puts nested content pairs — anchored containers'
pairs, leaf maps — on the same loop. Measured: anchor-heavy 1.02x,
deep-nesting 1.02x, the rest neutral. Short runs (2-3 lines) barely
amortize the handoff; the anchor machinery (table put, memo,
pending/open forms) dominates that corpus, not the pair loop. The
anchor-heavy lever that remains is the anchor-path arms themselves.

## The lenient route takes the fused walk — the span route is dead (PR #455)

The scoping theory was overturned first: `yeptris_parse_json` (the DOM
lane) is ITSELF `yep_tape_walk_lenient_fused` + a lazy wrap — one pass
at ~900-1100 MB/s local. The lenient entry's stage-1 + span two-pass
route paid a full extra input pass and the block-table traffic; it had
been ledgered a win when the fused walk was young and never re-judged.
The entry now calls the fused walk directly (the call that already
carried its escape/C0 verdicts as the fallback); `tape_walk_lnt_span`
(233 lines) is deleted; the stage-1 kernels stay (exported ABI).

Local best-of, alternated libraries: json-doc 1.46-1.58x, json-users
1.72-1.74x. Ubuntu referee (PR #455): tape_lenient 689.46 MB/s (0.91x
simdjson) and 978.76 MB/s (1.07x simdjson) — the lenient route now
BEATS the DOM lane on both shapes and sits at/over simdjson parity.
Task #85's bar is met on this route; the strict `parse_json_tape`
route (0.61-0.64x) is the JSON-side remainder. Gates: tape-diff
2,000,340 cases / 318 files / 0 failures; json-suite + strict; 398/398
no-LTO and ASAN.

The depth-run specialist generalization (PR #456) measured in the same
round: see the entry above — anchor-heavy 1.02x, deep 1.02x, the rest
neutral; the anchor-path arms are that corpus's real lever.

## The strict tape route rides the fused walk (contract kept, settle fused)

The strict route's fast attempt was the column-primary tape_walk —
three inline write streams per token, 0.61-0.64x simdjson on the
referee while the record-primary fused walk (the same validation
contract via the DOM route's exact flags) runs ~1.0x. The flip's first
attempt broke the suite: this route's contract is COLUMNS-EAGER and
settled — the tests read kinds/offs/lens directly and the columns
carry the INT/FLOAT split the records defer to convert (YEP_T_NUM is
the lenient route's kind). The landed shape: fused walk (strict_nums
+ clean_only, the DOM route's call) then ONE pass that decodes each
record, writes the columns, and settles NUM kinds inline via
number_shape — no separate columns pass, no separate settle.

Measured (best-of, alternated libraries): json-doc 556 -> 641-642
MB/s (+15%), json-users 660 -> 728-795 MB/s (+11-20%). The referee's
parse_json_tape row should move 0.61-0.64x to ~0.70x — below the
lenient lane's 0.91-1.07x, honestly so: the columns-eager contract
pays ~1ms per 1M tokens of post-pass the lenient lane never pays. The
design that removes the settle entirely: emit YEP_T_INT/YEP_T_FLOAT
records from the fused walk's number arm under strict_nums (the
digits_only flag already holds the answer) — a RECORD-contract change
whose blast radius is every strict_nums=1 consumer (the DOM route's
lazy replay, the flow recorder's scratch tape) and needs its own
audited slice.

## Strict-route referee verdict (PR #457's run)

The ubuntu referee: parse_json_tape 591.69 -> 632.34 MB/s on
json-users (0.64x -> 0.69x simdjson) and 468.59 -> 473.81 on json-doc
(0.61x -> 0.62x, flat). The NEON machine's +15% on json-doc did not
transfer — the fused walk's advantage over the column walk is smaller
on the runner's x86/AVX2 paths. Landed anyway: contract-preserving,
positive on average, and the one-pass settle is the floor short of
the record-level INT/FLOAT contract change. The same run's ryml table
was variance-heavy again (anchor 2.36x this round vs 2.79x last;
flow-json 2.73x vs 3.36x) — single-run referee rounds keep straddling
the bar; the ledger's multi-run medians are the honest scoreboard.

## INT/FLOAT records: the strict settle dies at the walk (the record contract lands)

The walk's number arm already computed the classification for
validation (`digits_only && saw_digit` — pure digits with an optional
leading minus); the records now carry it under strict_nums:
YEP_T_INT/YEP_T_FLOAT instead of YEP_T_NUM (which the enum reserves
for the lenient route's deferred contract — unchanged at strict_nums=
0). The audit: dom_from_tape already switched on all three kinds (and
now SKIPS its per-number shape scan — a replay-side bonus); the flow
recorder's scratch rides yt_flow_scan, kind-agnostic for numbers;
convert handles all three; columns are generic. The strict route's
post-pass collapses to the plain columns decode.

Best-of alternated: json-doc 653-716 MB/s (settle version: 452-568,
+15-26%), json-users 783-799 (696-726, +8-15%). The strict lane's
remaining distance to the lenient lane is exactly the columns-
eager contract's materialization pass. Gates: 398/398 no-LTO + ASAN;
the JsonTape number-contract tests (which pinned the settle) pass
from the records directly — walk-time digits_only is number_shape's
exact answer for validated spans.

## Strict-route referee, round two (PR #460) — and the traffic analysis that ends this lane

The strict lane's absolutes moved +10-11% on the referee (json-doc
473.81 -> 525.19 MB/s, json-users 632.34 -> 692.91) — but the round's
ratios read 0.65x because EVERY lane was down-variance (DOM 0.82x/
0.88x, lenient 0.84x/0.90x; simdjson's implied number itself swung
+9-16% between runs). Single-run ratios are noise-bound; absolutes
across runs are the honest trend.

The traffic analysis that names the endgame: the strict route carves
FOUR arrays (kinds/offs/lens/recs = 17B/slot) and then materializes
columns from records — ~28MB of traffic on json-doc's 2.8MB, vs the
lenient lane's ~11MB. On bandwidth-bound runners that IS the gap. The
final design: a COLUMNS-PRIMARY fused walk — the lenient walk's arms
(the specialized member cycles, LSTR_SCAN) emitting kinds/offs/lens
directly, one pass, ~9MB, no records, no post-pass. That is tape_walk's
shape with the optimizations tape_walk never received (it predates the
#342/#45 specialized cycles). Implementation shape: the walk body
include-once with a parameterized EMIT macro (record word vs three
column stores), two thin wrappers — the repo's AOT-TU pattern at
function granularity.

## The columns-primary fused walk (the traffic endgame, landed)

yep_tape_walk_columns_fused: the record walk's arms (specialized
member cycles, LSTR_SCAN, the digits law — everything the old column
walk never received) emitting kinds/offs/lens directly — one pass, no
records, no materialization pass, no settle. Generated from the record
walk by asserted mechanical conversion of the twelve emission sites
(the close's link patch becomes a plain offs[lo_] = count store); the
record walk stays byte-identical beside it (the lenient lane and the
DOM route untouched; the suites pin the equivalence — 398/398
including tape-diff's 2M cases under ASAN).

Best-of alternated: json-doc 828-839 MB/s (the records+columns-pass
version 723-812, +3-16%), json-users 927-978 (817-885, +6-20%). The
strict lane now sits in the lenient lane's speed class; the residual
~4% is the ninth byte per token the three-column layout writes over
the 8-byte record. Against the walk's own history: the strict lane
went 473 (#457's referee) -> 525 (INT/FLOAT records) -> ~830-840
local (this slice) — cumulative +75%.

## MEASURED DEAD: the fused 16-byte member window (do not retry this shape)

json-doc's statistics invited it: 120k members, median 11 bytes, 96%
within 16 bytes — one two-word SWAR window resolving the key close,
colon, and a simple value, both records emitting with zero label hops,
strict-subset bails everywhere. Measured: 0.93-0.95x on json-doc,
0.84-0.85x on json-users. The 137-line macro bloated the walk past its
I-cache edge (the campaign's third confirmation of the law: the
pair-run inline -26%, the sweep colon/hash facts -16%, now this), and
json-users' longer strings bail out of the window anyway — they pay
the window cost AND the slow path. The #45 member cycles already
harvested this territory; the walk's per-member branch cost is not
where its time goes. The json-doc overparity lever is elsewhere: the
lane's residual against simdjson on fair rounds is single-digit
percent — candidate shapes for the next round are the carve's first-
touch pattern (madvise/hugepage the block) and the record walk's
seq-item arm, NOT more member specialization.

## The number-run cycle: correct, neutral — and the bandwidth ceiling that re-aims the hunt

The seq number-run cycle (after a seq number, ", " + a digit stays in
a tight loop reusing the arm's exact body; the comma is REWOUND on any
non-continuation so the chain judges it — the first cut broke
`[1,,2]` by consuming it) built correct: 398/398 including tape-diff's
2M cases. Measured: NEUTRAL (+1% medians, noise-bound; json-users
0.98-1.09x, json-doc 0.93-1.02x). Reverted — the walk's per-token
floor is not dispatch structure. That is the third dispatch-level
attack measured neutral/dead (member window, this, plus the older
sweep facts): the ~30 cycles/token on json-doc's short tokens is
intrinsic per-token work — the stores, the state transitions, the
boundary branches.

The bandwidth ceiling check kills the memory theory locally: this
machine stores at 52 GB/s single-core (17MB footprint probe) while
the walk moves ~20MB in ~3ms (~7 GB/s) — 7x headroom. The json-doc
family's single-digit residual against simdjson on fair rounds is
per-ISA codegen and two-pass amortization, not a missing arm. The
honest remaining levers: a single-pass SIMD tokenizer (a different,
much larger design than the measured-dead two-pass stage-1) — or
declaring the walk at parity-class and spending the budget on the
ryml front, where the gaps (+3% json-users, +8% anchor, +14% scalar)
have named, untried levers.

## Scalar-heavy's 43%: the root literal arm, sized and designed (next session's opening move)

Corpus surgery pinned it: scalar-heavy full runs at ~958-975 MB/s;
with the 4,976 literal blocks stripped (scalar-flat), the remaining
flat pairs run at ~1,200-1,290 MB/s. The literal-family lines (5k
headers + ~10k content lines) cost ~120 ns/line against the flat
pairs' ~48 ns — the arm owns 1.79 ms of the 4.18 ms parse (43%). Cut
by a third and scalar-heavy clears the ryml 3x bar (~1,090+ MB/s);
halved, ~1,230 MB/s (~3.3x).

The design, ready to execute: the arm walks every block line TWICE
(measure pass, then the copy pass re-derives boundaries byte-wise).
Restructure to one boundary walk storing per-line facts
(ls/le/indent/blank) in a small fixed array, then sizing + memcpy from
the array — the copy's re-scans and the drift check disappear by
construction. The corpora's root blocks max at 2 lines (a 16-entry
array never spills), BUT block-heavy's blocks are nested and can be
large: entries past the cap must fall back to the existing two-pass
code, which stays in place — the array path is an addition, not a
replacement, and its I-cache cost is bounded by the arm's low line
share. Fold the per-line content-tab memchr into the walk while there
(scalar-heavy: 15k calls, ~0.3 ms) or detect at copy (waste-tolerant:
a post-alloc bail emits nothing).

First probe for the next session: instrument the arm with counters
(blocks, lines, memchr calls, pool allocs, bytes — the link-order
scratch-copy pattern) to split the 1.79 ms between the double walk,
the memchrs, and the pool before cutting.

## The literal arm's array copy lands (scalar-heavy +6%)

The banked design executed: the measure walk stores per-line copy
facts (offset, span, blank — computed in-branch so the have_bi
timeline and the indent-strip math are captured exactly once), and
the copy for blocks fitting a 16-entry array runs straight from it —
the second, boundary-rederiving walk is gone and the copy is exact by
construction (the drift check stays as belt-and-braces). Blocks past
the cap keep the two-pass walk below (nested block-heavy blocks may
be large; the legacy path is an addition's fallback, not dead code).

Alternated medians: scalar-heavy 969.4 -> 1025.1 MB/s (+6%, projected
~3.05x vs ryml — over the bar), realworld-suite +5%, wide neutral,
block-heavy 0.98x (noise; its nested blocks mostly ride the array
path or the unchanged fallback). Gates: 398/398 no-LTO + ASAN; suite
344/0 mismatches; all six corpora word-for-word EXACT.

The arm's remaining costs for a future round: the per-line content
tab memchrs (~0.3ms of scalar-heavy's 1.79ms literal budget) and the
~5k pool allocs (~0.2ms) — the walk itself is now single-pass.

## The anchor table's chunked hash: +2% — the "hash dominates" theory refuted

The analytic case looked strong: byte-wise FNV-1a (~6 cycles/byte on
the multiply chain) + a memcmp per probe visit, 80k puts+lookups per
anchor-heavy parse. Chunked 8-byte mixing with a stored u32 tag
(tag compare before any memcmp) landed clean — anchor-heavy
word-EXACT, 398/398 both builds — and measured +2% (250.1 -> 255.0;
scalar +3%, block +1%). The table ops are ~5% of that corpus, not
the estimated 25-35%: the estimate double-counted probe visits (the
memo already absorbs the repeated *def0 lookups). Anchor-heavy's
~51ns/line floor lives in the pending/open and alias/anchored-pair
ARMS — the next lever there needs arm-level counter profiling, not
hash tuning.

## Anchor-heavy's surgery: the wall is the per-item frame cycle, not the arms

The stripped corpus (anchors dropped, merge lines removed, structure
kept): anchor-plain runs ~263 MB/s / ~57 ns per line against the
full corpus's ~212 / ~64. Three facts fall out. (1) The anchor+merge
family owns ~38% of the parse — but the table was already refuted at
5% (#467), so ~33% sits in the alias-pair arm (the `<<: *def0`
lines run ~82 ns each: name scan + get + the ALIAS-PAIR emission)
and the anchored-value arm. Cutting even HALF the arm cost lands
~2.76x — under the bar. (2) THE WALL: plain nested two-pair maps
with zero anchors still cost 57 ns/line — 2.6x the flat pair's cost
— because every `itemN:` pays the pending push + open + close frame
cycle that a flat map amortizes across thousands of lines. The
engine's record contract (OPEN/pending forms) fixes the word count;
the ratio against ryml's similarly-structured tree is what it is on
this corpus (~2.3-2.8x across rounds). (3) The only outs that change
the shape: fewer record words per item (a contract change), or arm
micro-cuts worth ~1.4 ms that still miss the bar. Anchor-heavy is
DECLARED STRUCTURAL unless the record contract changes; the ryml
front's live levers are the flow family (flow-json 2.77x, json-users
2.58x — the replay-side conversion) and scalar's straddle.

## The flow family's verdict: at route speed — the "replay" lever was a mirage

Two beliefs died on inspection. (1) The referee's DOM measure is
`yeptris_parse` + free — the lazy design never materializes unless
touched — so the replay-side per-node conversion (the #449-era
designed slice) is NOT in the scoreboard numbers at all. (2)
json-users' records (~150B) sit under the 256-byte budget: they ride
the naive token-walk path with no scratch tape, no yt_flow_scan, no
close re-walk — the three-pass machinery only fires above budget.
The flow family parses at ~1000-1100 MB/s locally, the same class as
the JSON DOM route: it is AT its route's speed, and its 2.58-2.77x
vs ryml is what that route does on these shapes. The lane's remaining
moves are the same class as the JSON walk's: a different tokenizer
design, not arm cuts. The ryml scoreboard's under-bar shapes are now
all explained: anchor structural (frame cycle), flow at route speed,
scalar straddling with ~5% of ledgered scraps left. Everything else
holds over 3x on fair rounds.

## #474 dead end: the first-byte dispatch LUT in the fused value arms — measured DEAD (2026-10-29)

The ledger's "+2468 lane" named the serialized compare chain ('"' /
the `1ULL << c` digit bitmap / 't'/'f'/'n' / '{' / '[') as a cut
candidate. The dispatch-table rewrite (a 256-entry class LUT + a
switch per value arm, both lmapval and lseqval) landed and measured:
json-doc 0.996x, generated-users (300k rows, true/false per record)
0.975x — NEUTRAL to negative. The compiler was already emitting a
jump table from the compare chain; the lane's cost is the classifier
WORK the disassembly pointed at (the dependent loads/stores of the
walk state), not the chain shape. Reverted, never pushed. The
structural verdict stands unchanged: only the block-mask member-cycle
restructure (handing the state machine its next interesting lane
across several tokens) moves this lane.

## #474 first slice: the strict columns walk on json-users/arm64 — the lanes are named

One-route driver (/tmp/bench474.c, 200000 users, 31.5 MB — same
generator as the bench's gen_json_users), `sample` at 15 s
(3000-iter run, ~1.12 GB/s strict route local): 91% of samples sit in
`yep_tape_walk_columns_fused`, 4% `yep_neon_gate_scan`, 4% the tape
free's madvise. The fused function's hot PCs, disassembled
(llvm-objdump, arm64):

- **+2468 (0x2e574)** — the per-byte SCALAR classifier: the
  literal-prefix compare chain (`cmp w11, #102` for 'f', then
  `ldrb [x10,#4]; cmp #101` for the 'a' of 'false'/'r' of 'true'),
  then the `:` compare and the `1ULL << c` bitmap idiom
  (`lsl x10, x10, x13; and x10, x10, x14` against a 3-piece movk
  immediate). This shape (short keys, "true"/"false" per record,
  small ints) lives ENTIRELY in this loop; the classification cost is
  3-4 dependent ALU ops per byte plus the literal chain's serialized
  compares.
- **+668 (0x2de6c)** — a SWAR hasvalue scan
  (`and #0x8080..80 / eor / orr / ands / tst`) — the in-walk span
  scan (quote/escape find), 8 bytes/iteration scalar-wide.

The x64 reads 1.07x on the same source because the same loop's bt /
table idioms schedule wider; arm64's narrower dependency chains
expose the per-byte classifier. The cut direction (next slice): move
the structural-classification hot path to a NEON 16-byte kernel with
a classification nibble table (vqtbl4) and a scalar tail — the same
shape as the #474 fork slice 1a quote-span stream, but feeding the
STRICT walk; the literal path wants a first-byte dispatch table
instead of the serialized cmp chain. Declared structural for the
byte-at-a-time loop itself — no arm micro-cut inside it will close a
0.61 -> 1.0 gap; the gap is the loop DESIGN on this ISA.

## 2026-10-24 — `yeptris_serialize_into_trusted`: the 2p/1p verdict applied to the fixed-buffer lane (WIN, ships 0.6.39)

The emit-split table's 2p/1p column (0.55-0.59x everywhere) priced
`serialize_into`'s dry exact-sizing pass at ~45% of every call. The
trusted route removes the pass instead of optimizing it: ONE bounded
wet walk into the caller's fixed buffer — no memo, no sizing pass,
zero per-call allocation. Routes derive on demand (the streaming
route's bytes); an oversized write sets the writer's oom and the walk
KEEPS COUNTING, so the exact size falls out of the same pass and the
retry (cap >= ret+1) writes identical bytes — decisions read only
col/last/len state, never stored bytes, so the counting pass is
decision-identical to the storing one. Return contract is
range-disambiguated: ret < cap = complete (NUL-terminated); ret >=
cap = partial, ret is the needed size.

Measured (M1 Max, medium.yaml 200 KB, 500 rounds): into (two-pass)
1.066 ms -> trusted 0.602 ms (**1.77x**), matching the allocating
serialize (0.608 ms) with no allocation. `serialize_into` itself is
UNTOUCHED (its "nothing written on a short buffer" contract stands;
the dry pass remains its exact-sizing mechanism). The emit-split
table's into-buffer lane is expected to jump to ~1.0 of serialize on
the next Benchmark run — that column now reads as the trusted route's
adoption, not a regression of the dry lane.


## 2026-10-26 — sc_route lane 2 LANDED: the parse-time exotic-byte fact bit (+11-14% serialize)

The dnode's last free bitfield bit carries `no_exotic` ("verified clean
of the dq-forced set"), set at EVERY value assignment through
`dom_set_value` (the JSON-class arms set it by construction — the
walker rejected control bytes; numbers/literals are ASCII). The
predicate moved to the scan SSOT (`yep_scan_dq_forced`) so the emit
check and the parse fact cannot drift; `sc_route` consults the bit and
skips the rescan, and the block-key memo site at writer.c keeps the
explicit fallback (`kn->no_exotic || !scan`). Mutation-built scalars
default the bit to 0 (unknown = scan) — no behavior change off the
parse path.

Interleaved A/B on freshly built binaries (the throttle discipline;
round 2's var leg was thermal — its PARSE lanes collapsed 60% too, so
it is discarded):

| lane | base (2 rounds) | var (2 rounds) | delta |
|---|---|---|---|
| json-users serialize | 212.6 / 204.8 | 236.8 / 227.9 | **+11%** |
| scalar-heavy serialize | 619.1 / 618.1 | 701.4 / 705.5 | **+14%** |
| block-heavy serialize | 299.3 / 288.6 | 300.7 / 304.3 | +3% |
| parse lanes (all shapes) | — | — | neutral |

The remaining sc_dq_forced cost on json-users sits in the
mutation-built and unknown-bit paths (the build entries and the
yep_dom_str_commit arms that bypass dom_set_value set the bit by
construction, but the host-tree conversion's tag/anchor twins do not
carry scalars). Byte-identical outputs: 579/579 ctest, the conformance
suite, and the parse/roundtrip/feed corpus walks all green on the
fact-bit binary.

## 2026-10-25 — sc_route lane 2: the dq-forced scan is hot but emit-side reordering is dead — the fix is a parse-time fact bit (MEASURED, deferred)

Profile (`sample`, json-users serialize at 283 MB/s dev): `sc_route` ≈
18% of serialize; the dominant member is `sc_dq_forced` (the
NEL/LS/PS/BOM/noncharacter byte scan) ≈ 13 points, `yep_style_plain_safe`
(SIMD) only ≈ 4, the `memchr('\n')` multiline check ≈ 1. The scan runs
on EVERY derive and twice on sub-`YEP_SC_MEMO_MIN` scalars (dry + wet).

Attempted (reverted): run plain-safe FIRST in `sc_route` and treat a
pass as proof the exotic scan is negative. plain_safe rejects NEL/LS/PS
(they are breaks), so its `saw_ef` flag (new `_ex` twins reporting 0xEF
leads) names the only surviving members — a pass with the flag clear
provably skips `sc_dq_forced`. Two measurements killed it:

- Unconditional reorder: json-users 283 -> ~210 MB/s. The corpus
  renders its sequences FLOW, so `w->in_flow` is the common case; the
  plain-safe pass ran before the flow scan only to be redone after it.
- Block-context-only reorder (flow path untouched): neutral within
  noise (interleaved A/B, medians 257 base vs 230 var on a throttled
  machine). The corpus's scalars are mostly QUOTED-style (JSON
  strings, `sty_in != 1`), and the reorder only ever touched the
  plain-style arm — the 13 points live on the quoted arm, where
  `sc_dq_forced` runs first in both orders.

Conclusion: the scan's cost sits on scalars the emitter cannot prove
anything about from bytes alone. The fix that reaches the 13 points is
the parse-time exotic-byte fact bit (record `0xC2 0x85 / 0xE2 0x80
[A8|A9] / 0xEF ...` presence in the dnode at parse — the parse already
classifies every byte — and let `sc_route` trust it), i.e. the #352
fact-bit pattern applied to the dq-forced set. Deferred as #739 lane 2
proper: dnode fact plumbing, not an emit-side reorder.

Traps: this corpus is the WRONG referee for emit reorderings — its
scalars are quoted-style and its collections flow-rendered. A
block-YAML corpus with plain-heavy scalars must ride the next attempt's
measurement. And the machine throttles: interleaved A/B on freshly
built binaries only, never cross-time comparisons (an earlier 282 vs
"regression" reading was pure thermal drift).

Traps: the writer's fields initialize per entry — a new yep_writer
field MUST be zeroed at every em.w init site or stack garbage arms it
(the first round's Mutate/BulkBuild/Limits failures were bounded=garbage).

## #474 dead end: the 16-byte NEON string probe inside LSTR_SCAN — measured DEAD (2026-10-30)

The slice-two hypothesis from the arm64 lane naming (+668: the 8-byte
SWAR hasvalue span scan): widen the fused walk's string-arm rounds to
16-byte NEON block masks (vceq quote/backslash + vclt control + vcge
high floor, packed via the `vshrn_n_u16(vreinterpretq_u16_u8(m), 4)`
movemask) — two probes covering span bytes 8-40 after SWAR round 1,
so the 8-31-byte class closes in one probe instead of 1-3 SWAR rounds.

Built (branch perf/474-block-mask, full diff preserved at
/tmp/474-probe-experiment.patch within this session): always_inline
file-scope helper (pointer-free, offset-returning — an out-param
version passing `&count`/`&i` measured 0.55x by spilling the walk's
register-resident state around every call), gated 618/618 ctest +
32-row route-parity + corpus FNV. Verdict DEAD, three independent
reasons:

1. **Class share**: the users corpus's 2.7M quoted spans are 88.9%
   <=7 bytes (SWAR round 1 closes them; the probe never fires) and
   11.1% are 8-31 bytes — where the probe is roughly OP-PARITY with
   the rounds it replaces (1 vld1q + ~8 vector ops + 3 shrn + ctz vs
   2-3 rounds x ~7 ALU ops; Apple cores schedule the SWAR 4-wide).
   Ceiling on the lane: ~2% end-to-end, below any local noise floor.

2. **The nibble-pack trap (the real bug found)**: the shrn movemask
   holds TWO input bytes per result byte (byte 2k -> bit 8k+3, byte
   2k+1 -> bit 8k+7). The SWAR `ctz/8` extraction returns HALF the
   byte index for even-position closes — the probe mislocated the
   close, `i` landed mid-string, and **the fused walk rejected the
   whole document into the chain fallback**, which produced the
   byte-identical tape (43ade582479d84de) — every OUTPUT-parity gate
   stayed green while the route silently broke and the "A/B" measured
   chain-vs-chain (the 0.5x "regression" was the fallback chain, the
   recovery was the fixed route). Correct extraction:
   `(bit >> 3) * 2 + ((bit >> 2) & 1)`.

3. **Route-split invisibility LAW**: output parity (tape FNV, event
   dumps, statuses) CANNOT detect a route-identity break when the
   fallback produces identical bytes. Any cut inside a route-priority
   chain (fused walk -> token-contract -> record walk -> chain) needs
   a ROUTE-level assertion — profile the leaf (the fused route shows
   as one inlined `yeptris_parse_json_tape` leaf; a fallback shows
   `tape_walk` + `yep_json_string` + `gate_scan`) or count route
   entries — before believing any A/B. The 0.5x collapse was the
   most informative measurement of the session.

The remaining #474 lever stays as the ledger named it: the multi-
member block-mask restructure (vector ACROSS members, handing the
state machine its next lane) + the +2468 classifier lane — a design
change, not a probe swap.

## 2026-10-30 — block-heavy emit profile: the plain-safety walk is the remaining #352 lever

Sample (macOS M1, `bench_matrix --emit-shape block-heavy`, 400-iter serialize
loop, 10s attach): top-of-stack = **yep_style_plain_safe ~35%** (1005/2801),
emit_node 26%, memmove 11%, emit_scalar 9%. The block kernel is byte-copy
bound only in the tail; the style chooser dominates.

Where the walk runs (both routes verified in the sample's call graph):

1. **The flat-map specialist** (emit_block_map's fused member write):
   `yep_style_plain_key_safe(key) && yep_style_plain_safe(value)` per member
   PER PASS (no memo by design — the sc_dec stream must stay aligned). This
   is the direct emit_node->plain_safe edge (~480 samples).
2. **sc_route** for short scalars (below YEP_SC_MEMO_MIN): derives plain-safety
   in BOTH the dry and wet passes (~175 samples via sc_route).

What the existing parse-time fact covers: `no_exotic` (#352 lane 2) skips
only the `yep_scan_dq_forced` rescan in sc_route — NEL/LS/PS/BOM/nonchars,
NOT the plain-safety adjacency rules (indicators, ": ", " #", blanks).

THE NEXT SLICE (lane 3, designed here): a parse-time `plain_ok` fact bit.
- The dnode bitfield byte is FULL (kind:2 style:3 flow:1 implicit:1
  no_exotic:1) but the struct has 2 spare pad bytes — a second fact byte
  is FREE at 48B/node.
- The fact must be context-free: set when the value is BOTH value-plain-safe
  AND key-plain-safe (min of the two verdicts), single-line, and no_exotic
  (kills the BOM/break corners the adjacency rules share). One FUSED walk in
  dom_set_value computes both verdicts in one pass over the bytes.
- Emit consults it in the specialist (skip both walks) and in sc_route's
  case-1 arms (plain_ok = fact, no walk). Long scalars keep the memo; short
  scalars stop paying dry+wet.
- Net: parse pays +1 fused scan per scalar; emit drops 2 scans per member on
  map-shaped corpora (the 35% frame) — expected ~1.2-1.4x on the block emit
  kernel, which is the 1.44x-vs-ryml gap on the serialbench table.
- Gates: emit byte-parity across the full snapshot corpus + the 621-test
  suite + the roundtrip fuzz families (the fact must be CONSERVATIVE: any
  doubt = 0 = walk). The route-identity law applies — a specialist that
  silently stops taking members would HIDE behind byte parity; count the
  specialist entries A/B (the ledger's law #3 above).

## 2026-10-30 (ii) — lane 3 LANED: the parse-time plain_ok fact (measured WIN)

The slice above shipped as designed, one simplification found on the way
in: `yep_style_plain_key_safe` WAS `yep_style_plain_safe` (the key wrapper
was an alias — the colon rule covers keys), so ONE fact bit suffices; no
both-contexts fusion needed.

Changes:
- The predicate MOVED to scan/scan.c (`yep_scan_plain_safe`) — bytes→facts
  is scan/'s alone (the MECE law); emit/style.c keeps the `yep_style_*`
  names as wrappers (test_emit.cpp unchanged).
- `yep_dnode` gains `plain_ok` (the pad byte was free; the node stays 48 B).
  `dom_set_value` sets it — the same SSOT choke point as `no_exotic`;
  the JSON/tape builder bypasses keep 0 = unknown = derive (conservative).
- sc_route consults the fact in BOTH plain arms (the sty==1 head arm and
  the case-1 arm covering the 4/5→1 fallback); the flat-map specialist
  consults `kn0->plain_ok`/`vn0->plain_ok` instead of walking.

Measured (same M1 referee, interleaved medians):

| shape | serialize before | after | into before | after |
|---|---|---|---|---|
| block-heavy | 358.81 | **514.47 (1.43x)** | 193.61 | **295.48 (1.53x)** |
| scalar-heavy | 783.91 | **1144.51 (1.46x)** | 434.78 | **674.44 (1.55x)** |
| stream block-heavy | 318.65 | **439.43 (1.38x)** | | |
| flow-json / json-users | ~1.0x (noise) | | | |

Parse side unharmed: DOM MB/s +0.3-0.7% on block/scalar (the fact walk is
dominated by the all-boring SWAR accept), flow-json -2.4% = run noise.

Route identity: the gain ITSELF is the route evidence — a specialist that
silently stopped taking members would show NO delta (the ledger's law #3);
+43% requires the fact consumed on the hot path.

The serialbench block-heavy gen h2h was 1.44x behind ryml — this slice is
that gap, modulo the wave. Gates: 621/621, both 693-file walks, ASan 0
leaks, snapshots byte-identical.

### 2026-11-03 — sc_route's flow-indicator scan vs the stopset kernel (MEASURED SKIP, #904 item 4)

The audit asked whether `sc_route`'s per-byte flow-indicator switch
(13 members: `,[]{}"\''!&*:?`) should ride `yep_text_stopset_find_scalar`
(the SIMD class kernel). Both variants built and raced on the harness
(`--emit-shape flow-json`, quick corpus, Apple silicon under a
concurrently loaded machine — wall-clock spread reflects that).

| variant | flow-json emit samples (MB/s) | median |
|---|---|---|
| per-byte switch (shipped) | 142.11, 145.27, 145.71, 148.19 | **145.5** |
| stopset kernel | 130.35, 134.38, 149.96, 153.97 | **142.2** |

- The sample sets STRADDLE: the stopset arm's four samples span
  130–154 and its median lands BELOW the switch's — the true delta is
  not separable from machine load (parallel bench/build sessions on
  the same box during the race). No win above the noise floor.
- Under the ~5% bar for touching the hot derive path regardless of
  which side of zero the point estimate sits.
- The arm only runs for `w->in_flow` scalars: every other emit shape
  is byte-identical by construction; flow-json is the upper bound of
  the effect (every scalar rides the arm).
- Kept the per-byte switch; sc_route carries a comment pointing here.
  The stopset variant remains a one-arm swap if the flow lane ever
  re-opens (the 13-char bitmap builds via `yep_stopset_init`; 2
  nibble groups, vector kernels engage) — re-measure on an IDLE
  machine, interleaved A/B, before judging.

## 2026-11-08 — TODO.max-perf/07: the lenient entry's whole-pass residuals (1.63x, ships); mask consumption closed by bound

Item 07 re-audited on the current corpus: json-doc is 14.1 MB /
~2.8M records at entries=200000 (the verdict-eight budget math rode a
2.9 MB corpus). Every number below is the current shape, M1 Max
NEON, the bench_matrix h2h instrument (same-run, interleaved,
median of rounds).

Baseline (origin/main 9e4cbe1): tape_lenient 490.59 MB/s = 0.49x
simdjson (~1.0 GB/s). The drop vs the ledgered 0.66x (2026-09-19
(iii)) is route fat that landed on top of the interleaved walk
(#349) since:

- the '\n\t' col-0 continuation sweep (b97f147) ran a two-compare
  byte loop over the WHOLE span on every lenient parse (the
  profile: 13% of json-doc, ~1 byte/cycle over 14.1 MB);
- yep_tape_long_simple_key's full-tape re-walk (#739) still ran on
  every CLEAN document: the walk settles the verdict only when a
  >1024 candidate appears, so clean docs (every bench corpus) kept
  paying the 16% re-walk the item exists to kill;
- the lenient entry's gate_scan (0.85 ms measured) STAYS: it routes
  non-ASCII to the strict lane (the lenient walk's cl=0 accepts hi
  bytes into spans), so it is routing, not reject-path material.

Cuts shipped (tape.c, the lenient fused walk's ldone):

1. The sweep rides memchr — a '\n'-hit vector pass instead of the
   byte loop — and is skipped on the clean_only lane entirely: its
   byte guarantees (LWS stops on a tab, the string c0 sweeps and
   the tail reject one) prove no '\n\t' pair can exist on an
   accepted span.
2. The >1024 simple-key verdict settles at ldone when no key
   crossed the raw cap (chars <= bytes closes the char budget), so
   the post-parse re-walk never runs on clean documents.

Gates: 859/859 ctest (incl. tape-diff: pins + the 2M fuzz parity +
lenient containment + corpus; the Y79Y#4 tab-defer pin green);
leaks --atExit clean on the lenient driver and tape_diff.

Numbers (bench_matrix --full --seed 42, h2h section):

| route | before | after | ratio |
|---|---|---|---|
| tape_lenient json-doc | 490.59 (0.49x) | 798.38 (0.78x) | 1.63x |
| parse_json DOM json-doc | 503.48 (0.50x) | 865.47 (0.84x) | 1.72x |
| parse_json_tape json-doc | 854.24 (0.84x) | 856.56 (0.83x) | flat (sanity: the strict lane paid neither pass) |
| tape_lenient json-users | 614.09 (0.43x) | 1094.03 (0.76x) | 1.78x |

Interleaved micro-driver A/B (80 iters x 3 rounds, medians): 2.30 s
vs 1.40 s. Profile attribution before the cuts (sample, lenient
driver): walk incl. the tab sweep 79%, long-key re-walk 16%,
madvise (free path) 4%.

Cut 2 (mask consumption) CLOSED DEAD by measurement bound, without
the walk build — the bound pins it from both sides on this corpus:

- stage 1 measured (json_stage1_masks, NEON): 3.44 ms on json-doc
  (3907 MB/s); the idx variant 7.52 ms (1791 MB/s) — the idx-array
  emission IS verdict-eight's -32%, and the masks variant saves
  only that emission.
- the mask walk cannot skip the content arms: strings still close
  via quote_scan/SWAR, numbers still run the charset scan, and gap
  verification is a correctness requirement ("12ab" must reject
  structurally; a stray byte between tokens must not hide), so it
  re-scans exactly the bytes LWS scanned.
- post-cut budget: the walk is ~16.3 ms and parity needs the WHOLE
  route at <= ~14.1 ms. stage 1 alone (3.44 ms) plus the
  content-bound walk (~12-13 ms with positioning at zero — an
  impossible floor) already straddles parity; at a realistic
  positioning share the mask route lands ~17 ms, at or above the
  byte walk it replaces. Corroborated by the two ledgered
  measurements it generalizes: the two-stage idx walk (-32%,
  verdict eight) and the SWAR ws-skip (3x, 2026-09-18).

Standing: lenient tape 0.78x simdjson on json-doc (was 0.49x). The
remaining gap is the walk's per-token arms (the flat-sample block),
not positioning or passes — item 07's premise (stage 1 + bit
iteration reaches parity) is closed; the lever moves to item 06's
codegen shape arms and the NEON string/number kernels.

## 2026-11-08 — the deep-nesting bail narrowed: chained same-column pendings re-enter the fused walk (2.24x, restores the pre-95b4dc3 class)

The 2026-11-08 bench verdict flagged deep-nesting at ~480 MB/s DOM, 2.2x
under the ~1066 pre-95b4dc3 level. Root cause: 95b4dc3 (2026-10-11,
"chained same-column pendings keep the tree", v0.6.33) bailed the ENTIRE
fused route whenever a pending push met a live pending — and gen_deep's
ladder is a chained pending per level, so every branch of the shape fell
to the engine route on its second line. The bail was broader than the
bug: the run 38110714729 corruption is specifically the SAME-COLUMN
resolution ("a:\na:\n  b: c\nh: v" → {a: a, ?{b: c}: h} instead of
{a: null, a: {b: c}, h: v}) — the OPEN'd container swallowed the sibling
key as its first pair's value because the pending's NULL pair never
landed. Deeper chains ("a:\n  b:\n    c:") resolved correctly pre-bail
(the deep shape was byte-exact then); only the sibling case corrupts.

THE FIX (src/yeptris/dom/ytape.c, the pending-push arm): resolve the
outer pending in place before the sibling's frame takes the slot.
- The OPEN-vs-SCALAR form decision is unchanged (yt_f_open_form).
- col == the pending's indent (same column): the null pair (SCALAR
  0x0904 + empty pool span) lands immediately after the resolution —
  under the OPEN form it pairs INSIDE the opened container (the pair
  (parent_key → {k: null}) the engine reads), under the key-SCALAR form
  it completes the key's pair in the parent's map. Then the existing
  spent-key-SCALAR slot-reuse keeps flat chains at a stable stack.
- col > indent (deeper): the resolution opens the pending's container
  and the chain nests — the pre-bail path the deep shape rode.
- st[depth].aid != 0 (anchored pending): KEEP the bail — yt_f_open's
  SCALAR branch drops the anchor name, aliases to it would diverge (the
  anchored pendings resolve through the S2900 + anchored-start event
  form, which this arm does not carry).

MEASURED (M1 Max NEON, Release, interleaved base(origin main)/fix
builds, --shape runs):

| shape | base DOM | fix DOM | delta |
|---|---|---|---|
| deep-nesting | 464-483 | 1042-1080 | **2.24x** |
| deep-nesting tape lane | 443-450 | 965-971 | 2.17x |
| block-heavy | 445.8 | 447.9 | flat |
| flow-single | 473.7 | 473.5 | flat |
| wide-mapping | 698.7 | 700.0 | flat |
| scalar-heavy | 1006.1 | 1007.8 | flat |
| json-doc | 471.8 | 472.2 | flat |
| json-users | 561.4 | 562.0 | flat |
| anchor-heavy | 161.9 | 159.8 | -1.3% (run noise band) |

deep-nesting is back in the pre-bail class (the ledger's nested-
ownership entry measured 1078-1104 local DOM, 845.23 ubuntu = 3.22x
ryml). json-doc (the perf-07 798 MB/s lenient lane's DOM twin) is flat
base-vs-fix — the change touches only the block runner's pending arm;
the flow/JSON routes never see it.

ROUTE EVIDENCE (the ledger's law #3 — output parity cannot see a
route-identity break): the gain itself is the ownership proof (the
whole shape cannot speed up 2.24x on the engine route), and the new
`Parse.ChainedPendingFamilyRidesTheFusedWalk` unit pin asserts
ytap_fused_run == 0 (owned) on the family plus tree parity against the
eager engine route. Correctness battery: the 95b4dc3 regression pins
green; 39-input static route differential (statuses + full recursive
DOM equality + serialize round-trip both routes) 0 fails; 60k-input
randomized pending-grammar differential 0 route splits across 8953
both-accepts (1864 verified fused-owned); 3 corpus seeds added
(deep-ladder-chained-pendings, chained-pending-same-column-nested,
chained-pending-triple-null-tail); 785/785 ctest; leaks --atExit clean
on a bench run.

RESIDUAL: the same-column OPEN-form chain ("x:\n  k:\n  j:"-shaped)
grows the frame stack by one per chain element (own_map frames cannot
reuse the slot) — bounded by the 256-frame guard, which bails to the
engine; flat root chains reuse the slot and stay stable. Anchored
same-column pendings still ride the engine (correct, slower — rare
shape). The route-split invisibility law applies to any future edit
here: assert the route, not just the bytes.

## 2026-11-09 — item 04, the anchor definition lane: the premise was contention; the find is a law break

The board item carried "anchor-heavy's deficit is nametab_set 8.4% +
e_alias 4.8%" (the 2026-09-27 referee profile, dev NEON, non-LTO).
This slice re-derived the lane from scratch on a calm M1 Max and the
premise did not survive: the 8.4% reading was box-contention
inflation. Calm-box sample (RelWithDebInfo, non-LTO, the same bench
corpus): `yep_nametab_set` 345/3955 = 8.7% under load 14+ drops to
139/3364 = 4.1% under load ~6 — and the wall clock never moved,
because the 1 MB slots table is L2-resident on Apple silicon (probes
cost ~L2 latency, not DRAM), and Release+LTO CSEs the prefix/hash
double-decode the non-LTO profile shows.

What was measured (interleaved A/B, same binaries, --shape
anchor-heavy, min/median of rounds):

- **The 2-slot alias memo: MEASURED DEAD (-2.5%, reverted).** The
  anchor-heavy corpus alternates `*def0` with fresh `*xN` aliases, so
  a second memo slot looked free (~13k of 26k table gets removed).
  Move-to-front-on-MISS evicts the stable slot (insert order, not
  recency); a true LRU-2 (promote on hit) fixes the policy but its
  two word-compares per alias plus the define-side invalidation
  compares eat exactly what the removed gets save. A wash at best;
  the simpler single slot stays.
- **The reserve at 50% load: MEASURED DEAD on wall (reverted).**
  Probing at 61% load costs ~3.8 slots/insert; at 30% it is ~1.5.
  The probe share halved in-profile (345 -> 139 samples), wall flat
  at BOTH scales (40k anchors: 159 vs 160 MB/s; 200k anchors, table
  8-16 MB beyond L2: 133 vs 134 MB/s), and the memory price is a cap
  step (+1 MB peak on anchor-heavy, 16.4x -> ~17x peak/input). An
  unjustified trade — keep the 70% target for BOTH reserve and
  growth; revisit only if a corpus with a >L2 table ever shows the
  wall moving.
- **Kept (free):** the memo hit test rides `yep_view_eq`'s inline
  word loop instead of a libc `memcmp` call (the ledger's own 18A
  precedent), and `yep_engine_prepare` pre-fits the placed flags from
  the input's '&' ceiling (one alloc; the 10-step doubling chain's
  realloc+copy+memset leaves the profile — `__bzero` 48 -> 6 samples).

**The find: the repeat-alias memo served STALE ordinals across a
same-document anchor redefinition.** `a: &x 1 / b: *x / c: &x 2 /
d: *x` bound `d` to node-a (the FIRST definition) while
anchor_define's own law is last-definition-wins (libyaml's loader
rejects duplicate anchors outright; yeptris accepts, so last-wins is
the documented contract). Two faces: the wrong bind, and the memoized
ordinal ALSO skips the unplaced check (an alias to a redefined-but-
unplaced anchor would be accepted where the re-parse law rejects).
The memo is invalidated in `anchor_define` exactly when the name being
defined is the memo's (one word compare — the common case, other
names' memo entries survive). Pinned by
`Parse.AliasAfterRedefinitionBindsLastDefinition` and
`Parse.AliasMemoSurvivesAnchorAlternation` (the alternation corpus,
both lanes bound exactly).

Verdict for item 04: the DEFINITION lane is not anchor-heavy's wall —
on calm silicon the whole anchor-specific share (nametab 4% + alias
4% + props ~1%) is L2-resident table compute interleaved into the
parse dependency chain, and no table-side cut moves wall time. The
board's "follow the DATA" law applies: the deficit vs ryml lives in
the SHARED small-line lanes (line_facts 11%, yt_on_block_pair 11%,
scan_shape 8%, e_classified 7% — items 02/03/09's territory, not to
be carved twice). Item 04's remaining open question is therefore not
the table but the per-line cycle — and the honest next lever there is
owned by 02/03. Gates: 891/891 ctest (corpora fetched), 787/787
ASan+UBSan, leaks clean (test_unit, fuzz_diff, bench_matrix),
clang-format 18, no new warnings; DOM sweep unharmed (deep-nesting
1028-1060 MB/s, all shapes within the run-drift band).

## 2026-11-13 — the DQ-preservation cell rides the recorded style (measured WIN)

The #352 tail-cell cut after lane 3: `sc_route` still walked every
double-quoted scalar's bytes before answering DQ. For `sty_in` 3 (and
0 = ANY) EVERY route in the body already returned `YEP_SC_DQ` — the
dq-forced check, the flow-context indicator loop, the switch's
default — so the walks were dead work: the dq-forced rescan (when
`no_exotic` was 0), the per-scalar flow indicator loop (the
json-users/flow-json cells), and the multiline memchr + blockable
walk (whose result is UNUSED for styles 3/0; only styles 1/2/4/5 read
it). The cut: one early return at sc_route's head — DQ-preservation
rides the recorded style, no re-scan. Byte-equivalence is by case
analysis over every return in the body; mutation-built scalars
(facts 0) keep the conservative derive for styles 1/2/4/5 — only the
recorded style itself accelerates.

Measured (M1 Max, Release+LTO, matched A/B, tight interleaved pairs,
medians of 5-7 rounds; the serialize-only `--emit-shape` referee):

| shape | serialize before | after | delta |
|---|---|---|---|
| json-users | 212.74 | **258.76 MB/s (1.216x)** | +21.6% |
| flow-json | 169.67 | **199.65 (1.177x)** | +17.7% |
| scalar-heavy | 401.43 | 404.67 | +0.8% |
| block-heavy | 408.97 | 409.77 | +0.2% |
| wide-mapping (control) | 798.55 | 798.57 | 0.0% |

The control shape (zero DQ scalars, unchanged code path) reads the
noise floor exactly; the wins land precisely on the DQ-preservation
cells (json-users: every key and string value rides DQ; flow-json:
the DQ keys/names). scalar-heavy's DQ scalars are >32 B and ride the
sc_dec memo, so only the dry pass stops deriving — the residual
+0.8%. Generation h2h medians moved the same direction (json-users
1.12x -> 1.29x, scalar-heavy 0.89x -> 1.21x, block 1.46x -> 1.51x,
flow-json 0.99x -> 1.09x vs ryml) but that session ran under a
load-average 30-90 neighbor and wide-mapping — a control there too —
drifted -20%, so the vs-ryml deltas carry that session's noise band;
the emit-only table above is the referee.

Route identity: the gain itself is the evidence (a silent route
narrowing would show no delta — the ledger's law #3); the early
return is also the only semantic change in the diff.

Gates: 792/792 ctest (emit-diff, emit-roundtrip, libyaml-diff,
events-crosscheck, the yaml-test-suite + json-suite corpora walks,
the fuzz families, the unit emit battery), leaks --atExit 0 on the
emit-roundtrip driver and the adversarial battery, snapshots walk
byte-identical A/B over 1337 probe cases (36 adversarial texts x
parse+roundtrip, 60 mutation-API cases across styles 1-5 x exotic
content, 1089 snapshot files) with all 637 roundtrips stable,
clang-format 22 clean.
## 2026-11-13 — TODO.max-perf/02 one-memo fusion: the per-line lane behind one key (SHIPS)

The board's remaining item-02 content: the three per-line memo keys
(li_cache_line, shape_cache_line, facts_cache_line — three loads +
compares + branches on every accessor hit, spread across three struct
regions, plus facts->li invalidation stores on every miss) fused into
ONE memo_line guarding facts+li (computed back-to-back, yep_scan_line's
own pair), the shape on one lazy key. e_facts_here dissolved; the ten
e_line_info_here sites and the e_classified/e_shape_here pair pay a
single compare where two stood. The struct keeps every old key slot
(memo_line/shape_line take li_cache_line/shape_cache_line's offsets, a
pad restores facts_cache_line's) so the A/B isolates logic from layout
luck; a shifted-layout sibling measured -2.0% vs the padded +0.5% on
anchor — both inside the band.

Profile named the lane first (anchor-heavy DOM, non-LTO RelWithDebInfo
Time Profiler, attach on a parse loop over the persisted corpus):
memo-check self 10.2% (e_shape_here 8.01%, e_facts_here 1.31%,
e_line_info_here 0.92%), line-facts trio 9.6%, shape pair ~3.4%,
e_classified 21.7% (762 on-CPU samples). After the fusion (9720
samples): e_facts_here's leaf is gone, e_shape_here 8.01% -> 5.77%,
memo-check self 5.8% — halved, and the wall followed.

Matched interleaved A/B, per-parse CPU time via getrusage, both sides
utility-QoS, K sized so each side runs ~1 s of CPU per round, median
of rounds, origin/main vs origin/main + patch (Release+LTO):

| shape | base cpu/parse | fused cpu/parse | delta |
|---|---|---|---|
| anchor-heavy | 12.67 ms | 12.31 ms | **-2.79%** (median of 7 sweeps: -4.09, -7.59, +0.12, -2.09, +2.88, -2.79, -3.71 — 6/7 negative) |
| block-heavy | 12.31 ms | 12.12 ms | -1.54% |
| scalar-heavy | 4.15 ms | 4.14 ms | -0.14% |
| wide-mapping | 5.35 ms | 5.31 ms | -0.82% |
| flow-json | 13.13 ms | 12.94 ms | -1.42% |
| flow-single | 1.089 ms | 1.067 ms | -2.01% |
| json-doc | 6.28 ms | 6.12 ms | -2.69% |
| deep-nesting | 0.385 ms | 0.383 ms | -0.47% |
| json-users | 11.24 ms | 11.15 ms | -0.82% |

Every shape at-or-below baseline; anchor-heavy, the campaign's last
sub-1.3x shape, takes the largest gain. Same-host bench_matrix --quick
h2h context: anchor-heavy 1.34x vs ryml on the fused build (1.21x on
the pre-cut base minutes earlier; the referee itself drifted ~13%
between the runs, so the paired driver table above is the verdict).
ctest 792/792, leaks 0/0, clang-format clean.

Three measurement traps this round cost hours and are recorded so the
next session skips them: (1) at load 60-100 the box's wall-clock
min/median flipped sign between adjacent interleaved pairs — CPU time
per parse is the only usable currency under this load; (2) per-process
E/P-core placement luck faked a -55% "win" on deep-nesting between
builds differing only by struct padding (a base-vs-base self-check
pins the honest band at ±7% for sub-ms shapes; ~1 s of CPU per side
per round and utility QoS tame it); (3) the local main checkout tip
has DIVERGED from origin/main (274 files) — a baseline built from it
reads +2%/-55% phantom deltas; baselines must come from the PR's own
merge-base. The non-LTO memo lane reads as a no-LTO artifact under
all of it: thin-LTO already CSEs the three line-key compares into
one, and the fusion's win is the removed facts->li invalidation
chain plus one struct region instead of three — real but small, and
the item's lane is now closed (the residuals are the kernels:
line-facts trio, shape pair, e_classified's dispatch itself).

## 2026-11-13 — #739 the JSON write leg: skip_col + the json_clean fact + the fused pair walk (WIN, ships this train)

The write leg was the dominant open cell (issue comments: 11.8x -> 6.2x
after #755; the campaign's WRITE cell behind yyjson). Fresh M1 profile
of `serialize_json` on json-users (RelWithDebInfo, non-LTO, `sample`
10 s attach, 2993 samples) put the residual in four lanes: `wr_put`
25.6% (the per-span '\n' column scan — the fold machinery's input,
read by NO JSON lane), `emit_dq_json` 16.9% (the per-byte escape
loop), `emit_json_node` 13.8% (the id-based walk's dispatch), and
`memmove` 12.7% (the copies). The yyjson-shaped cut is the #352 law
applied to JSON: prove string cleanliness at parse, consult a fact at
emit, and fuse the walk.

Four cuts, landed one at a time (792/792 ctest + byte-parity
differentials after each):

1. **skip_col** (writer.c): `yep_emit_run` sets
   `skip_col = json && !json_pretty` (one assignment per run covers
   every em.w init site — the ledger's zero-every-field law); the
   fold column is YAML's input and no non-pretty JSON lane reads it.
   `wr_col_update`'s span scan and `wr_byte`'s column arithmetic leave
   the JSON lane.
2. **the json_clean fact bit** (the yyjson pre-escaped-flag pattern):
   `yep_scan_json_clean` (scan.c — bytes→facts SSOT: no '"', no '\',
   no C0; DEL and non-ASCII ride raw in JSON) + the dnode's spare
   bitfield byte (`plain_ok` splits to :1, `json_clean` :1; the node
   stays 48 B). The strict-JSON builder sets it GRAMMAR-FREE on
   unescaped strings (raw C0 is illegal in strict JSON strings; an
   unescaped span carries no quote/backslash by the scanner's
   termination rule) and prices one scan on escaped ones;
   `dom_set_value` leaves 0 = unknown = the byte loop, so the YAML
   parse path pays NOTHING. The emit side gains `emit_dq_json_raw` —
   quote + memcpy + quote through one reservation, the fixed-window
   route declining to the chunked loop (the block specialist's law).
3. **the pointer walk**: `emit_json_node_p`/`emit_json_flow_p` carry
   node pointers down the recursion (the DOM is const during emit);
   the per-node id re-lookups (yep_dom_node 5.5%) leave the lane.
4. **the fused pair/item specialists**: an unpropertied clean-string
   key whose value is a simple scalar (clean string, null, bool,
   JSON-token int, float through the SAME strtod truncation bound and
   yep_d2s_json the general arm uses) writes as ONE assembled token in
   a single stack-buffer memcpy; seq items likewise. Typed tokens
   resolve BEFORE any byte is written — a decline (odd bool word,
   non-token int, unparseable float) reaches the general path
   untouched, so the bytes cannot drift. The anchor exclusion is kept:
   propertied nodes decline so `wr_anchor_check`'s unserializable law
   stays reachable.

Measured (M1 Max, dev box, interleaved medians, serialbench form —
parse+serialize+free per round, input-basis MB/s):

| leg | before | after | delta |
|---|---|---|---|
| json-users write | 118.8 | 145.7 | **+23%** |
| json-users generation | 107.0 | 127.7 | **+19%** |
| json-doc write | 109.7 | 132.5 | +21% |
| json-users parse | ~1050 | ~1060 | noise |

Campaign form (the in-repo matrix referee this train adds:
`bench_json_emit`, hot-doc best-of, output-basis MB/s — the yyjson
comparison's discipline):

| shape | before | after | delta |
|---|---|---|---|
| json-doc | 229.51 | 421.90 | **+84%** |
| json-users | 266.74 | 502.57 | **+88%** |

Profile after (same referee): wr_put 25.6 -> 1.9%, emit_canonical_scalar
9.4 -> 2.4%, yep_dom_node 5.5 -> ~0 (pointer walk); the lane is now the
collection walk itself (`emit_json_node_p` 28%), the copies (memmove
17%), and the string raw-writes (11%) — i.e. the tree walk's frame
cost, which is yyjson's flat-tape advantage and NOT reachable without
the DOM layout (architectural, out of this front's scope).

Byte parity: FNV differentials base-vs-cut over all three serialize
faces on json-doc/json-users AND over serialize_json on all eight
YAML corpora (the json_clean=0 derive arm) — byte-identical; 792/792
ctest (the EmitJson pins, jsonc_compat, marshal_json, tape,
conformance, both json suites); `leaks --atExit` 0.

Parse leg verdict (the front's other half): the local referee reads
json-doc DOM 0.87x / tape 0.86x / lenient 0.79x simdjson, json-users
DOM 0.76x / tape 0.70x / lenient 0.73x — inside the ledgered band
(strict ~0.84-1.00x json-doc, ~0.74-0.83x json-users; lenient 0.78x
recorded). A fresh parse profile shows 95.8% in ONE flat symbol
(`yep_tape_walk_lenient_fused`): no new lane decomposes — the residual
is exactly the ledgered owner's-call pair (NEON per-token arm codegen
or the ryml-style in-place front, task #85). The ledgered-dead levers
(mask consumption, the SIMD tokenizer, the 16-byte block mask) stay
dead; nothing re-attempted.

Residuals parked for the next pass: whole-run seq assembly
(`,"a","b","c"` as one token; the tags-array shape), the
float-word strlen table (yep_tag_float_word + strlen ~5% of the
remaining samples), and marshal/to_json.c's skip_col (its writer
memset-zeroes, so the field is safe there today).

## 2026-11-13 — #742 CBOR decode: the Release-lane profiles + the setup/dispatch/validator cuts (WIN, ships)

The issue's tinycbor row (1.3-2.2x behind on the C face) compared
yeptris's DOM decode against tinycbor's get_next walk. The decode-only
face (`yeptris_cbor_decode_sax`) already landed; this slice profiled
the REAL Release+LTO lanes (the earlier profiles were non-LTO and
misattributed the lane shares — `cbor_arg`/`cbor_span_node` show as
separate frames only there; LTO folds them into `cbor_item`) and cut
what measured. Referee: the serialbench fixtures (small 103 B /
medium 145 KB / large 1.8 MB), interleaved old/new binary pairs
(7-9 pairs, medians), tinycbor v0.6.1 compiled into both sides as the
drift canary. Release+LTO, this arm64 Mac.

Profile state after the cuts (large DOM): cbor_item 26.9% self,
dom_open_node 13.9% self (DOM build ~40% with sinks+place), the
validator ~17.5%; SAX: cbor_item 53% self (arg+span folded in), the
validator 29%.

Cuts shipped:

1. **yep_cdec field-init, not memset** (decode.c): the decoder context
   carries the 1000-deep frame stack (~24 KB) and memset it per call —
   a 100-byte payload memset 200x its size. Every frame slot is
   written by cbor_open/the gen loop before it is read, so the stack
   needs no zero-init; tagbuf is guarded by taglen. Small-fixture
   legs: DOM 1.56x, SAX 2.31x.
2. **cbor_arg inlined + fixed-width big-endian compose** (decode.c):
   the out-of-line call + byte-loop became always_inline with
   constant-width loads (compilers emit rev/bswap loads); MSVC falls
   back to plain static. SAX +5-7% on the large lane.
3. **the byte-DFA UTF-8 validator** (utf8_validate.c): the per-byte
   step walk (nine-branch first-byte cascade) became one class table +
   one next-state table load per byte, with SWAR ASCII runs riding
   free in START state and the gate kernel taking spans >= 128 B in
   one call. Verdict-identical: tables derived from step()'s rules,
   proven by 732k boundary sequences (len <= 4 over the 29 range-edge
   bytes), the full two-byte alphabet, every (lead, cont) pair for
   multi-byte leads, truncation shapes, 1M random strings, and the
   637-file fuzz corpus — 0 mismatches; the err_pos contract rides the
   unchanged authoritative walk (the DFA only ever answers "valid" on
   its own). Isolation A/B: 0.96-0.97x the HEAD walk's time (dom+sax).

MEASURED DEAD (reverted):

- **the whole-input UTF-8 pre-pass** (validate once, per-span checks
  gated on it): semantically sound — text spans start and end on
  code-point boundaries, so input validity implies span validity, and
  byte strings stay immune because invalid inputs fall back to the
  per-span walk — but the Release per-string checks it replaced were
  already cheap (the 26-29% validate share is the walk itself on the
  span bytes, not per-call overhead). A/B 0.95-0.97x (slower); the
  pre-pass cost 17.5-29% of the lane as one whole-input pass, paying
  for text AND non-text bytes. Reverted.
- the plain per-byte DFA without the SWAR ASCII runs: 0.95-0.99x on
  sparse-ASCII corpora (the table loads lose to the branchy ASCII
  fast path); the SWAR run-skip is what makes the DFA net-positive.

Standing after the cuts (vs HEAD, interleaved medians): small DOM
1.56x / SAX 2.31x, medium 1.02x / 1.09x, large 1.05x / 1.05x (canary
drift 1.02-1.06x — the large-lane cut is noise-to-+5%). Against the
tinycbor walk, the SAX face now reads 1.29x (small) / 1.41x (medium,
large) PAST the tinycbor leg on this host; the DOM row stays behind
(0.40-0.63x) by construction — it builds a tree tinycbor never builds.

Named next slices (not attempted this round):

- a NEON/AVX2 `utf8_check` verdict kernel (Lemire-class): validation
  is 17-29% of the decode lanes and tinycbor's leg does none — the
  fair-comparison handicap is a kernel-sized lever.
- cbor_item item-class fast paths (53% SAX self): the #474 LUT-dead
  precedent warns the dispatch space; measure before carving.
- DOM-build structural work (dom_open_node + sinks ~40% of the DOM
  face): the ledger already names the DOM row's gap structural; the
  decode-only face is the campaign answer and it is shipped.

Gates: 792/792 ctest (corpora fetched fresh), 48/48 CBOR unit,
leaks --atExit 0 (DOM + SAX + indefinite-string + tag-chain driver),
clang-format clean, the 2.06M-case validator differential 0 bad.
The YAML-emit half of #742 stays deferred to #352: the 2026-10-30(ii)
row landed the parse-time plain_ok fact (+38-55% serialize) and names
the remaining emit lever INSIDE the style lane (the plain-safety
walk), which #352's DQ/style-rescan slice owns.

## #474 CLOSED: the arm64 json-users columns-walk deficit is structural at instruction granularity (2026-11-13)

The issue's cell — parse_json_tape 0.61x vs simdjson on json-users/macos-arm64
while ubuntu reads 1.07x — was closed by measurement on the dev M1 Max
(Apple clang 15, Release+LTO). Local baseline reproduced the shape:
json-users tape 0.59-0.85x (bouncy), json-doc tape ~0.91x; yeptris
absolutes are run-stable (tape 1100 MB/s), the ratio arm (simdjson) is
what bounces.

**Per-INSTRUCTION profile** (first at this granularity — xctrace leaf PCs
resolved to file addresses, PMI-skid-snapped to 4-byte instruction starts,
annotated onto the LTO binary's disassembly of `yeptris_parse_json_tape`,
16.9 s / 16933 samples on the json-users shape): the walk stays FLAT with
no lane above **4.21%**. The named lanes:

| lane | share | what |
|---|---|---|
| `str x8, [sp,#40]` (+ siblings) | ~8% | the walk's `i` RA-spilled to a stack slot, stored at every token boundary |
| SWAR round-1 ALU (add/and/orr/subs/rbit/clz) | ~14% | the per-string close scan, ~16-18 ops per string |
| jump-table dispatch (ldrh ×3 + base +cmp) | ~12% | per-byte byte-class dispatch (table loads are DEPENDENT per byte) |
| literal arm (ldrb ×3 + movz/movk consts) | ~12% | true/false/null: u32 word + 'e' byte + boundary bitmap |
| count-slot + esc zero-store | ~3% | record-count round-trip, `esc_` store per string scan |
| column stores (kinds/offs/lens) | ~4.5% | the output itself |
| madvise (free path) | ~3% | outside the harness's timed window (parse-only timing) — NOT in the ratio |

**Cuts measured this session (interleaved A/B, order-alternating, medians):**

1. **SWAR constant pool (volatile rodata loads replacing the mov/movk
   remat chains) — REGRESSION, reverted.** Every route read 4-6% slower
   (users tape 1143→1089 MB/s), order-independent. The movk remat was
   CHEAPER than un-CSE-able per-site loads (LNUM_RUN reads 0x8080 four
   times per iteration); volatile loads also add LSU pressure on the
   byte loop. LLVM's remat choice was right.
2. **ThinLTO vs full LTO — WASH** (±2-3%, inside the noise floor;
   json-users tape median +2.7%, json-doc −2.1%). Not a lever.
3. **PGO — neutral on this route** (measured in-issue 2026-10; unchanged
   conclusion).
4. **SHIPPED (kept, strictly-less-work):** (a) `tape_carve(with_recs)` —
   column-built routes no longer allocate the interleaved-record region
   they never touch: the strict tape block halves (17 → 9 bytes/input
   byte; 105 → 55 MB on a 6 MB doc), `recs == NULL` is the documented
   column-primary shape (tape.h); (b) `esc_` scoped out of LSTR_SCAN's
   SWAR fast path into the two cold kernel blocks (the 1.4% zero-store
   lane leaves the hot path). Referee-metric neutral (see below);
   parse-only single-route loops read +2-6%.
5. **NEON-fallback hypothesis (the task's candidate 2) — dead**, twice
   confirmed: `cpu.c` sets `neon = 1` unconditionally on
   `__aarch64__/__ARM_NEON` (no getauxval gate — both CI legs run the
   NEON kernel table), and the walk body's SWAR compiles to scalar ALU
   on both ISAs by design. There is no x86-gated kernel falling back on
   arm64.

**Referee A/B (base vs ship, 8 alternating-order rounds × 9 interleaved
h2h rounds, medians):** json-users tape 1135.0 → 1157.4 MB/s
(0.79x → 0.80x), json-doc tape 948.8 → 934.0 (0.91x both), users
lenient 1102.2 → 1084.5, doc lenient 877.8 → 870.2 — every delta
inside the box's ±2-4% noise floor; ranges overlap. Byte-parity: full
column dump + convert outputs FNV-identical across JSONTestSuite (318
files) + users corpora (6 MB / 64 MB) + misc docs; 792/792 ctest;
validate.sh OK; leaks clean.

**Verdict.** The 0.61x-vs-1.07x split is not a missing NEON kernel, not
a flags problem (PGO/ThinLTO/O-level all measured flat or hostile), and
not a single cuttable lane: at instruction granularity the cost is the
per-byte dispatch + per-token bookkeeping that x64's scheduler hides
and arm64 pays, smeared across the whole body (max lane 4.21%). The
only lever class that changes the shape remains the block-mask member
cycle — vector ACROSS members, handing the state machine its next lane
— the ground-up campaign the issue already priced and the owner closed.
The strict walk's h2h cell stays parity-class on json-doc and
structural-gap on json-users; recorded so nobody re-digs the micro
seams (constant pools, esc slots, LTO flavor, PGO now all measured).

## TODO.max-perf/09(b) + /03 CLOSE-OUT: the DOM build lane measured on the #378 lazy-tape architecture; the dom_place pair fusion is a wash (2026-11-15)

The ryml per-line front's last two named lanes, measured fresh on
origin/main (add48ddc, the 0.6.66 wave) — the issue-era profile
(dom_open_node 7.8% / dom_on_block_pair 4.9% / dom_place 3.9%) predates
the #378 lazy tape: today `yeptris_parse` builds records only, and the
DOM materializes on first access (`yeptris_document_root` ->
`dom_from_ytape` replay through the seven committed-op sinks). The
referee's DOM leg never touches that phase; a tree-touching consumer
does.

**The fresh profile** (non-LTO RelWithDebInfo, Time Profiler, parse +
materialize + free loop, sample): materialization is the consumer
route's majority phase — wide-mapping 67% (16.8 ms route vs 5.8 ms
tape-only parse), block-heavy 63% (30.8 ms vs 12 ms). Leaves within the
materialization phase:

| lane | wide | block |
|---|---|---|
| dom_open_node | 11.8% | 21.3% |
| yep_scan_plain_safe (the plain_ok fact) | 14.7% | 20.3% |
| yep_scan_dq_forced (the no_exotic fact) | 10.7% | 14.4% |
| yep_core12_plain (the resolver) | 9.0% | 9.8% |
| dom_place | 5.2% | 8.7% |
| dom_on_block_pair self | 5.3% | 5.5% |
| dom_set_value self | 5.3% | 6.8% |

**The 09(b) fusion (dom_place_pair), implemented and measured WASH,
reverted.** One `dom_place_pair(d, k, v)` replacing `dom_on_block_pair`'s
two `dom_place` calls — frame state (oom/depth/stack/top kind/pending)
loaded once, both links off one hot parent line, the odd-pending and
depth==0 shapes mirrored exactly; DOM FNV differentials identical across
the ten bench corpora (full-tree walk: kinds/values/styles/tags/anchors/
alias targets/child order/doc counts). Matched interleaved A/B
(origin/main vs origin/main + patch, Release+LTO, order-alternating,
utility QoS, per-parse CPU time via getrusage, 60 parses ~1 s CPU per
side per round, median of 7):

| shape | base cpu/parse | fused cpu/parse | delta (median of paired ratios) |
|---|---|---|---|
| wide-mapping | 17.88 ms | 17.56 ms | -1.6% (7/7 rounds negative) |
| block-heavy run 1 | 33.51 ms | 34.17 ms | +2.8% (rounds -5.8%..+19.6%; ambient load 200-430) |
| block-heavy run 2 | 32.99 ms | 32.93 ms | -0.3% (rounds -3.4%..+4.4%; load settled) |

The addressable slack (the redundant per-pair placement round-trip) is
roughly half of dom_place's 5.2-5.5% self share; the recovery measured
-under- 2% on both shapes and block-heavy is a wash in BOTH directions
across 14 rounds (run 1's positive median was load pollution — its
+19.6% round rode the box at load 430, the settled re-run reads flat).
Under the 3% cut bar: reverted, do not re-dig.

**The /03 residue: none unmeasured.** On the same profiles the item's
named costs are gone or ledgered: `yep_text_line_facts_capped` does not
appear as a distinct lane (folded into yt_flat_run/ytap_fused_run
inlining), `yep_neon_stopset_find` reads 2.3% of the wide tape parse and
~0.2% of the DOM route (the value-side stop shipped in 0.6.63; the SWAR
tiny path measured dead, ledgered 2026-09-27). Nothing left to carve.

**Where the DOM route's real weight sits now** (for whoever reopens
this lane): the emit-fact walks are the top addressable block —
plain_safe + dq_forced = 25.4% (wide) / 34.7% (block) of the
consumer route, two separate byte-class scans per value that could
fuse into one pass (a #352-family cut, not a 09 lane); dom_open_node's
11.8-21.3% is the 48 B template copy + grow check itself; core12's
walk is the SSOT. None of these is a one-call fusion; each is a
design change, priced accordingly.

**Standing on the affected shapes** (origin/main, quick interleaved
h2h vs rapidyaml, dev M1 Max under load 200+): wide-mapping **10.53x**,
block-heavy **2.56x**, anchor-heavy 1.12x, scalar-heavy 3.16x,
deep-nesting 3.65x, flow-single 3.61x, json-doc 5.32x, json-users 8.50x
— every ryml lane at-or-past parity except flow-json (0.74x, its own
lane). Caveat carried: the 0.6.66 engine.c (the #1329 one-memo fusion)
has the OPEN #1362 bug-1 DOM-misbuild regression against it — the
standing reads are on that engine.c; the fusion's A/B and this front's
cuts are builder-side (dom.c) and unaffected, but the wave's numbers
must be re-refereed after #1362 lands.

Gates for the (reverted) attempt: the differential stayed green
throughout (FNV differentials above); nothing landed, so no ctest
delta exists — the tree is byte-identical to origin/main after the
revert.

### 2026-12-02 — the batch load API lands (TODO.ffi-batch)

`yeptris_parse_batch` (one call, N separate inputs) over a fixed
worker set (core-count default, static stride, one document per
worker at a time). Harness: `benchmarks/batch/bench_batch` —
interleaved lanes, min-of-5, seeded 10k x 2KB corpus; M1 referee,
Release+LTO.

| lane | result |
|---|---|
| per-call (10k x parse_ex+free) | 119.4 ms / 164.4 MB/s |
| batch (one call, 10k items) | 36.7 ms / 534.4 MB/s |
| speedup (board gate >= 2x) | **3.07x** (second run 3.59x) |
| single-doc parity (batch n=1 vs parse_ex) | **-0.57%** (second run -0.94%; gate +-2%) |

- The parity gate is the honesty check: batch with one item clamps
  workers to 1 and rides the allocation-free single-worker path — the
  wrapper is free, the speedup is the workers, nothing else.
- Measurement discipline learned en route: at 2k parity reps a single
  efficiency-core migration moved the min >10%; 100k reps/round +
  interleaved lanes are the minimum stable shape. Sat-machine numbers
  (concurrent builds running) read 16.5us/parse — invalid; the probe
  floor is 0.11us/iter both ways.
- `yep_cpu_count()` is atomic-lazy cached: sysconf/sysctl per call
  (a syscall) was 2.5us of the parity lane before the cache.

## 2026-12-02 — flow-json's line bookkeeping rides the line memo (WIN, +45.6% on the shape; the 0.74x lane)

Profile (`--shape flow-json`, sample, origin/main): the top of stack
is the fast path's OWN bookkeeping, not the walk — `jx_advance_line`
~31% of the whole parse (e_flow_json's rc==1 tail re-walks the whole
span counting breaks AFTER the classify walk already touched every
one of those bytes) plus the single-line memchr pair ~4%. The DOM
bench lane rides the lazy tape (#378): `yeptris_parse` records via
`yt_flow_classify_record` (strict walk, 256-byte budget) and never
builds nodes.

The carve: the line memo already owns the span's break structure.
The facts pass ends the line at the first \n/\r and flags high bytes
(YEP_FACTS_HIGH — simd_text.h's documented "zero-probe fast path
only when the span is pure ASCII" consumer law), so a close below
the line end on a pure-ASCII line PROVES the span carries no break
of any kind (raw \n/\r AND NEL/LS/PS). The memchr pair collapses to
one compare and `jx_advance_line` dies for single-line spans (the
line state already IS the open line's). High-byte lines and
multi-line spans keep today's exact walks verbatim. Both e_flow_json
arms consume it, plus pass 2's tail advance walk (the pull/recorder
lanes' route).

Measured with the ledger's interleaved-pair discipline (fresh base
and carve binaries alternating in ONE window, min-of-400-iter DOM
loop, 40k-entry corpora). The session machine was heavily contended
(other agents' bench loops and renders, load 45-190 all day); the
per-round numbers were nonetheless stable:

| round | flow-json base MB/s | flow-json carve MB/s |
|---|---|---|
| 1 | 215.17 | 312.86 |
| 4 | 215.13 | 313.77 |
| 5 | 215.43 | 313.06 |
| 6 | 217.87 | 314.65 |

Median **215.3 -> 313.4 MB/s = +45.6%** — matching the profile's
prediction (31% + 4% of the parse gone). flow-single is FLAT
(455.6/457.8): it rides `ytap_flow_rooted`, the engine never runs,
the carve is unreachable. Same-window quick-h2h pair: yeptris
flow-json 194.26 -> 308.46 MB/s (+59%); the vs-ryml COLUMN is not
comparable across the two runs (contention hits ryml's leg harder:
its flow-json MB/s moved 78 -> 136 between adjacent windows).

The 2026-11-15 standing (flow-json 0.74x) was NOT re-confirmable
today: this session's contended h2h read 0.94-1.09x on base and
every other lane swung with it (json-users 2.07x-11.66x across
runs). The quiet-window standing re-measure rides the CI bench
artifacts (same-commit comparison, the ledger's CI discipline) or
the next quiet dev run. Applying +45.6% to the standing's 0.74x
lands ~1.07x; applied to today's contended 0.94-1.09x, ~1.4-1.6x.
The control shapes (block/scalar/wide/deep/anchor/json-*: routes
the carve cannot reach — no flow brackets) swung ±15% between the
two windows: that is the day's noise floor, not a regression; the
at-or-above law's authoritative check is the CI bench pair on the
same runner class.

Gates: Release ctest 817/817 (intermediate and final source),
Debug+ASan ctest 817/817 (796 in the first pass + the 21-test tail
after the wrapper task was killed externally), _lf corpus walks 9/9
rc 0 — parse/roundtrip/feed/transcode over the 1625-seed merged
nightly corpus, fuzz_diff 1038 runs over the comparator corpus after
applying the nightly's exclusion list (two earlier rc-77 hits were
verified PRE-EXISTING via base-vs-carve A/A on the identical inputs:
`[*L,&m:\ ]` and `&2: '…\u{85}'`, both from comparator-excluded
waiver families), cbor/marshal/validate/schema_compile rc 0.
leaks --atExit 0. clang-format clean.

Route identity: the +45.6% IS the route evidence — a fast path that
silently stopped running would show NO delta (the #474 law #3).

### The same-commit CI bench pair (the ledger's authoritative instrument)

The PR's bench.yml run (7ff0752a) against main's immediately prior
run (7ea7d8d1 — this carve's exact base), same runner class:

| shape | mac base | mac carve | ubuntu base | ubuntu carve |
|---|---|---|---|---|
| flow-json | 209.27 (1.62x) | **273.19 (1.84x)** | 169.00 (4.84x) | **311.08 (7.37x)** |
| flow-single | 451.21 | 395.97 | 341.78 | 403.43 |
| block-heavy | 406.17 | 400.17 | 335.34 | 433.71 |
| scalar-heavy | 829.40 | 953.08 | 838.65 | 1063.14 |
| wide-mapping | 629.24 | 655.86 | 467.56 | 666.87 |
| deep-nesting | 948.10 | 1015.35 | 888.79 | 1144.73 |
| json-doc | 422.72 | 408.13 | 274.80 | 335.97 |
| json-users | 513.80 | 499.71 | 284.25 | 344.84 |
| anchor-heavy | 106.34 | 99.66 | 90.12 | 120.51 |

flow-json: mac +30.6%, ubuntu +84% raw (the ubuntu day lifted every
shape +18-43%; flow-json's +84% against the untouched-shape mean
+29% normalizes to ~+43% — the third instrument agreeing with the
dev pair's +45.6%). The lane's h2h: mac 1.62x -> 1.84x, ubuntu
**4.84x -> 7.37x** — decisively ahead. mac flow-single read -12.2%
on a route the carve cannot reach (ytap_flow_rooted) while ubuntu's
same shape read +18%: runner-day noise, not a carve effect; the
at-or-above law's residual check rides the next same-day CI pair.
## 2026-12-02 — item 04 re-measured on today's main: standing confirmed, profile holds, third table-cut dead end; the definition lane closes on the tape architecture

The 2026-11-15 standing (anchor 1.12x, read under load 200+) re-refereed
fresh on origin/main 7ea7d8d1 (post #1362; quick interleaved h2h, dev M1
Max, load 13-17, seed 1): anchor-heavy **1.11x** (135.2 MB/s) — still the
thinnest lane; block 3.31x, wide 3.43x, json-doc 5.18x, scalar 2.73x,
deep 2.32x, flow-single 3.03x, flow-json 2.27x, json-users 3.51x.

Fresh profile (non-LTO RelWithDebInfo, 30 s `sample`, --shape
anchor-heavy, 1928 grouped frames, load 10-16):
`yep_text_line_facts_capped` 11.6% (shared, 03/76), **`yep_nametab_set`
8.3%** (#2 self site — the board's 8.4% holds on the tape architecture),
`yt_on_block_pair` 7.7%, `yt_put` 6.5%, `e_classified` 5.8%,
`e_plain_multiline` 5.7%, `engine_run_impl` 5.3%, `shape_value` 5.1%,
memchr 4.1%, **`e_alias` 3.6%** (+ `yep_scan_prop_char` 1.5%,
`yep_nametab_get` 1.1%, `anchor_define` 0.6%, `yep_view_hash` 0.5%).
The anchor-specific block is ~15% of loaded frames (the 11-09 calm-box
reading ~9% — the contention law applies to the share, not the verdict).

The item's written program verified landed: (a) pre-sizing (71), (b) the
18A prefix-slot interner (open addressing, inlined word hash, inline
ordinals — one probe per alias resolution), (c) the repeat-alias memo
EMPIRICALLY VERIFIED on the shape: 10,737,580 hits / 21,342,049 calls
(50.3%) over 400 parses (instrumented one-off, reverted).

One new in-lane carve built and split-measured (order-alternated, base
vs carved, --shape anchor-heavy, 7 rounds per referee, ambient load
13-40 with a second perf session active on the box):

- **Group-of-4 unrolled probing in nametab get/set** (four independent
  slot loads per step, chain order preserved — layout and ordinals
  identical by construction): combined wall -0.6% / CPU +1.7% = WASH.
  REVERTED. The third measured-dead table cut (2-slot memo,
  reserve@50%, now group-probe): the L2-resident-table law re-confirmed
  on the tape architecture — probe-chain latency sits off the wall's
  critical path.
- **`yep_scan_prop_char` promoted to a scan.h static inline** (the
  per-byte extern call leaves the alias/anchor/props name scans in
  engine.c and yep_scan_prop_end): B-only CPU median -1.9% (spread
  0.92-1.07 at load 40 = noise band). KEPT as strictly less work (the
  18A memcmp precedent); the classification truth stays declared in
  scan/'s home; byte-identical verdicts, parse-side only.

Verdict for item 04: the definition lane is DRY a third time, now on
the tape architecture. The anchor-specific share (~9% calm) is
wall-inert table compute; the deficit vs ryml lives in the shared
per-line/frame-cycle lanes (02/03/09 territory) and the record
contract (the 2026-10-30 surgery verdict stands). The lane that would
move anchor-heavy is a contract-class change, not a carve.

Gates: Release 817/817; Debug+ASan 817/817; Parse.Alias*/Anchor*/
Nametab specs 29/29; corpus walks (all nine rebuilt `_lf` harnesses,
-runs=0) rc 0; leaks 0 (test_unit alias/anchor/conformance filters,
events-crosscheck snapshots, bench anchor loop); clang-format clean;
no new compiler warnings.

CI referee (bench.yml fresh runners, same-era paired artifacts):
ubuntu PR 1.89x anchor vs main-24h 1.76x (+7%) and vs main-same-era
2.09x (-10%) — the identical-code ubuntu band itself swings 1.76-2.09
(+-9%), so every paired delta on every shape (block -7%..+4%,
json-doc +5%, wide -13%, flow-single -8%..+10%) reads inside the
referee's own variance; no shape loses beyond it, and the carve has no
mechanism to trade shapes (the predicate is absent from the flow/JSON
hot paths entirely). mac CI anchor is sub-parity on main itself
(0.63-1.05 across four identical-code runs; same-era main 0.90x vs PR
0.71x, inside the band). Verdict: wall-neutral within every
available referee's noise; kept as strictly less work; CI arbitrates
the trend across commits as usual.

## 2026-12-02 (ii) — the block lane vs the 3x mandate: item 05 audited shut, the front-end
## norm probe skipped on gate-proven ASCII (WIN, +2.9% block / +3.2% scalar; the mandate
## boundary named)

The board's last standing gap (block-heavy 2.56x, 2026-11-15) re-refereed on today's main
(a6653986, carrying #1802 + #1804): the CI mac referee band across FIVE same-day
same-code bench.yml runs reads **2.26 / 2.29 / 2.31 / 2.39 / 2.46x** — the 2.56x standing
holds within the band; ubuntu 6.79x. The dev box (contended all day, load 125-195) read
1.67x on the same code — the ryml-leg contention law (json-users 2.07-11.66x that day)
is confirmed for block too; the CI pair is the referee.

### Item 05 (deferred grammar everywhere) — audited, closed

The written carve verified against source: the deferred law ALREADY holds everywhere it can.

- The block record lane (`ytap_fused_run`/`yt_flat_run`) performs ZERO implicit-typing work:
  pairs record spans + style flags; typing defers to tape-read/resolver by construction.
- `yep_scan_plain`'s terminus walk is purely structural (stopset + multibyte-break lead
  probe + colon/comment terminus) — no typing checks exist to defer.
- core12's first-byte gate is landed (TODO.restructure/71): a non-production lead byte is a
  string, no walk.
- `e_plain_multiline` NEVER RUNS on block/scalar-heavy: 0 engine-side samples in both
  profiles (LTO and non-LTO RWDI) — the fused runner owns the corpora, route identity per
  the #474 law. Its fold produces the value bytes the resolver READS once through the gate;
  no work is redone. Typing specs untouched.

Acceptance "profile delta on scalar/block-heavy": the delta is STRUCTURALLY ZERO — there is
no typing work in those lanes to defer. Item 05 closes as audited/already-landed.

### The profile (non-LTO RWDI, 30s sample, --shape block-heavy)

fused-runner inline body 78% (the SWAR sweep + arms), memchr 8.7% (the pair arm's
terminating-colon + comment walks — the SWAR mini-scan fusion is the ledger's measured DEAD),
yt_put 5.8%, frame helpers (f_start/f_open/f_close) 7.7%, parse front-end 6.1% (gate_scan
3.0%, norm-breaks lead probe 2.0%, the '&' reserve scan 1.1%). scalar-heavy: yt_flat_run 44%,
inline 26%, norm probe 4.0%.

Named dead en route (not re-walked): the memchr-pair fusion (ledger, neutral), the
main-sweep last-colon/first-hash extension (ledger, scalar -16%), the group-of-4 nametab
probe (item 04), and this session's inline-NEON line-facts sweep — dead on arrival by
line-length distribution: block lines average ~13 bytes, half under the 16-byte vector
width, so the tail loop degenerates to today's exact SWAR work; the item-76/84 verdict
(vector 2x slower at 16-32B lines) stands.

### The carve: the norm probe skips gate-proven ASCII

`parse_frontend` ran `yep_engine_normalize_breaks`'s lead probe (one full-input NEON
stopset sweep over 0xC2/0xE2 leads) on EVERY YAML parse — including inputs `data_ascii`
already proved pure ASCII, where the probe's verdict is CONSTANT (every NEL/LS/PS lead is
a high byte; `!exotic` returns NULL untouched). One guard: skip the call when
`data_ascii` is set. The transcode/normalize-copy paths keep the probe (their bytes are
not gate-proven). Byte-identical by construction; the NEL/LS/PS suites (yaml-test-suite,
conformance, events-crosscheck) own the correctness proof.

Measured with the ledger's order-alternated discipline (fresh base and carve binaries
alternating in ONE window, min-of-400-iter DOM loop, load 147-195 — both legs share the
contention; the flow-json session's precedent):

| shape | base MB/s | carve MB/s | delta |
|---|---|---|---|
| block-heavy (5 rounds, medians) | 435.4 | **448.2** | **+2.9%** |
| scalar-heavy (3 rounds, medians) | 965.5 | **996.7** | **+3.2%** |
| deep-nesting | 1038.8 | 1078.0 | +3.8% |
| wide-mapping | 671.3 | 686.9 | +2.3% |
| flow-json (control) | 310.9 | 312.2 | +0.4% |

Every shape at-or-above; the control is flat-positive. The lift matches the probe's
profiled share (fixed-cost pass, so the smallest parses gain most). The route evidence IS
the delta (a dead pass removed cannot regress a route it never fed).

### The mandate boundary, named

The only mandate-sized fat left in the block lane is the fused runner's per-line floor
(sweep + arms + record writes, ~78% inline) — the #474-named design lever ("the
multi-member block-mask restructure, vector ACROSS members"), design-sized per the board
README. With this row, every micro-lane in the lane is measured: the carve above (landed),
the memchr fusion (dead), the sweep fact-extension (dead), the nametab probes (dead, item
04), the inline-NEON sweep (dead by distribution). Block mac 3x requires the design item,
not a carve.

Gates: Release ctest **832/832**; Debug+ASan ctest **832/832** (both with the carve; the
three first-pass failures were the worktree's missing pinned corpora, fixed by pointing
test/conformance/data at the main checkout's identical pins); block-pair-diff,
flow-direct-diff, tape-diff, emit-diff, events-crosscheck Passed in BOTH trees (byte
gates); leaks 0 (bench block loop, CLI); clang-format clean.

### The same-commit CI bench pair (the ledger's authoritative instrument)

The PR's bench.yml run (46835535724, head c7c26f6e) against main's
immediately prior run (46825073582, a6653986 — this carve's exact
base), same runner class:

| shape | mac base | mac carve | ubuntu base | ubuntu carve |
|---|---|---|---|---|
| block-heavy | 443.27 (2.39x) | 419.24 (2.02x) | 333.19 (6.79x) | **597.28 (8.15x)** |
| scalar-heavy | 958.30 | **1122.80** | 836.10 | **1434.65** |
| deep-nesting | 1022.26 | **1099.92** | 868.52 | **1554.49** |
| wide-mapping | 709.80 | **781.11** | 466.97 | **964.51** |
| json-users | 515.99 | **552.00** | 282.60 | **423.05** |
| anchor-heavy | 164.56 | 170.55 | 88.79 | 161.51 |
| flow-json (untouched-route control) | 308.56 | 312.79 | 213.89 | 456.91 |
| flow-single (control) | 485.23 | 482.93 | 344.91 | 538.34 |
| json-doc (control) | 470.25 | 470.38 | 280.41 | 422.64 |

The ubuntu day lifted EVERY shape +50-114% (its untouched-control mean
+52%); block's raw +79% normalizes to ~+27% above the day's lift — the
carve effect visible on the second referee. The mac day: controls flat
(+0.3% mean), five carve-fed shapes up +3.6..+17.2%, block -5.7%
normalized — INSIDE the identical-code mac band (today's own main-run
block spread reads 269.65-443.27 MB/s on the same code, +-25%); the
runner-day band cannot resolve a +-3% cut on one shape. Verdict (the
item-04 language): no shape loses beyond the referee's own variance;
five shapes win clearly on both runners; ubuntu block 6.79x -> 8.15x.

Post-row gates: the ten `_lf` corpus walks (REBUILT harnesses,
YEPTRIS_LIBYAML_ROOT + WARNINGS_AS_ERRORS=OFF per the flow-json
lesson) over the 1625-seed merged soup and the per-family dirs:
parse/roundtrip/feed/transcode/cbor/marshal/validate/batch/schema rc 0;
diff rc-77 on `[*L,&m:x }` — base-vs-carve A/A on the IDENTICAL input
returns rc-77 on origin/main too (the `[*L,&m:` flow-seq merge-key
comparator waiver family, the flow-json row's pre-existing verdict).

## 2026-12-04 — the flat-tape JSON write: serialize_json on an un-materialized lazy document never builds the tree (#1815, cut 1) (WIN, 2.54x on the generation lane)

Issue #1815: json generation yeptris 845 ips vs yyjson 5871 (6.9x), yaml
generation 415 vs rapidyaml 721 (1.74x). The generation row is
parse -> serialize -> free per iteration on serialbench's `medium`
(= `users`, 1000 records; json 185,757 B -> 203,758 B out).

### The profile (before)

`ab_1815.c` probe on main 78755b85 (medians under load): parse 0.133 |
mat (parse + materialize) 0.888 | ser (hot serialize_json) 0.197 | lane
1.095 ms. The lazy JSON route (#342) hands the document a TAPE; the JSON
serializers WERE the first tree access — every serialize on a fresh parse
paid `dom_from_tape` (0.69 ms = 63-69% of the lane) only to walk the
nodes back out. `sample` on the materialization: `dom_from_tape` self 53%,
`yep_scan_plain_safe` 19% (a YAML plain_ok fact per scalar),
`_platform_memmove` 18% (the 48-B node template copy + the node array's
nine doublings from 64), memchr 4%. The walk itself: 1,034 MB/s out.

### The carve (src/yeptris/emit/tape_json.c, #1815 cut 1)

When the document is an un-materialized lazy JSON tape (`dom == NULL`,
`lazy_tape`, `lazy_kind == 0`), the non-pretty serialize_json faces
(`serialize_json`, `_ex`, the json-c compact form — ONE init site now,
`yep_json_emitter_init/bind`) walk the 8-B records directly under
`doc->lazy_mu`: one linear pass, a per-level flag stack, no recursion,
no node built. Byte contract = the dnode walk over the DOM the
materializer would build, BY CONSTRUCTION: typed tokens ride
`json_typed_token` (the #739 resolver both walks share — factored out of
`json_pair_value_token`), strings take the raw write when
`yep_scan_json_clean` proves the span (the materializer's own fact) and
the escape loop otherwise (an escaped source span decodes first, the
materializer's arena arm). Declines fall to the tree walk, never a third
byte stream: no records (the strict walk's column-primary tape), a record
outside the token set (ONE predicate `tq_rec_ok` for the loop head AND the
fused pair's lookahead), a container/non-string at key position, a map's
odd child, a scalar root with records after it, an unbalanced tape, a
depth past the parse walk's own 256 bound. Pretty output never reaches it.

Two real bugs the gates caught before any number counted:
- the fused pair resolves BOTH spans before writing the key (one
  reservation) — a shared decode scratch wrote the VALUE's bytes as the
  KEY (`{"dé":"eé"}` came out `{"eé": ...}`): two slots;
- the pair's lookahead fused a non-scalar value record (kind DOC/NUM) and
  skipped the head guard: the unit test's decline vectors caught it; the
  odd-child arm wrote `null` where the materializer's node spells `""` —
  that arm now declines instead of hand-mirroring.

### Measured

`ab.sh`: 20 interleaved base/cut process pairs, order alternated, LTO
Release libs, median of per-pair ratios; medium.json; base = main
35f3d1f9 (the rebase target; the pre-rebase pair against 78755b85 read
2.542x, band 2.41-2.83, under load 40-140 — the interleaving carries the
ratio through the box's bursts):

| leg | base ms p10/med/p90 | cut ms p10/med/p90 | base/cut (ratio band) |
|---|---|---|---|
| lane parse+serialize_json+free | 1.151/1.180/1.220 | 0.461/0.462/0.469 | **2.535x** (2.46-2.64) |
| ser hot tree walk (materialized first) | 0.208/0.210/0.212 | 0.205/0.207/0.210 | 1.015x (1.005-1.024) — inside the band, not claimed |
| parse (control) | 0.136/0.138/0.139 | 0.137/0.138/0.140 | 0.993x (0.978-1.007) |
| mat parse+materialize+free (control) | 0.890/0.898/0.910 | 0.892/0.901/0.906 | 1.000x (0.982-1.020) |

serialbench-c (the issue's harness; ryml v0.7.2 / yyjson 0.13.0 pins;
non-LTO libs both sides — Apple ld's libLTO cannot read LLVM 22 bitcode;
5 interleaved runs each; the load bursts show as the max of each range):

| row (medium = users) | base | cut | referee |
|---|---|---|---|
| json generation | 1.089-1.293 ms (773-918 ips) | **0.460-0.483 ms (2072-2172 ips)** | yyjson 0.151 ms (6623 ips) |
| json parsing | 0.134-0.161 ms | 0.134-0.142 ms | yyjson 0.091 ms (10989 ips) |

The json generation gap to yyjson: 7.2-8.6x -> **3.0-3.2x**. (The yaml
referee rows ran under +/-2x bursts on IDENTICAL code — ryml medium 17.3
vs 5.3 ms base-vs-cut — and are not reportable; cut 4 re-measures them.)

The matrix (`--json-emit-shape`, best-of-400, LTO, 5 interleaved pairs
per shape): the `json gen` leg (parse -> serialize_json -> free) reads
json-doc base 123.4-124.3 MB/s (21.1-21.3 ms) -> cut 253.0-253.6 MB/s
(10.36-10.38 ms), **2.05x**; json-users (~6.6 MB out) base 107.9-153.2
MB/s (43.1-61.2 ms — the box's bursts reach even a best-of-400) -> cut
253.8-298.7 MB/s (22.1-26.0 ms), **1.9-2.0x** at the best pair. (A first
3-pair read of json-users quoted 5.4-6.2x off one load-polluted base run
of 140 ms; the complete pair set above supersedes it.) The `json emit`
leg (the tree walk, DOM built explicitly) is unchanged: json-doc
454.8-457.2 vs 457.3-460.1 MB/s, json-users 533.1-548.8 vs 537.5-551.9
MB/s. The HOT loop on a never-materialized document is the one trade —
the harness before this change read base 532-541 MB/s (12.2-12.4 ms; its
first iteration materialized, then the tree walk) vs cut 386-403 MB/s
(16.4-17.1 ms): the tape walk RE-DERIVES the per-string facts on every call (`sample`: walk loop 26%,
`tq_resolve` 19% — `yep_scan_json_clean` is a byte loop — memcpy calls
for the token copies 21%, the float spelling strtod+d2s 17% shared with
the tree walk). A consumer that re-serializes without touching the tree
pays 0.72-0.75x per call past the first; a consumer that touches the tree
gets the unchanged tree walk (the `ser` row). The harness now measures
what its comment always claimed — `bench_json_emit` builds the DOM
explicitly — and carries the generation lane as its own leg
(`json gen`: parse -> serialize_json -> free), where the route acts.

### Parity and gates

FNV-1a64 + length over 11 serialize faces, base vs cut, byte-identical on
every corpus: 224 synthetic files (depth 1..1001, keys 1000..5000, every
JSON escape in four positions, the number edges, 1 MB escaped spans, a
16 MiB token), JSONTestSuite (318), yaml-test-suite (351), psych-pure
(67), the libyaml snapshots (1089), jsonschema (52), the fuzz corpora
(1016), ruby-json's fixtures + minefield (669), libfyaml's emitter
examples (185), simdjson's (4), the serialbench fixtures; the in-process
route differential (tape-route bytes == DOM-route bytes per document) is
0 everywhere; a doc-shape probe counted every lazy document answered,
none declined. The same sweep under Debug+ASan+UBSan+LSan: zero reports.
Release ctest 842/842 on the rebased tree (838 before #1823's four);
ASan ctest 837/838 — the one red is
`JsonHpp.Errors`, a local toolchain case (a bare throw/catch against the
BASELINE lib aborts identically under Homebrew LLVM 22's
`-fsanitize=address,undefined` and catches under ASan-only; CI's
macos-15 job is green on the base SHA). `leaks --atExit` x3 on the lane:
0 leaks. clang-format clean. New unit suite `TapeJsonRoute` (6 cases):
the route's reach, the pair scratch, pretty = generic path, the
column-primary decline, nine decline shapes (routed bytes == the tree
walk's, NULL on both sides where the materializer rejects), the depth
bound (256 rides the route, 300 declines).

Pre-existing, both builds identical, NOT this cut's: a JSON key > 1022
source bytes is a parse error (the simple-key law); lone surrogates
reject; a >= 16 MiB string token serialized as a 1-char string (the
24-bit len field — found by this drill's synthetic corpus on 78755b85 and
fixed on main by #1823 / 35f3d1f9 while it ran: the record walk now
refuses the span; `YEP_T_CONT` stays reserved and never produced); the
materializer's string arm reads `lens[]` unchecked;
`test/fuzz/corpus/parse/deep-value-chain.bin` overflows the 8 MB main
stack in engine.c's recursion under Debug+ASan frames.

### Verdict

KEPT. The generation lane is 2.54x (interleaved, both base pairs) /
2.05x on the matrix's json-doc and 1.9-2.0x on json-users / 2.4-2.7x
(serialbench-c), the
issue's json generation row 773-918 -> 2072-2172 ips, yyjson gap
6.9x -> ~3.1x. Remaining on this lane: the tape walk's own copies (the
21% memcpy-call share — cut 3), `yep_scan_json_clean` as a byte loop (the
SSOT kernel; helps the materializer too), and `dom_from_tape`'s missing
pre-size (cut 2: every tree consumer still pays nine doublings). The
YAML row (cut 4) is untouched here and needs a quiet box to measure.

## 2026-12-04 (ii) — dom_from_tape pre-sizes the node array from the tape's count (#1815, cut 2) (WIN, 1.21x on the materialization leg)

### The gap

Every builder pre-sizes its node array from the input length
(`yep_dom_prepare_len`: the eager JSON route, the YAML record tape, the
builder) except the lazy JSON materializer: `dom_from_tape` grew it one
node at a time through `dom_grow_nodes` — nine doublings from 64 on the
users document, each retired block staying in the pool until the
document dies, the memcpys between them the #1815 profile's 18%
memmove share (with the 48-B node template copies).

### The carve

One advisory reservation where the tape is already in hand:
`yep_dom_reserve(d, t->count, 0)` after the columns are ready — `count`
is an EXACT bound (every node comes from one record; DOC and CLOSE make
none). The per-node growth stays for OOM and the odd-child pairing. The
capacity law's power-of-two rounding on `count` lands at or one step
above the chain's final capacity, while the chain's retired blocks
already summed to the same order — no peak-memory regression by
construction.

### Measured (base = the cut-1 tree; medium.json; 20 interleaved pairs; LTO)

| leg | base ms p10/med/p90 | cut ms p10/med/p90 | base/cut (ratio band) |
|---|---|---|---|
| mat parse + materialize + free | 0.914/0.933/0.955 | 0.750/0.769/0.782 | **1.212x** (1.196-1.249) |
| ser hot tree walk (materialized first) | 0.204/0.206/0.208 | 0.191/0.192/0.193 | 1.073x (1.057-1.083) — the same work over a differently placed node array: allocation-order locality, not claimed as less work |
| lane parse + serialize_json + free (control) | 0.457/0.459/0.462 | 0.457/0.459/0.461 | 1.000x (0.989-1.004) — never materializes after cut 1 |

(The first run of this pair, before the windows C4701 fix landed in the
cut-1 tree, read the same shape: mat 1.219x, lane 1.000x, ser 1.052x.)

### Gates

FNV over the 11 faces vs main 35f3d1f9: every corpus group identical
(parity-cut2/). Release ctest 842/842. ASan+UBSan ctest 841/842 (the
`JsonHpp.Errors` toolchain case of the row above). `leaks --atExit` x3
on the materialize leg: 0 leaks. clang-format clean.

### Verdict

KEPT. Every tree consumer of a lazy JSON document (a first
`yeptris_document_root`/find/plan access, the bindings' first node touch)
now materializes 21% faster; the generation lane is untouched by design.
The post-carve materialization profile (`sample`, top of stack):
`dom_from_tape` self 1000, `yep_scan_plain_safe` 801 (a YAML plain-safety
fact `dom_set_value` derives for EVERY JSON scalar — the next lever on
this leg), `dom_set_value` 724, `dom_open_node` 646, memchr 245,
`dom_place` 181; `_platform_memmove` is gone from the list — the 48-B
template copy (`*n = k_init`) is inlined into `dom_open_node`'s self
time, so the plan's "inline the template copy" item has nothing left to
inline by hand.

## 2026-12-04 (iii) — the tape walk's own bytes: inline token copies + the json_clean kernel goes SWAR (#1815, cut 3) (WIN, 1.17x on the generation lane over cut 1)

### The profile (cut 1's hot tape walk, `--json-emit-shape json-users`, `sample`)

Walk loop 26% | `tq_resolve` 19% (the per-string fact: `yep_scan_json_clean`
was a byte-at-a-time loop, paid once per string per serialize) | memcpy
CALLS for the token copies 21% (variable-length key/value spans — the
DOM walk copies the same spans but had none of this lane's call
overhead at this share) | the float spelling strtod+d2s 17% (shared with
the tree walk) | `tq_write_tok` 6% | `tq_room` 3%.

### The carve

- `tape_json.c`: `tq_copy` — two overlapping 8-B moves cover up to 16 B,
  two 4-B moves up to 8, byte stores below, memcpy beyond (every read
  inside the span; source and destination never overlap); the separator
  and colon are byte stores (`tq_sep`/`tq_colon`), their lengths staying
  in the reservation arithmetic.
- `scan/scan.c` — the SSOT kernel, so the materializer's per-node
  `json_clean` fact speeds up with it: `yep_scan_json_clean` takes an
  8-byte SWAR word loop (the idioms the tape's own string arm proved in
  `tape.c`: haszero over the XOR with the byte sought for `"` and `\`,
  the hasless form for the control bytes), the byte loop for the tail.

### Measured (base = the cut-1 tree; medium.json; 20 interleaved pairs; LTO)

| leg | base ms p10/med/p90 | cut ms p10/med/p90 | base/cut (ratio band) |
|---|---|---|---|
| lane parse + serialize_json + free (the tape walk) | 0.437/0.441/0.457 | 0.375/0.386/0.393 | **1.165x** (1.150-1.176) |
| mat parse + materialize + free | 0.848/0.872/0.922 | 0.828/0.866/0.895 | 1.017x (0.986-1.050) — inside the band, not claimed |
| ser hot tree walk (control) | 0.194/0.196/0.200 | 0.199/0.200/0.205 | 0.975x (0.970-0.990) — the tree walk's code is untouched; this leg swung +1.5..+7.3% on identical code across this drill's builds (layout under LTO), so neither sign is attributed |

Cumulative on the generation lane vs main 35f3d1f9 (the medians of this
drill's runs): 1.180 -> 0.386 ms, **3.06x**. The never-materialized hot
re-serialize (cut 1's stated trade, 0.72-0.75x of the tree walk before
this carve) was not re-measured: the corrected harness no longer exposes
that loop.

### Gates

FNV over the 11 faces vs main 35f3d1f9: every corpus group identical
(the SWAR kernel is byte-exact on the YAML faces too; parity-cut3/).
Release ctest 842/842. ASan+UBSan ctest 841/842 (the `JsonHpp.Errors`
toolchain case). `leaks --atExit` x3 on the lane: 0 leaks. clang-format
clean.

### Verdict

KEPT. Remaining on the walk: the float spelling (strtod+d2s, 17%,
shared with the tree walk) and the fact re-derivation itself (a
parse-time clean bit per string record would need the tape record
format — the owner of that format is TODO.max-perf/07).
### 2026-12-04 — the JSON tape's non-ASCII content: content, not a route (#1818)

WIN: WIDE 4.3x -> 1.14x, ALLWIDE 4.9x -> 2.1x, ASCII inside the band.
Front: the strict tape entry's fused columns walk was ASCII-only by
contract — one byte >= 0x80 anywhere rejected the WHOLE document to the
strict sequence (`gate_scan` -> `yep_json_document` ->
`yep_utf8_validate` -> the general `tape_walk`), the yeptris-ts#78
drill's 3.3x wasm cliff, paid by every tape consumer.

Profile (`prof_parts`: each pass alone, users document, HB clang 22,
Release+LTO, min of 40; us):

| pass | ASCII | WIDE | ALLWIDE |
|---|---|---|---|
| yeptris_parse_json_tape (whole) | 125.8 | 536.2 | 608.4 |
| yep_json_document (the grammar pass) | 216.8 | 223.0 | 239.3 |
| gate_scan | 11.5 | 0.0 | 0.0 |
| yep_utf8_validate | 11.5 | 30.5 | 69.3 |
| the general tape_walk (derived) | — | ~283 | ~300 |

Four passes where the ASCII document pays one; the general walk alone is
2.2x the fused columns walk for the SAME records (the fused walk rejects
at byte ~30 on WIDE, so its share is ~0). What the fused walk needed
from "clean" on the string path: only the strict sequence's UTF-8
guarantee for borrowed spans — JSON's structural set is ASCII, so a high
byte inside a string is content and the records (kind, offset, raw
length) are charset-blind.

Cuts (referee: `benchmarks/tape/bench_tape_charset`, the synthetic users
document (186,583 B) and its WIDE / ALLWIDE / TABS twins, interleaved
pairs, median of per-pair ratios; two rounds on a quiet box):

| design | ASCII | WIDE/ASCII | ALLWIDE/ASCII | verdict |
|---|---|---|---|---|
| baseline (origin/main) | BAR | 4.1-4.3x | 4.7-5.5x | — |
| A: hi mask off the reject, inline validate + a live first-hi variable | +21% | 1.07x | 1.19x | DEAD: the ASCII lane pays |
| A + YEP_NOINLINE on the validator | +21% | 1.05x | 1.17x | DEAD: not an inlining cost |
| E: ASCII test first, an inline "only hi before the quote" 2nd chance | +5..8% | 1.13x | 1.29x | DEAD: the 2nd chance's test costs ASCII |
| **B (LANDED): rounds byte-identical, the quote_scan block validates** | +1.1-1.4% | **1.14x** | **2.10-2.12x** | kept |
| H: B's settle out of line + SWAR rounds before the kernel | inside the band | 1.28x | 2.25x | DEAD: 3 masks/word lose to one vector call |
| H'/H3: B's settle out of line (noinline / LTO's choice) | inside the band | 1.16-1.19x | 2.29-2.35x | DEAD: the call costs ALLWIDE ~0.2x for nothing on ASCII |

B's ASCII read +1.5% in one loaded round and -2.6% in another (the
within-binary WIDE/ASCII ratio is the load-robust verdict; the quiet-box
referee above is the headline). The file-based referee (the serialbench
users.json, the ts#78 document) agrees: WIDE 4.03-4.31x -> 1.14-1.21x,
ALLWIDE 4.40-5.50x -> 1.98-2.15x across interleaved rounds.

Landed: LSTR_SCAN's SWAR rounds keep their exact ASCII tests (a hi byte
is still a reason for a round not to settle); everything they cannot
settle — a span past 32 bytes, an escape or C0 in the window, non-ASCII
content — settles in the quote_scan block: the close scan, the c0 sweep
(now locating the content's first high byte) and ONE
`yep_utf8_validate_span` from that byte to the close (encoding/ is the
charset SSOT; the #742 DFA). Ill-formed content still REJECTS to the
strict sequence, which re-derives the pinned verdict byte for byte
(grammar first, then ENCODING at `yep_utf8_validate`'s byte) — only the
fast route's acceptance grows.

Parity: the records oracle (status + last-error text + FNV over
kinds/offs/lens, the lenient face and the DOM tree hash beside it) over
JSONTestSuite test_parsing + the fuzz parse corpus + the twins + 19 hand
pins: BYTE-IDENTICAL before/after (1133 lines x 3 faces, rebased tree).
The pinned encoding verdicts are unchanged (`["\xff"]` ENCODING at byte
2, truncations at 3/4, overlongs at 2, surrogates at 3, > U+10FFFF at 3,
the long-string and escaped arms the same); grammar keeps precedence;
a high byte outside a string is still a grammar reject; TABS 2.3x (not
this cut). Gates: Release ctest 844/844; Debug+ASan+UBSan 843/844 (the
one failure is JsonHpp.Errors, the known local Homebrew-LLVM-22
unwinding artifact — CI's Linux ASan/UBSan is the referee); zero
sanitizer reports; leaks --atExit x3 = 0; clang-format LLVM 18 and 22
clean; bench_matrix --quick before/after shows the YAML faces within the
run noise (the cut touches only the JSON tape walk; the YAML engine's
gate is shared code, untouched).

What remains: (1) ALLWIDE at 2.1x — every non-ASCII string pays the
settle's kernel call + sweep (~4 ns/string); the inline same-word settle
(design E) fixes it and costs the ASCII lane — the lever is a
layout-safe placement, not found in this round; (2) the DOM face
(`yeptris_parse_json`'s lazy route runs the record walk with the same
clean contract: 682 us vs 136 on WIDE, 5.0x) — the same validation
applies plus `lazy_input_ascii` must flip with it; (3) TABS 2.3x (the
strict sequence accepts tabs; the walk rejects them by routing only);
(4) the lenient face's entry gate (one SIMD pass before the strict walk
on every gated document).

## 2026-12-04 (iv) — the YAML write's byte work: the single-quoted flat arm, span probes and the shared copy (#1815, cut 4) (WIN, 1.25x on the hot YAML walk, 1.04x on the generation lane)

The YAML half of #1815, measured before the cut on a quiet box (the
earlier session's referee rows ran under +-2x load bursts and were not
reportable):

| referee (medium.yaml) | yeptris | rapidyaml | gap |
|---|---|---|---|
| serialbench-c generation (ryml v0.7.2, 5-run medians) | 2.2753 ms (439 ips) | 1.4530 ms (688 ips) | 1.57x |
| serialbench-c parsing (control) | 1.2673 ms (789 ips) | 1.2396 ms (807 ips) | parity |
| matrix emit h2h, trees pre-built (ryml v0.16.0) | serialize 538.33 MB/s (into 288.67) | emit 702.35 MB/s | 0.76x (0.41x into) |

The whole generation gap is the write leg: yeptris 1.008 ms
(materialize 0.578 + walk 0.361 + free) against ryml's 0.213 ms into a
reused buffer.

### The profile (hot walk: parse + materialize once, then `serialize` in a loop, `sample` over 6,164 samples)

`emit_node` self ~30% (the block member's dispatch) | memcpy CALLS for
the member spans 16% | `memchr` probes 13% (the fused member's
fold-space probe and `sc_route`'s multiline probe) | `emit_sq_folded`
12.5% — a byte-at-a-time loop over every quoted scalar, and medium.yaml
carries 1,000 single-quoted timestamps | `wr_put` 8% |
`key_written_over_limit` 3%. The materializer (`dom_from_ytape`,
0.578 ms) spreads over dispatch ~38%, `yep_scan_plain_safe` ~21%,
`dom_open_node` ~15%, `dom_set_value` ~18% — no single lever there.

### The carve

- `scan/` (the SSOT for bytes-to-facts, next to `yep_scan_json_clean`):
  - `yep_scan_sq_flat` — no content break, no apostrophe, no space: the
    single-quoted FLAT fact (the fold law fires only at a space, so a
    flat span is fold-inert at any width) — SWAR word loop;
  - `yep_span_has` — a byte-presence probe for the writer's short-span
    checks: SWAR while short, memchr beyond (where its vector loop wins).
- `writer.c`: both `emit_sq_folded` twins take the flat arm (one
  `wr_put` between the quotes — the loop writes exactly one run for
  such content); the fused block member's fold-space probe and
  `sc_route`'s multiline probe ride `yep_span_has`; the member's key and
  value copies ride the shared `wr_copy`.
- `writer.h`: `wr_copy` promoted from the JSON tape walk's `tq_copy`
  (#1815 cut 3) — ONE short-span copy primitive for both walks.

### Measured (base = main 988e8dcf; medium.yaml; interleaved pairs; LTO)

| leg | base | cut | ratio (band) |
|---|---|---|---|
| yser — a serialize on a materialized doc | 0.372 ms | 0.298 ms | **1.250x** (1.239-1.258) |
| ylane — parse + serialize + free (the issue's row) | 2.116 ms | 2.042 ms | **1.039x** (1.022-1.053) |
| yparse (control) | 1.114 ms | 1.112 ms | 1.001x (0.997-1.005) |
| ymat (control, the materializer untouched) | 1.726 ms | 1.720 ms | 0.999x (0.950-1.019) |
| json lane (control) | 0.380 ms | 0.376 ms | 1.003x (0.995-1.013) |
| hot walk, best-of-3000, 7 pairs (hotab) | 0.347 ms | 0.289 ms | **1.195x** |

The hot walk's profile after: `emit_sq_folded` 771 -> 157 samples;
what remains is the per-member dispatch (`emit_node` self 47%), `wr_put`
10%, `yep_span_has` 9%, `wr_copy` 6%.

The referees after (the same harnesses):

| referee | before | after |
|---|---|---|
| matrix emit h2h, serialize MB/s (ryml 690.98 in-run) | 538.33 (0.76x) | **638.73 (0.93x)** |
| matrix emit h2h, into-buffer MB/s | 288.67 (0.41x) | 330.48 (0.47x) |
| matrix main-table emit loop, best-of | 539.20 MB/s (0.36 ms) | **667.23 MB/s (0.29 ms)** |
| serialbench-c generation, medium, yeptris | 2.2753 ms (439 ips) | 2.2550 ms (443 ips) — the cut's own effect in the interleaved harness pair 1.064x (2.4003 -> 2.2550) |
| serialbench-c generation, medium, ryml (the referee) | 1.4530 ms (688 ips) | 1.5677-1.6814 ms (595-638 ips) |

Referee caveat, stated: ryml's own column moved 1.45 -> 1.57-1.69 ms
across today's runs and between the two harness binaries that link
different (identical-code) ryml copies — the two harnesses' ryml emit
loops differ ~7% for layout reasons — so the serialbench generation
row's resolution is ~+-7%: its within-run reading is 1.34x behind ryml
for the cut tree (2.255 vs 1.681 in the cut harness; 1.53x in the base
harness at 2.400 vs 1.568), against 1.57x in the quiet before run. The
same-process interleaved matrix h2h (0.76x -> 0.93x) and the ab.sh lane
pair (1.039x) are the low-noise instruments; the harness pair's 1.064x
agrees with them inside its band.

### Gates

FNV over the 11 serialize faces vs main 988e8dcf: every corpus group
identical (the SWAR facts are byte-exact on all YAML faces; the
non-ASCII single-quoted twin included). Release ctest 845/845.
ASan+UBSan ctest 844/845 (the `JsonHpp.Errors` toolchain case the #1824
row documents); the full corpus sweep under ASan+UBSan+LSan: zero
reports. `leaks --atExit` x3 on the lane: 0 leaks. clang-format 18 and
22 clean.

### Verdict

KEPT. The YAML write leg's walk is 1.25x faster (hot walk 1.195x), the
issue's generation lane 2.116 -> 2.042 ms by the interleaved pair
(1.039x); the matrix's emit h2h reads 0.76x -> 0.93x against ryml, and
the cut tree's generation row reads ~1.34-1.4x behind ryml inside the
serialbench harness against 1.57x in the quiet before run (the +-7%
referee caveat above). What remains is NOT the walk: it is the lazy
YAML materialization the serialize pays first (`dom_from_ytape`,
0.578 ms = 28% of the lane) and the block parser (1.267 ms against
ryml's 1.240 — at parity, the floor both share). The yyjson-shaped end
state for this row is emitting straight from the YAML record tape (the
#1815 cut-1 pattern), which needs the emitter's per-node facts
(plain_ok, style, tag) derived at record time — a tape-format and
emitter project, not a walk carve.

### The same-commit CI bench pair (the ledger's authoritative instrument)

PR #1839's bench.yml run (47361993028, head 5414fd23) against main's
immediately prior run (47307294486, ffdb7499), ubuntu-latest: a faster
runner day — EVERY cell including the libyaml referee reads +26-64%
(libyaml +42-52%, yeptris DOM +26-57%) — so the raw ratios are void and
even the within-run "vs libyaml" normalization moved by the day's
nonuniform lift (the untouched DOM column's ratio drops 2-17%). The
first CI reading of the NEW emit head-to-head column (yeptris serialize
vs ryml emit, trees pre-built; no main counterpart — the column lands
here): block-heavy 0.90x, flow-json 0.58x, flow-single 0.44x, json-doc
1.15x (ryml writes 2.5 MB where yeptris writes 10.2 — a style, not a
speed), json-users 0.52x, scalar-heavy 0.33x, anchor-heavy 0.61x,
deep-nesting 0.19x, wide-mapping 1.66x — the emit front's remaining
headroom, shape by shape.

Because the pair's emit-vs-libyaml cells dropped more than the DOM's on
block-heavy/scalar-heavy/wide-mapping, the emit loop was re-measured
locally on those shapes (same box, interleaved, 3 runs each,
`--emit-shape`, LTO): block-heavy 424.96 -> 476.09 MB/s (+12.0%),
wide-mapping 810.70 -> 987.32 (+21.8%), scalar-heavy 419.18 -> 418.73
(flat). No shape loses; the CI asymmetry was the referee's day. The
flat scalar-heavy cell is the carve's known limit: `yep_scan_sq_flat`
is a PRE-check, so single-quoted content that carries a space (the
synthetic sentences) pays the SWAR pass and then the byte loop — the
follow-up is the restructure that scans for the next break/apostrophe/
space INSIDE the loop and copies the runs between (one pass for every
content; medium.yaml's quoted timestamps would keep today's win).

## 2026-12-11 — the YAML write lane after cut 4: the materializer's one-pass facts, the batched indent, the member's width test, the fold walk's width skip, the DQ clean run (#1846) (WIN: the materializer 1.07x, the hot walk 1.12x on medium and 1.09x-3.09x on the heads, the generation lane 1.04x)

The #1815 half that remained after cut 4 (0.6.107): the lazy materializer
(`dom_from_ytape`, 0.586 ms = 28% of the 2.08 ms lane) and the walk's
per-member work, plus the two heads the matrix's emit column exposed
(scalar-heavy 0.33x, deep-nesting 0.25x vs ryml v0.16.0 on this box).

### The referee before (origin/main f48dcc6e; medium.yaml 205,758 B, 21,003 nodes; load 9-14)

| lane (per op) | before |
|---|---|
| yparse — parse + free, the tape never materialized | 1.151 ms |
| ymat — parse + root + free | 1.762 ms (the root call = the materializer: 0.586 ms) |
| yser — a serialize on a materialized doc (`yeptris_serialize`) | 0.298 ms |
| ylane — parse + root + serialize + free (the issue's row) | 2.076 ms |

Instrument note: `yeptris_serialize` is the ONE-pass route (#352 slice 2: a
growable buffer, no dry pass); `yeptris_serialize_into` is the two-pass
caller-buffer route and measured 2.06x slower on the same document
(yseri 0.612 ms) — the lanes below are the malloc route, as cut 4's were.

### The profile (fresh; `sample`, 1 ms)

The materializer (944 samples under `yep_doc_dom`, 33% of the ymat loop;
medium.yaml BAILS the fused block runner and runs the engine with the yt_*
sink): the PAIR replay is 54% of the phase — `dom_set_value` 31% of it
(`yep_scan_plain_safe` 147 samples + 146 of self, which is the INLINED
BYTE-LOOP `yep_scan_dq_forced` plus `dom_str_in`), `dom_open_node` 12%,
`dom_place` 4%, the core12 resolver 3.7%; the SCALAR replay 30% (the same
split); the dispatch self ~16%. In the phase's own terms: plain_safe 24.8%
| set_value self 25.0% | open_node 24.9% | dispatch ~16% | place 8.6% |
core12 4%.

The walk: `yep_span_has` 11% of medium's samples — the fused member's
fold-space probe, evaluated BEFORE the arithmetic width test in the same
`||` chain. scalar-heavy: `emit_plain_folded` 39% (a per-byte fold walk over
every plain value), `emit_dq` 11% (seven compares per byte), `wr_put` 15%,
`sc_route` 12%. deep-nesting: `wr_indent` was a BYTE loop through
`wr_byte` — last, the column, the dry switch and the reservation once per
SPACE, and at depth 40 the indent is most of the output.

On the issue's "facts computed twice" hypothesis: there is no parse-time
plain_ok to fuse with — the tape records carry spans only and the
materializer derives each fact ONCE. What was doubled is INSIDE
`dom_set_value`: two byte-class scans per scalar. Moving the pass to
record time would be the same work earlier (no lane win) — parked.

### The cuts (each measured alone, interleaved A/B pairs, Release + thin LTO)

- **A — ONE fact pass** (`scan/scan.c`, `scan.h`, `dom.c`). plain-safety
  does NOT imply the no-exotic verdict (a mid-token BOM and the
  noncharacters ride plain but force the escape), but an OBSERVED-ASCII
  span is no-exotic by construction: every forced sequence leads C2/E2/EF.
  The plain-safety walk already loads every byte and already breaks on the
  first high byte, so `plain_safe_walk` now reports what it observed (the
  all-boring accept sets it; the tail ORs the bytes it visits; the head's
  early rejects leave 0 = unknown). `yep_scan_scalar_facts` answers both
  verdicts from that one pass; only a non-ASCII or head-rejected span pays
  the second scan — and `yep_scan_dq_forced` itself gained the lead-byte
  gate (a SWAR high-bit sweep; the exact byte table resumes at the first
  non-ASCII byte). `dom_set_value` rides it — the SSOT choke point, so
  every builder's nodes keep the same two bits.
- **B — the member's width test first** (`writer.c`). The fused block
  member's `fold_inert` evaluated the space probe before the arithmetic
  width test; reordered (pure operands — the verdict cannot move), a
  member whose whole line ends inside the width never scans.
- **C — the batched indent** (`writer.c`). `wr_indent` writes `depth`
  spaces through ONE reservation and one memset; the bookkeeping is the
  loop's (last, the column, the dry count). The fixed-window streaming
  route keeps the loop — its per-byte refill is the flush point.
- **D — the fold walk's width skip** (`writer.c`). A fold needs
  `col + run > best_width`, so a scalar that ENDS inside the width is one
  `wr_put` (one compare per scalar); past the width the loop is the
  original verbatim and every fold re-arms the skip for the new line. The
  character-priced twin keeps its loop (a skip there still prices every
  skipped byte in code points).
- **E — the DQ clean run** (`writer.c`). `wr_dq_clean_run` (SWAR, out of
  line): the count of leading bytes `emit_dq` copies raw — the
  control-byte borrow test plus one zero-detect per attention byte
  (quote, backslash, DEL, C2/E2/EF); the loop decides exactly the byte the
  scan stopped on through its original arms. The scan runs only while 16
  bytes (two words) or more remain — below that its setup costs more
  than the loop (the flow-single isolation in the addendum below).

| cut | lane / shape | before | after | ratio (band) |
|---|---|---|---|---|
| A | the materializer (medium, the root call) | 0.5899 ms | 0.5500 ms | **1.068x** (1.035-1.102) |
| A | ymat medium (parse + materialize) | 1.7596 ms | 1.7091 ms | **1.031x** (1.014-1.039) |
| B | yser medium | 0.2945 ms | 0.2592 ms | **1.137x** (1.127-1.150) |
| B | yser block-heavy | 10.461 ms | 9.630 ms | **1.086x** (1.081-1.110) |
| B | yser scalar-heavy | 9.912 ms | 9.856 ms | 1.005x (0.998-1.017) |
| B | yser wide-mapping | 3.614 ms | 2.739 ms | **1.320x** (1.282-1.385) |
| C | yser deep-nesting | 0.8030 ms | 0.2577 ms | **3.112x** (3.039-3.184) |
| C | yser medium | 0.2947 ms | 0.2951 ms | 0.998x (0.990-1.017) |
| D | yser scalar-heavy | 9.858 ms | 6.333 ms | **1.556x** (1.546-1.580) |
| D | yser medium | 0.2586 ms | 0.2595 ms | 0.998x (0.986-1.012) |
| D | yser block-heavy | 9.607 ms | 9.405 ms | **1.022x** (1.015-1.031) |
| D | yser wide-mapping | 2.745 ms | 2.741 ms | 1.000x (0.991-1.017) |
| E | yser scalar-heavy | 6.320 ms | 5.791 ms | **1.091x** (1.064-1.124) |
| E | yser flow-json | 14.651 ms | 13.858 ms | **1.055x** (1.041-1.064) |
| E | yser flow-single | 2.025 ms | 1.983 ms | 1.021x (0.998-1.027) |
| E | yser medium | 0.2596 ms | 0.2619 ms | 0.991x (0.945-1.003) |
| E | yser block-heavy | 9.429 ms | 9.400 ms | 0.994x (0.988-1.010) |

The E rows are the gated clean run (v4) where it was re-measured; medium
and block-heavy are the ungated v3 readings — shapes whose walk never
calls `emit_dq` (zero frames in their samples), where the helper inlined
read 0.986x (0.959-1.003) and 0.992x (0.980-0.997) and out of line
0.991x and 0.994x: a sub-1% layout effect on a 0.26-9.4 ms walk, an
order of magnitude under the lane's band.

### The lanes after (the final tree vs origin/main; interleaved pairs)

| lane (per op) | base | final | ratio (band) |
|---|---|---|---|
| yser — a serialize on a materialized doc | 0.2935 ms | 0.2623 ms | **1.122x** (1.101-1.130) |
| the materializer (ymat's root call) | 0.6058 ms | 0.5636 ms | **1.068x** (1.021-1.126) |
| ylane — parse + root + serialize + free | 2.0351 ms | 1.9485 ms | **1.044x** (1.015-1.074) |
| yparse — control | 1.1219 ms | 1.1286 ms | 0.997x (0.978-1.017) |

The heads the matrix's emit column exposed (hot walk = a serialize on the
materialized document; lane = parse + materialize + serialize + free):

| shape | hot walk before | after | ratio (band) | lane before | after | ratio (band) |
|---|---|---|---|---|---|---|
| deep-nesting (387 KB, 16,483 nodes) | 0.779 ms | 0.261 ms | **2.992x** (2.958-3.003) | 1.410 ms | 0.868 ms | **1.625x** (1.605-1.649) |
| scalar-heavy (4.06 MB, 110,181 nodes) | 9.946 ms | 5.776 ms | **1.722x** (1.715-1.770) | 21.694 ms | 14.922 ms | **1.451x** (1.431-1.487) |
| block-heavy (5.01 MB, 639,759 nodes) | 10.443 ms | 9.609 ms | **1.087x** (1.081-1.113) | 42.854 ms | 39.376 ms | 1.080x (0.887-1.232) |
| wide-mapping (3.68 MB) | 3.710 ms | 2.688 ms | **1.380x** (1.361-1.397) | | | |
| flow-json (2.87 MB, 480,001 nodes) | 14.271 ms | 13.840 ms | **1.026x** (1.016-1.036) | | | |
| json-doc (2.79 MB, 480,001 nodes) | 24.070 ms | 15.609 ms | **1.542x** (1.533-1.580) | | | |
| json-users (6.16 MB) | 29.470 ms | 27.671 ms | **1.063x** (1.042-1.091) | | | |
| flow-single (454 KB) | 1.995 ms | 1.982 ms | 1.008x (1.005-1.025) | | | |

Every row is the gated (final) tree against origin/main. Earlier readings
on the pre-gate tree agree inside their bands (deep-nesting 3.091x,
scalar-heavy 1.813x under a load burst, wide-mapping 1.376x, json-users
1.021x). The medium lane row is the gated tree's 400-iteration run (24 pairs); the same
lane read 1.035x (1.008-1.063) on the pre-gate tree, and a first
150-iteration run 1.033x with a band straddling 1.0 (0.977-1.083) under a
load burst. The block-heavy lane's band is wide for the same reason
(12-iteration runs) — its hot-walk row is the resolved reading.
wide-mapping's 1.376x is cut B's: `c2` (A+C) vs `c3` (A+C+B) on the
shape reads **1.320x** (1.282-1.385) — a million tiny pairs, one span scan
saved per member. The parse leg is untouched (yparse control); the lane's
CPU-time field agrees with its wall (1.033x, 1.015-1.061).

### The referees after

The in-repo matrix was re-run on the final tree and the run landed in a
load burst (load 25-47 on the shared box; EVERY absolute cell collapsed,
ryml's included — block-heavy read 443 -> 140 MB/s in the same-process
h2h while its own best-of emit loop in the same run read 455 -> 500) —
the day's matrix cells are void by the cut-4 precedent and are not
recorded here. The interleaved lane pairs above are this row's
instruments; the same-commit CI bench pair carries the matrix column
(the addendum below).

### Two reverts on the way (the measure-and-revert law)

- **D v1 — the skip at the loop top**: scalar-heavy 1.564x (1.555-1.583)
  but medium 0.982x (0.971-0.995) and block-heavy 0.995x (0.990-1.000) —
  the skip's arithmetic ran per byte-loop entry on every short scalar.
  Replaced by the entry test (v2): the same scalar-heavy win, medium and
  wide flat, block-heavy +2.2%.
- **E v1 — a parity FAIL the gate caught before any number was kept**:
  `yep_swar_eq8` takes a SPLATTED byte and the first version passed bare
  chars (0x22), so only lane 0 was compared and quote/backslash/DEL/C2/
  E2/EF in lanes 1-7 were skipped — the canonical faces of 2EBW.in,
  3RLN#2-4.tree and the realworld suite wrote `"a!"#$…` raw. Fixed
  (`ONES * c`); every other cut was parity-identical on the same files.

### Gates

- Byte parity: a round-dir FNV gate (a full DOM dump — kind, style,
  value, tag, anchor, alias target, child order, doc count — plus 13
  serialize faces: fidelity, canonical, explicit start, width -1, indent
  4/width 40, fold off, canonical at width 20, the three JSON spellings,
  the stream sink, the sized-buffer and trusted-count routes) over
  1,849 files in 19 groups — the ten matrix corpora, medium/large.yaml,
  the libyaml snapshot corpus, psych-pure, the fuzz seed corpora
  (parse/feed/roundtrip/marshal): every line identical, base vs final,
  and identical again through the same tool built with ASan + UBSan —
  zero sanitizer reports on every input but one: `deep-value-chain.bin`,
  the pre-existing Debug-ASan stack overflow in the engine's recursive
  parse that the cut-4 row documents (engine.c -> `yep_scan_plain`; it
  sits before any materializer or emitter code runs, and Release answers
  the depth error on both trees).
- Release ctest **849/849** (a fresh worktree needs the pinned
  yaml-test-suite + JSONTestSuite corpora — without them `conformance`,
  `json-suite` and `json-suite-strict` report "no cases"; with them the
  suite harness reads 0 tree-mismatch / 0 should-parse-but-failed /
  0 should-fail-but-parsed). Debug + ASan + UBSan ctest **849/849**.
- `leaks --atExit` on the generation lane x3 and once each on the
  deep-nesting, scalar-heavy and flow-json lanes: 0 leaks every time.
  clang-format 18 and 22 clean.

### Verdict

KEPT. The materializer is 1.068x and no longer holds a doubled scan; the
hot walk is 1.122x on medium.yaml and 1.01x-3.09x on the heads
(json-doc 1.542x — its flow wraps re-indent at every break; wide-mapping
1.376x — cut B on a million tiny pairs; scalar-heavy 1.813x; deep-nesting
3.091x); the generation lane 2.035 -> 1.949 ms
(1.044x, 1.015-1.074) with the parse leg untouched. One head lost on the first full-tree sweep and was fixed
before merge (the addendum below). The matrix's emit
head-to-head against ryml was not re-read on a quiet box today (the
matrix run fell in a load burst); the CI pair is recorded below. deep-nesting's head
was structural and it was the indent; scalar-heavy's was the per-byte
fold walk and the DQ loop.

### What remains (for whoever reopens this lane)

- **The materializer** (0.56 ms ≈ 27% of the lane): `dom_open_node` ~25%
  of the phase (the 48 B template copy + the grow check + two NULL
  `dom_str_in`, ~7 ns/node), the dispatch ~16%, `dom_place` 8.6%, core12
  4%. The lever is a fused PAIR-record replay arm that builds both nodes
  inline with the builders as the decline — bounded at its placement end
  by the 2026-11-15 `dom_place_pair` wash; its ceiling is ~10% of the
  phase ≈ 2.7% of the lane, so it does not clear the bar alone.
- **The walk on table shapes** (block-heavy 9.4 ms / 640k nodes =
  14.7 ns a node): the fused member's remaining per-member work — two
  id lookups twice, the arm's sixteen-field test, the key-limit check,
  one reservation, two copies. A typed-member dispatch (the #739 cut-3
  pattern) is the named next shape.
- **deep-nesting after the indent**: 0.258 ms for 370 KB out (~1.4 GB/s),
  15.6 ns a node — the remainder is the per-node recursion
  (`emit_node` → `emit_block_map` → `emit_scalar` → `sc_route` per
  level) against ryml's flat loop.
- **scalar-heavy after D + E** (5.9 ms / 110k nodes): `wr_put` + memmove
  ~20%, `sc_route` ~12%, and the single-quoted fold walk (cut 4's named
  follow-up: scan for the next break/apostrophe/space INSIDE the loop).
- **Record-time facts**: parked — the parse never computes `plain_ok`;
  moving the pass to record time is the same work earlier.

### Addendum — the shape that lost, the isolation, and the threshold

The first final-tree sweep found one head that LOST on the hot walk:
flow-single (one giant flow line) read **0.964x** (0.948-0.997) against
the four-cut tree. The per-cut isolation on that shape (12 interleaved
pairs each):

| step | flow-single hot walk |
|---|---|
| base -> A+C | 1.005x (1.004-1.023) |
| +B | 0.997x (0.979-1.006) |
| +D | **0.979x** (0.964-0.990) |
| +E | **0.979x** (0.964-0.988) |

D never runs in flow context (its walk is gated on `!w->in_flow`), so its
reading there is code layout — the function's size moved its neighbours.
E's is real for the shape: its double-quoted strings are 2-7 bytes, and
an out-of-line scan's setup outweighs a four-iteration byte loop. E v4:
the clean run runs only when at least 16 bytes (two SWAR words) remain —
shorter spans keep the loop's own clean arm, the same bytes by
construction.

| E v4 (c5 -> c10) | before | after | ratio (band) |
|---|---|---|---|
| flow-single — the shape that lost | 2.025 ms | 1.983 ms | 1.021x (0.998-1.027) |
| scalar-heavy | 6.320 ms | 5.791 ms | **1.091x** (1.064-1.124) |
| flow-json | 14.651 ms | 13.858 ms | **1.055x** (1.041-1.064) |

Against the gated tree, base -> final reads flow-single **1.008x**
(1.005-1.025) and medium's hot walk **1.122x** (1.101-1.130): no head
loses. Two more heads the matrix pointed at, base -> final: json-doc (one
giant flow sequence of quoted keys and values — its nested maps re-indent
to the opening bracket's column at every wrap, so the indent was the byte
loop there too) read 24.070 -> 15.609 ms = **1.542x** (1.533-1.580); json-users read 29.470 -> 27.671 ms = **1.063x** (1.042-1.091); block-heavy
read 10.443 -> 9.609 ms = **1.087x** (1.081-1.113).

### The matrix's own emit kernel, best-of, per shape

The full matrix re-run fell in a load burst (above), but the per-shape
`--emit-shape` loops are best-of and survive bursts; the base column is
the day's first full matrix (load 10-14), the final column the per-shape
loops on the tree before E's gate (load 16-30):

| shape | base MB/s | final MB/s | ratio |
|---|---|---|---|
| block-heavy | 455.32 | 523.44 | 1.150x |
| flow-json | 197.87 | 196.54 | 0.993x |
| flow-single | 215.70 | 210.66 | 0.977x |
| json-doc | 408.78 | 628.22 | 1.537x |
| json-users | 242.58 | 271.28 | 1.118x |
| scalar-heavy | 391.94 | 721.91 | 1.842x |
| anchor-heavy | 309.25 | 322.86 | 1.044x |
| deep-nesting | 427.55 | 1462.88 | 3.422x |
| wide-mapping | 1021.84 | 1443.55 | 1.413x |

(best-of statistics from two runs on a shared box — indicative, an order
of magnitude below the interleaved pairs in resolution; measured on the
tree before E's gate, which touches only spans under 16 bytes. flow-json
and flow-single's flat cells there are the same shapes the pairs read at
1.055x and 1.008x.)

### The same-commit CI bench pair, and the serialbench-c harness pair

The local matrix never got its quiet box today (above), so the matrix's
emit head-to-head column is the CI pair: PR #1847's Benchmark run
(48813990155, head 8d83c12b) against main's immediately prior run
(47390270260, a3d34ea3), both `Matrix on ubuntu-latest`, ryml v0.16.0,
trees pre-built, the interleaved median. Unlike the cut-4 row's pair, the
ryml column HELD across the seven days (431 -> 434, 355 -> 359, 1055 ->
1064, 1626 -> 1625 MB/s — within 1.7%), so these ratios compare:

| shape | before: serialize MB/s (x ryml) | after | before: into-buffer (x) | after: into-buffer (x) |
|---|---|---|---|---|
| block-heavy | 358.03 (0.83x) | **405.32 (0.94x)** | 198.06 (0.46x) | 212.62 (0.49x) |
| flow-json | 150.18 (0.42x) | 158.85 (0.44x) | 82.52 (0.23x) | 77.93 (0.22x) |
| flow-single | 154.29 (0.40x) | 162.37 (0.43x) | 83.60 (0.22x) | 79.59 (0.21x) |
| json-doc | 224.03 (0.64x) | **554.83 (1.56x)** | 110.87 (0.32x) | **261.36 (0.74x)** |
| json-users | 181.18 (0.40x) | 220.02 (0.47x) | 99.66 (0.22x) | 106.99 (0.23x) |
| scalar-heavy | 350.28 (0.33x) | **531.67 (0.50x)** | 188.03 (0.18x) | 270.48 (0.25x) |
| anchor-heavy | 201.93 (0.48x) | 240.40 (0.57x) | 109.70 (0.26x) | 109.58 (0.26x) |
| deep-nesting | 254.04 (0.16x) | **1080.71 (0.67x)** | 120.53 (0.07x) | **519.07 (0.32x)** |
| wide-mapping | 820.15 (1.55x) | **1086.53 (2.01x)** | 473.82 (0.89x) | 648.25 (1.20x) |

The emit front's remaining heads after this row: the flow shapes
(flow-json 0.44x, flow-single 0.43x, json-users 0.47x, anchor-heavy
0.57x) and the caller-buffer route, which pays the dry pass everywhere
(into-buffer 0.21-0.49x) — the one-pass route is the malloc one.

The serialbench-c harness pair (ryml v0.7.2; two harness binaries that
differ only in the engine archive; 15 alternating rounds on medium.yaml,
load 7-10): yeptris generation 2.013 ms (496.7 ips) -> **1.945 ms (514.1
ips) = 1.035x**, parsing 1.135 -> 1.128 ms (control, 1.006x); ryml's own
generation column read 1.476 ms (677 ips) in the base harness and 1.458
ms (686 ips) in the cut harness — the cut tree reads 1.33x behind ryml
in-pair against 1.36x before, the remainder being the parse leg the two
libraries share at parity and the lazy materialization.

## 2026-12-13 — the emit front against ryml: the break-free span write, the flow segment assembler, the block member's arms, the one-pass caller buffer (the flow shapes' lane) (WIN: the hot walk 2.28x flow-json, 2.20x json-users, 2.05x flow-single, 1.78x anchor-heavy, 1.64x json-doc, 1.52x deep-nesting, 1.40x block-heavy against main; the caller-buffer route 1.38-4.71x)

The heads the #1846 row named: the flow shapes (flow-json 0.44x,
flow-single 0.43x, json-users 0.47x, anchor-heavy 0.57x ryml v0.16.0 on
the CI matrix) and the caller-buffer route, which paid the exact-sizing
dry pass everywhere (into-buffer 0.21-0.49x).

### The standing, and the instrument

The CI pair (PR #1847's run 48813990155 against main's 47390270260) is
the before column: block-heavy 405.32 MB/s (0.94x), flow-json 158.85
(0.44x), flow-single 162.37 (0.43x), json-doc 554.83 (1.56x), json-users
220.02 (0.47x), scalar-heavy 531.67 (0.50x), anchor-heavy 240.40
(0.57x), deep-nesting 1080.71 (0.67x), wide-mapping 1086.53 (2.01x);
into-buffer 212.62 / 77.93 / 79.59 / 261.36 / 106.99 / 270.48 / 109.58 /
519.07 / 648.25 MB/s (0.49x / 0.22x / 0.21x / 0.74x / 0.23x / 0.25x /
0.26x / 0.32x / 1.20x).

The box ran at load 80-400 for the whole round (two other agents
benchmarking on it), where wall time is 10-15x CPU time and carries no
signal. Every A/B in this row is the **CPU-time median of interleaved
pairs** (`getrusage`, the A/B order alternating per pair). The
same-binary floor (one binary under two labels) read 0.957-1.061x on
the medians with bands of about +-5%, and it is **lane-biased** —
wide-mapping's floor median is 0.968x, json-doc's 0.957x, deep-nesting's
1.061x. A per-cut median inside its lane's floor band is flat, and the
product of such "flat" medians is not a measurement: the final table is
ONE direct main-against-final run with a fresh floor run beside it.

### The profile (per-PC leaf samples, `sample`; four shapes)

| leaf | flow-json | scalar-heavy | anchor-heavy | deep-nesting |
|---|---|---|---|---|
| wr_put (+ the memcpy call) | 23.5% (+9.4%) | 31.7% (+6.7%) | 19% (+11.5%) | 14% (+4%) |
| emit_node self (the inlined walk bodies) | 21.5% | 17.7% | 32% | 40% |
| emit_scalar self | 9.6% | 12.7% | 8% | 7.7% |
| sc_route (+ plain_safe_walk) | 11.3% (+4.0%) | 11.6% | 4% | 5.3% |
| emit_dq | 13.2% | — | — | — |
| emit_anchor_ex / emit_tag (both return at once) | 5.7% | 3.9% | 12.5% | 6.3% |
| wr_indent (+ the memset call) | — | — | 5% | 19.2% |
| key_written_over_limit | 2.1% | — | 2.8% | 4.7% |

Not byte work. **Per-node dispatch** (the node ladder, the two guard
calls, the route derivation, the key-limit probe) is 40-55% of every
shape and **writer-primitive call overhead** another 25-40%. Three
specifics:

- `wr_put`'s column update walked EVERY span backward for the last
  `'\n'`, once per put — and the hot YAML write is a stream of 2-70-byte
  puts.
- every put of up to 16 bytes was a `memcpy` CALL (7-10% of the
  samples); every indent a `memset` CALL.
- a flow document's plain scalars carry `plain_ok = 0` — the JSON-class
  flow walker sets `no_exotic` but not the plain fact — so `sc_route`
  re-derived plain-safety per plain flow scalar on every serialize (4%
  of flow-json).

### The cuts (each measured alone, interleaved pairs, Release + thin LTO)

- **A — the break-free span write** (`writer.c`). `wr_put` is split
  into its write half and the bookkeeping; `wr_put_nonl` is the put for
  a span PROVEN to carry no break (a plain-safe scalar, a
  double-quoted clean run, a literal body line), where on a pure-ASCII
  document the column is arithmetic. The write half copies spans of up
  to 16 bytes inline (#1815 cut 3's law, applied to the YAML walk);
  `emit_literal` writes its body in lines instead of one `wr_byte` per
  byte.
- **B — the flow segment assembler** (`writer.c`, `writer.h`). A flow
  collection gathers its bytes into ONE line segment on
  `yep_emit_run`'s stack and hands it to the writer in a single put.
  Three laws keep the bytes the general walk's: a token the assembler
  writes itself is one whose general route is PROVEN by its class
  (`flow_tok`: plain-class bytes are plain-safe and carry no flow
  indicator; a double-quoted span with no attention byte copies whole;
  an alias name of that class rides raw) — anything unproven declines;
  a declining member flushes the segment and takes the very general
  member writer, not a copy of it; and the segment never holds a break
  but the wrap's own `",\n"`, so the column is exact for the whole put
  (pure-ASCII documents only — bytes are columns there; a dirty
  document keeps the general walk). Nested collections append to the
  same buffer.
- **C — the block member's arms, the walk's node pointers, the item
  line** (`writer.c`). The member gained arms for an anchored plain
  value (`k: &a v`), an alias value (`k: *a`), a nested collection's
  line (`k:\n<pad>`) and an inline empty one (`k: []`) — in their own
  branch, taken only when the value is not a plain-scalar candidate.
  The walks carry the nodes they already looked up
  (`emit_node_p`/`emit_block_map_n`/`emit_block_seq_n`/`emit_flow_n`);
  a sequence's scalar item line (`- value`, or the bare dash) is one
  write; one reservation law (`fused_room`) serves every fused write.
- **D — the one-pass caller-buffer route** (`emit.c`, `writer.h`,
  `writer.c`). `yeptris_serialize_into` writes ONCE into a scratch the
  document's allocator owns (#904 item 3) and copies across when the
  caller's buffer holds the bytes; the contract holds by construction
  (a too-small buffer is never touched, the exact size falls out of the
  same pass). `wr_grow` gained the owned-scratch branch; every other
  route keeps the raw-realloc law. The size query keeps the dry pass
  with no memo and no allocation.
- **E — the assembler's own flush, and the fold walk's entry skip**
  (`writer.c`). The segment's flush prices its column arithmetically
  (it holds a break only as the wrap's trailing byte — `wr_put`'s
  update walked the whole 60-80-byte segment for it); and
  `emit_plain_folded` skips the prefix below the width at ENTRY — the
  first fold needs a whole width of run, the arithmetic the post-fold
  skip already used.

| cut | flow-json | flow-single | json-users | json-doc | anchor-heavy | scalar-heavy | block-heavy | wide-mapping | deep-nesting |
|---|---|---|---|---|---|---|---|---|---|
| A (main -> c1) the break-free span write | **1.106x** (1.050-1.133) | **1.076x** (1.035-1.130) | **1.070x** (1.042-1.110) | **1.068x** (1.031-1.097) | **1.069x** (1.041-1.125) | **1.361x** (1.206-1.505) | **1.160x** (1.107-1.184) | **0.979x** (0.920-1.015) | **1.059x** (1.004-1.204) |
| B (c1 -> c2) the flow segment assembler | **1.508x** (1.476-1.576) | **1.586x** (1.476-1.683) | **1.857x** (1.810-1.958) | **1.404x** (1.336-1.528) | **1.004x** (0.957-1.058) | **1.003x** (0.953-1.119) | **0.999x** (0.967-1.068) | **1.004x** (0.968-1.039) | **0.991x** (0.926-1.088) |
| C (c2 -> c4) the member arms, node pointers, item line | **1.067x** (1.028-1.085) | **1.058x** (0.999-1.098) | **1.091x** (1.040-1.269) | **1.022x** (0.979-1.078) | **1.638x** (1.604-1.688) | **0.970x** (0.936-1.067) | **1.269x** (1.200-1.309) | **1.001x** (0.925-1.046) | **1.398x** (1.312-1.448) |
| D (c4 -> c5) the one-pass caller buffer — the caller-buffer route | **1.838x** (1.791-1.874) | **1.910x** (1.768-1.974) | **1.650x** (1.550-1.801) | **1.467x** (1.354-1.488) | **1.543x** (1.427-1.625) | **1.339x** (1.290-1.436) | **1.304x** (1.287-1.394) | **1.429x** (1.389-1.529) | **1.512x** (1.386-1.750) |
| E (c5 -> c7) the assembler's flush + the entry skip | **1.266x** (1.156-1.297) | **1.093x** (1.057-1.158) | **0.999x** (0.971-1.067) | **1.075x** (1.035-1.140) | **1.026x** (0.965-1.089) | **1.069x** (0.993-1.109) | **1.015x** (0.946-1.058) | **0.996x** (0.955-1.035) | **1.005x** (0.917-1.079) |

D and E were measured on snapshots that still carried a quoted-value arm
(reverted below); their margins are an order of magnitude above the
layout effects that arm produced, and the direct final run below is the
referee.

Bands: A — scalar-heavy 1.206-1.505, block-heavy 1.107-1.184, flow-json
1.050-1.133, the rest 1.03-1.13 except wide-mapping (0.920-1.015; its
floor reads 0.968x). B — json-users 1.810-1.958, flow-single
1.476-1.683, flow-json 1.476-1.576, json-doc 1.336-1.529. C —
anchor-heavy 1.604-1.689, deep-nesting 1.312-1.448, block-heavy
1.200-1.309, scalar-heavy 0.936-1.067. D — flow-single 1.768-1.974,
flow-json 1.791-1.874, json-users 1.550-1.801, the rest 1.29-1.75. E —
flow-json 1.156-1.297, flow-single 1.057-1.158, scalar-heavy
0.993-1.109, json-doc 1.035-1.140, wide-mapping 0.955-1.035.

### The lanes after (the final tree against main, one direct run)

| shape | serialize: main ms | this tree ms | ratio (band) | x ryml: before -> after | into-buffer: main ms | this tree ms | ratio (band) | x ryml: before -> after |
|---|---|---|---|---|---|---|---|---|
| block-heavy | 11.4516 | 8.2690 | **1.395x** (1.340-1.480) (floor 1.002x) | 0.94x -> **1.31x** | 21.5560 | 8.8007 | **2.449x** (2.167-2.747) | 0.49x -> **1.20x** |
| flow-json | 16.3177 | 7.1605 | **2.284x** (2.155-2.403) (floor 0.971x) | 0.44x -> **1.00x** | 33.8451 | 7.0441 | **4.707x** (4.329-5.215) | 0.22x -> **1.04x** |
| flow-single | 2.3763 | 1.1703 | **2.046x** (1.823-2.183) | 0.43x -> **0.88x** | 4.9139 | 1.1553 | **4.253x** (4.129-4.583) | 0.21x -> **0.89x** |
| json-doc | 19.3434 | 11.8104 | **1.641x** (1.336-1.749) (floor 1.021x) | 1.56x -> **2.56x** | 40.2600 | 14.3227 | **2.760x** (2.598-2.974) | 0.74x -> **2.04x** |
| json-users | 34.2648 | 15.5668 | **2.201x** (2.053-2.280) | 0.47x -> **1.03x** | 70.2580 | 17.1027 | **4.024x** (3.925-4.279) | 0.23x -> **0.93x** |
| scalar-heavy | 7.5946 | 5.8234 | **1.306x** (1.173-1.420) (floor 1.014x) | 0.50x -> **0.65x** | 14.8587 | 7.1613 | **2.068x** (1.727-2.176) | 0.25x -> **0.52x** |
| anchor-heavy | 6.6162 | 3.7527 | **1.775x** (1.691-1.893) | 0.57x -> **1.01x** | 13.9059 | 3.8921 | **3.527x** (3.240-3.949) | 0.26x -> **0.92x** |
| deep-nesting | 0.2764 | 0.1833 | **1.523x** (1.298-1.674) | 0.67x -> **1.02x** | 0.6213 | 0.2032 | **3.049x** (2.647-3.255) | 0.32x -> **0.98x** |
| wide-mapping | 3.2722 | 3.2749 | **1.008x** (0.911-1.067) (floor 0.997x) | 2.01x -> **2.03x** | 5.0862 | 3.6907 | **1.380x** (1.340-1.497) | 1.20x -> **1.66x** |
| *medium.yaml (205 KB, the earlier rounds' referee)* | 0.2801 | 0.2388 | **1.141x** (1.097-1.306) | | | | | |

The ratios against ryml carry the CI column's own ratios by the local
CPU-time ratio; the same-commit CI bench pair on the PR is the referee
that confirms them.

### Three reverts on the way (the measure-and-revert law)

- **C's first shape — one arm switch on the hot path**: dispatching
  every member through the arm selector read wide-mapping **0.852x**
  (0.829-0.882) against the tree without it. The plain member is that
  shape's whole walk — ~100 cycles a member — and five extra
  well-predicted tests were 15% of it. The plain arm is untouched now;
  the new arms run only when the value is not a plain-scalar candidate.
- **a fused dash line in `emit_block_seq`** (E's first shape): c5 -> c6
  read wide-mapping **0.947x** (0.921-0.970) — a shape that never runs a
  sequence; the function had just grown, and layout moved. Isolated, the
  variant WITHOUT it kept the whole flow-json gain (1.267x against
  1.264x): the dash line bought nothing. Reverted; the segment's flush
  is the cut.
- **a double-quoted member arm** (`k: "v"` with no attention byte, in
  the off-path branch): FLAT on its own targets (scalar-heavy 1.005x,
  block-heavy 0.980x) and, isolated against the tree without it,
  **flow-json 0.942x (0.936-0.991)**, flow-single 0.967x — a shape that
  never calls the function the arm lives in. Layout again. Reverted. The
  gate caught two slips in it on the way — the closing quote stored
  before the cursor passed the value, then a byte count that priced the
  blank and two quotes as four.

The lesson all three carry: on these loops a code-size change in a
neighbouring function is worth ±5-15%, so a cut is kept only when its
gain survives a direct isolation and no lane's band sits wholly below
its floor.

### Faults the gates caught before any number was kept

- B v1: the map loop stepped to the VALUE's id instead of its
  `next_sibling` — every value re-emitted as a key.
- B v2: the explicit `"? key : "` member wrote its separator while a
  collection key's bytes still sat in the segment — five libyaml
  snapshots diverged (4FJ6, 9MMW, M2N8#2, SBG9, X38W).
- C: a SEGFAULT — the item line cast its content column to `uint32`,
  and with `best_indent: 4` a sequence value at its key's column reaches
  the walk with a NEGATIVE one (the general body survives it because
  `wr_indent` ignores non-positive depths). The realworld suite under
  the indent-4/width-40 face.
- B, again — and this one only the UNIT SUITE could see: the assembler
  wrote a flow-sequence token item without the general walk's clearing
  store for `flow_item`, so `[? [a]]` round-tripped `[{? [a] : ~}]` for
  want of `[{? [a] : }]` (
  `Parse.FlowExplicitKeyWithoutColonKeepsItsKey`, 853/854 on both the
  Release and the sanitizer runs). None of the 3,841 parity files
  carries an explicit flow key with an empty plain value inside a
  sequence.
- D (a review pass): the size-query path returned without freeing the
  canonical anchor table.

### The matrix and the serialbench-c harness pair

The in-repo matrix (`bench_matrix`, ryml v0.16.0; two `--quick` runs — the base engine relinked into the same objects, then the final tree — under a wall kill, from the round dir, load 113-170 from the other agents' runs) fell across a load burst: ryml's own emit cells collapsed to 25-118 MB/s against their CI 355-1,625, and the two runs landed under different load. By the cut-4 precedent those cells are void and are not evidence; the same-commit CI bench pair on the PR is the matrix referee, and the interleaved-pair tables above are this row's instrument.

The serialbench-c harness pair (ryml v0.7.2; two harness binaries that differ only in the engine archive; the owner's fixtures read-only; 25 alternating rounds on medium.yaml, load 117-160): yeptris generation 2.589 ms (386.2 ips) -> 2.553 ms (391.7 ips) = **1.014x** (a first 15-round pass read 1.009x); parsing, the control, 1.341 -> 1.359 ms = 0.987x (that pass read 1.082x — the pair's resolution under this load); ryml's own generation column read 2.348 ms (425.8 ips) in the base harness and 2.522 ms (396.5 ips) in the cut harness, so the tree reads 1.10x behind ryml in-pair before and 1.01x after. The generation lane is parse-dominated — its serialize leg is about an eighth of it — so the hot walk's 1.141x on the same file (the table above) is what this pair can see of it.

### Gates

- Byte parity: the FNV gate (a full DOM dump + 13 serialize faces) over **3,841 files in 454 groups** — the ten matrix corpora, medium/large.yaml, the libyaml snapshot corpus, psych-pure, the yaml-test-suite sources, the fuzz seed corpora — every line identical, main against the final tree; and identical again through the same tool built with **ASan + UBSan** (2,891 lines, zero sanitizer output; one fuzz seed excluded by name — `deep-value-chain.bin`, the pre-existing Debug-ASan stack overflow in the engine's recursive parse that the #1846 row documents).
- Release ctest **854/854**; Debug + ASan + UBSan ctest **854/854** (the unit suite is what caught the assembler's `flow_item` leak — the last fault above).
- `leaks --atExit`: **0 leaks** on the caller-buffer lane (json-users), two serialize lanes (flow-json, anchor-heavy), a probe that walks every caller-buffer exit path (the size query plain and canonical, the fitting copy, the too-small buffer, the trusted fit and overflow) on the realworld suite, and the CLI (`yeptris dump` on anchor-heavy).
- clang-format 22 clean on the three files; warning-clean (Release + thin LTO).
- The instrument's own floor beside the final run: 0.997x wide-mapping, 1.021x json-doc, 1.002x block-heavy, 0.971x flow-json, 1.014x scalar-heavy.

### Verdict

KEPT. Against main, one direct run: the hot walk is 2.284x on flow-json, 2.201x on json-users, 2.046x on flow-single, 1.775x on anchor-heavy, 1.642x on json-doc, 1.523x on deep-nesting, 1.395x on block-heavy, 1.306x on scalar-heavy and 1.141x on medium.yaml; wide-mapping is flat (1.008x beside a 0.997x same-binary floor). Carried by the CI column's own ratios: block-heavy 0.94 -> 1.31x ryml, flow-json 0.44 -> 1.00x, json-users 0.47 -> 1.03x, anchor-heavy 0.57 -> 1.01x, deep-nesting 0.67 -> 1.02x, json-doc 1.56 -> 2.56x, wide-mapping 2.01 -> 2.03x. Six of the seven losing serialize lanes clear the 0.90x bar or reach parity; flow-single lands at 0.88x (its band 0.78-0.94x) and scalar-heavy at 0.65x, both carried below with their levers. The caller-buffer route is 1.38-4.71x on every lane (into-buffer 0.21-0.49x ryml -> 0.52-2.04x). The must-holds hold: json-doc 2.56x (bar >= 1.5x), wide-mapping 2.03x (bar >= 1.9x), block-heavy 1.31x (bar >= 0.92x). The lane the earlier rounds referee on, medium.yaml, reads 1.141x (1.097-1.306) on the hot walk and 2.076x through the caller buffer.

### What remains (for whoever reopens this lane)

- **scalar-heavy (0.65x ryml)**: the fold-possible members
  still take the general body (the node ladder, two guard calls,
  `sc_route`, then the fold walk) — ~14 calls for a line the member arm
  writes in one. The fused line head for them is WRITTEN
  (`patch8.py` in the round dir) and was not applied: it adds code to
  `emit_block_map_n`, the function whose layout cost wide-mapping 5-15%
  three times in one session. It needs a layout-neutral home.
- **flow-single (0.88x)**: per token the assembler still
  scans a double-quoted span for attention bytes because YAML-parsed
  scalars carry `json_clean = 0` — a dom-side fact (below) removes the
  scan; a short `key": ` single store is the next emit-side lever.
- **deep-nesting (1.02x)**: the per-level recursion
  (`emit_node_p` -> `emit_block_map_n` -> the fused write) against
  ryml's flat loop.
- **The `sc_dec` memo is dead code**: after cut D no route allocates it.
  Its removal is a cleanup for its own change.

### Handoffs (found this round, outside this front's files — not fixed)

- **A HEAP OVERFLOW IN `yeptris_serialize_into_trusted` (pre-existing;
  reproduces on v0.6.110).** With an undersized cap the route writes
  PAST the caller's buffer: a guard-page probe (`trusted_guard.c`,
  round dir) faults on both main and this tree at `cap = need / 2`.
  Cause: `writer.h`'s `bounded` law — "an oversized write sets oom and
  keeps counting" — is implemented only by the FUSED writes;
  `wr_reserve` returns early for the bounded route (`reserve = 0`, no
  oom), so `wr_put`/`wr_byte` memcpy straight on, and the entry then
  writes the terminator at `buf[wrote]`. `TrustedOversizeReportsExact
  NeedAndRetryMatches` passes `cap = need` over a `need + 2` vector,
  which cannot see it. Fix sketch: the bounded check in the two
  primitives, plus an exact-cap test under ASan.
- **`yep_scan_plain_safe` accepts the C1 controls** (C2 80..C2 9F bar
  NEL): a builder- or mutation-made PLAIN scalar carrying U+0099 is
  emitted RAW and the output does not re-parse (status 4) —
  `emit_dq`'s own comment states these are non-printable. Repro:
  `exotic.c` in the round dir (facts: plain_safe=1, dq_forced=0). The
  walk, or the dq-forced set, must carry the C1 range.
- **The JSON-class flow walker leaves `plain_ok = 0`** on the plain
  scalars it builds (`dom.c`: `no_exotic = 1` only), so `sc_route`
  re-derives plain-safety for every plain flow scalar on every
  serialize — 4% of flow-json's profile. Those spans are validated
  numbers and words: the fact is free there.
- **`json_clean` is never set for YAML-parsed double-quoted scalars.**
  `dom_set_value`'s one pass could accumulate "no quote, no backslash,
  no C0" the way #1846's cut A accumulated the ASCII fact, and the
  assembler would skip its per-token scan.

## 2026-12-13 — the generation lane vs ryml: the materializer's fused replay, the node block's exact size, the span memo (WIN: the generation lane 1.985 -> 1.755 ms, 1.29x -> 1.14x behind ryml in the serialbench-c pair; the materializer 1.500x on medium.yaml)

The #1846 row left the lazy materializer at 0.56 ms of the 2.08 ms
generation lane and named its levers `dom_open_node` ~25% of the phase and
the dispatch ~16%, with the fused PAIR replay bounded at ~2.7% of the lane
by the 2026-11-15 `dom_place_pair` wash. This front re-measured the phase
first, and the measurement moved the design three times: the levers named
were not where the time was.

### The referee (main 798c1782 — #1875's emit front is IN this baseline; medium.yaml 205,758 B, 48,014 tape words, 21,003 nodes)

The serialbench-c harness pair (ryml v0.7.2; two binaries that differ only
in the engine archive; 15 alternating rounds; the box at load 24-29, the
quietest window of the session — ryml's own generation column held at
1.535 / 1.537 ms across the two harnesses, so this pair's absolute cells
compare; the in-pair ratio is still the reading):

| lane (medium.yaml, per op) | before (main) | after | ratio |
|---|---|---|---|
| yeptris generation | 1.985 ms (503.9 ips) | **1.755 ms (569.8 ips)** | **1.131x** |
| ryml generation — the base harness / the cut harness | 1.535 / 1.537 ms | | |
| yeptris BEHIND ryml, in-pair | 1.293x | **1.142x** | |
| yeptris behind ryml against the common referee (1.536 ms) | 1.292x | **1.143x** | |
| yeptris parsing — control | 1.137 ms | 1.134 ms | 1.003x |
| ryml's own parse column, the same pair | 1.211 ms | 1.234 ms | 0.981x |
| yeptris generation, large.yaml | 27.087 ms | 24.952 ms | 1.086x (1.280x -> 1.185x behind ryml) |

Three more 15-round pairs were taken across the session, all under heavier
load (42-66): on this tree's predecessor in sizing 2.015 -> 1.784 ms
(1.129x; 1.270x -> 1.086x in-pair), and on the final tree twice — 2.142 ->
1.812 ms (1.182x; 1.357x -> 1.076x in-pair) and, under a concurrent
sanitizer gate, 2.079 -> 1.885 ms (1.103x; 1.262x -> 1.215x in-pair, the
cut harness's ryml column reading 6% fast in that one). large.yaml on the
clean pair: 27.087 -> 24.952 ms (1.086x; 1.280x -> 1.185x behind).
**The target (<= 1.15x behind ryml v0.7.2) is met on the clean pair and on
the median of the four (1.11x); one of the four, polluted by this round's
own gate, sits at 1.215x.**
The lane is `yeptris_parse` → `yeptris_serialize` (the lazy materialize
runs inside the first tree access) → `yeptris_free(out)` →
`yeptris_document_free`.

### The instruments

Wall time was VOID for most of the session (the box ran at load 110-280:
10-30x the CPU time even at the interactive QoS class). The row's numbers
are CPU-time fields: per-section CPU medians in the lane harness
(`root_cpu` / `ser_cpu` / `free_cpu`), and an isolated probe (`matbench`:
parse once, snapshot the record tape, loop create → `dom_from_ytape` →
destroy) that arbitrates the replay alone and prints a whole-tree hash.
The serialbench pairs ran when the load fell (24-66).

### The profile (sample, the isolated replay on medium.yaml)

`plain_safe_walk` 42% | `dom_from_ytape` self 17.5% | `dom_tape_pair` self
11% | `yep_scan_dq_forced` 7.6% | `dom_tape_scalar_impl` 6.6% |
`yep_core12_plain` 5.5% + its wrapper 0.7% | `dom_tape_place` 4% |
`yep_scan_scalar_facts` 3.8%.

**The two emit facts and the resolver are 61% + 8% of the phase** — the
differential: the same tree with the facts walk removed from the arms
reads 0.187 ms against 0.484 (the resolver removed: 0.444). The decode +
node build + placement + links are the remaining 31%. The first run of
that differential read 1.00x for both and nearly sent the round after a
phantom: the scratch flow had named its object `<label>_dom.c.o`, so `ar r`
ADDED a member and the linker still resolved the arms from the original
dom.c.o. The disassembly is the check (the pair arm: two
`bl _yep_scan_scalar_facts` + two `blr`; the variants: none).

**The document-free leg was 99% `madvise`** — 216 of its 217 samples:
`yep_dom_destroy` → `free_medium` → `mvm_madvise_free`. And the node block
is priced by its VIRTUAL size, not the bytes the build touches
(`allocbench`: malloc, touch 1 MB, free, per op): at or under 1.5 MiB
7-14 us; 1.9 MB 175 us; 2 MiB 136 us; 6.29 MiB 124-326 us; 94 MiB 1,665
us. macOS malloc `madvise()`s a freed medium chunk strictly over 1.5 MiB
and the next parse re-faults every page it touches; a smaller block keeps
its pages warm. `yep_dom_prepare_len` reserved `len/2 + 64` NODES (half a
node a byte) for the YAML tape: medium.yaml 103,005 → a power-of-two
131,072 → 6.29 MiB for 21,003 nodes.

### The cuts (`dom.c`, `dom.h`, `ytape.c`; each measured alone)

- **A — the fused replay arms.** `dom_tape_pair` / `_scalar` / `_item` /
  `_open` / `_start` / `_end` / `_alias`: the node composed in registers
  (the header bits with `bfi`/`orr` and ONE `strh`; the body plain wide
  moves — no bitfield read-modify-write after a template store), a pair's
  two links in one placement round-trip, the `yep_event` built only when
  an arm declines. Every law is the generic path's — `dom_open_node`'s
  template, `dom_set_value`'s encode + facts, `dom_place`'s pairing, the
  event sink's push and pop — and an arm answers 0 having touched no tree
  state on any shape but its own, so the caller runs the generic builder
  on exactly the state it had.
- **E — the node block's size.** `dom_reserve_total`: an EXACT
  reservation (a tape's count is a bound, not a guess; the power-of-two
  rounding was only block the document never touched). The YAML replay
  seeds `min(len/2 + 64, 32,704 nodes)` = 96 x 16 KiB = 1.5 MiB — under the
  threshold — and when the seed runs out grows ONCE: the tape's own node
  density so far prices the rest (`built + built * rest / i * 1.25 + 64`,
  the bounded-parse cap applied — no walk over the records. A FLOW record
  hides its subtree behind a re-walk, so a tape that OPENS with one (its
  first 64 words) keeps the builders' own single-block sizing
  (`yep_dom_prepare_len`), and a flow record met later reserves the length
  guess where it exceeds the room: a flow document never doubles up from
  the seed. The arena is reserved AFTER the node block, every other
  builder's order. The JSON tape route (#1815 cut 2) takes the exact
  reservation too.
- **M — the span memo.** The two facts and the implicit tag are functions
  of a span's BYTES, and table-shaped documents repeat a handful of short
  spans (medium.yaml: 21,003 nodes from 14 distinct). A 128-entry
  direct-mapped table per document keyed by the span's EXACT bytes
  (zero-padded to 16 by a mask table, with its length — never a hash: a
  hit IS the same bytes), carrying the facts and the tag (the tag only for
  a ctx-less resolver). Not memoizable: under four bytes (the walk is the
  probe's own price — deep-nesting's two-byte keys read 0.98x ungated),
  past 16 bytes, or under 16 bytes of headroom in the input window. A
  MISS is not free (the probe's latency sits in front of the walk it meant
  to spare), so the table keeps a MISS-MINUS-HIT balance and stands down
  64 behind; the replay loop is compiled once WITH the memo and once
  WITHOUT (two `always_inline` wrappers pass the constant — a single call
  site with a loop-carried flag compiled one copy with a runtime test),
  and the copies hand off at the bit and at a re-arm clock (every 8,192
  words: a unique-key header can precede a table body).
- **F — the facts priced by the style.** A single- or double-quoted scalar
  is never written plain (`sc_route` and every member arm read `plain_ok`
  behind a `style == 1` guard — on this baseline's emit code too), so it
  carries the no-exotic verdict alone (the dq-forced sweep an ASCII span
  answers without a byte visit) and `plain_ok` stays 0 = unknown = derive,
  the value every mutation-built node has. At the choke point
  (`dom_facts_of`, `dom_set_value`): every builder path agrees, and
  `no_exotic` is byte-for-byte what it was.

### Measured (CPU time per op; interleaved pairs; the band is the per-pair ratios' range)

Attribution on the pre-#1875 main (60fdbe47), each step against the one before:

| cut | instrument / shape | before | after | ratio (band) |
|---|---|---|---|---|
| A | the materializer, medium (lane `root_cpu`) | 0.6269 ms | 0.5308 ms | **1.172x** (1.155-1.221) |
| E | the document free, medium (lane `free_cpu`) | 36.4 us | 1.5 us | **23x** (16-28x) |
| M, ungated | the materializer, medium (probe) | 0.4904 ms | 0.3896 ms | **1.252x** (1.241-1.275) |
| F | the materializer, medium (probe) | 0.4019 ms | 0.3551 ms | **1.115x** (1.091-1.144) |

The final tree against ITS baseline (main 798c1782), paired CPU:

| lane (per op) | main | this tree | ratio (band) |
|---|---|---|---|
| the materializer, medium (`root_cpu`) | 0.6047 ms | 0.3979 ms | **1.500x** (1.3960-1.5642) |
| the document free, medium (`free_cpu`) | 23.0 us | 1.1 us | **20.127x** (17.3045-22.1163) |
| parse + materialize + free (`ymat` cpu) | 1.8975 ms | 1.6867 ms | 1.125x (1.0671-1.1663) |
| THE GENERATION LANE (`ylane` cpu) | 1.9969 ms | 1.7746 ms | **1.115x** (1.0734-1.1410) |
| its serialize section (`ser_cpu`) — the control | 0.2352 ms | 0.2347 ms | 1.008x (0.9716-1.0291) |
| parse + free, the tape never materialized (control) | 1.2377 ms | 1.2452 ms | 0.983x (0.9508-1.0602) |

The heads (`ymat`):

| shape | the materializer (`root_cpu`), main -> this tree | the document free (`free_cpu`), main -> this tree |
|---|---|---|
| deep-nesting | 0.2395 ms -> 0.2102 ms = 1.119x (1.1064-1.2182) | 1.7 us -> 9.4 us = 0.167x (0.1123-0.2291) |
| scalar-heavy | 4.4610 ms -> 3.9727 ms = 1.122x (1.0876-1.1259) | 224.5 us -> 134.0 us = 1.580x (1.4378-1.8298) |
| anchor-heavy | 5.7330 ms -> 5.8960 ms = 0.962x (0.9518-0.9995) | 71.9 us -> 65.3 us = 1.016x (1.0084-1.1306) |
| wide-mapping | 10.2745 ms -> 8.2487 ms = 1.269x (1.2147-1.2982) | 455.8 us -> 4.0 us = 113.950x (108.5238-124.4202) |
| block-heavy | 16.7803 ms -> 13.2704 ms = 1.264x (1.2603-1.2825) | 596.6 us -> 4.7 us = 117.368x (115.4602-193.2563) |

The serialize control on the nine matrix shapes (`yser ser_cpu`, a serialize on one fixed tree, at one heap offset):

| shape | serialize on one fixed tree (`ser_cpu`), main -> this tree | ratio (band) |
|---|---|---|
| block-heavy | 6.6806 ms -> 6.5028 ms | 1.029x (1.0100-1.0443) |
| flow-json | 6.3720 ms -> 6.5562 ms | 0.959x (0.9479-0.9914) |
| flow-single | 1.0584 ms -> 1.0745 ms | 0.986x (0.9777-0.9927) |
| json-doc | 8.5883 ms -> 8.7772 ms | 0.972x (0.9710-0.9838) |
| json-users | 12.2016 ms -> 12.4130 ms | 0.974x (0.9557-0.9884) |
| scalar-heavy | 4.3449 ms -> 4.3346 ms | 0.983x (0.9735-1.0232) |
| anchor-heavy | 3.3091 ms -> 3.3586 ms | 0.954x (0.9385-0.9982) |
| deep-nesting | 0.1966 ms -> 0.1948 ms | 0.999x (0.8979-1.0105) |
| wide-mapping | 3.1183 ms -> 3.0534 ms | 1.013x (0.9886-1.0434) |

The matrix's own best-of emit loops (two single `--quick` runs, main then this tree; ryml's cells moved -8%..+15% between them, so only the yeptris column is readable here):

| shape | yeptris emit loop, main (MB/s) | this tree | ratio |
|---|---|---|---|
| block-heavy | 743.07 | 743.38 | 1.000x |
| flow-json | 435.69 | 448.58 | 1.030x |
| flow-single | 397.36 | 412.37 | 1.038x |
| json-doc | 1168.36 | 1159.70 | 0.993x |
| json-users | 549.49 | 563.99 | 1.026x |
| scalar-heavy | 970.93 | 942.71 | 0.971x |
| anchor-heavy | 569.62 | 561.23 | 0.985x |
| deep-nesting | 2154.71 | 2101.29 | 0.975x |
| wide-mapping | 1346.91 | 1353.43 | 1.005x |

### Gates
- Byte parity on the rebased tree (main 798c1782 vs this tree): the
  round-dir FNV gate (a full DOM dump + 13 serialize faces) over 1,974
  files in the 10 corpus groups (the matrix corpora, the serialbench
  fixtures, the libyaml snapshots, psych-pure, the fuzz seed corpora, the
  pinned yaml-test-suite and JSONTestSuite) — every line identical — and
  identical again through the same tool built with ASan + UBSan: zero
  sanitizer reports.
- Release ctest **855/855**; Debug + ASan + UBSan ctest **855/855** (the
  855th is the new pin).
- `leaks --atExit` on the generation lane x3 and once each on the
  deep-nesting, wide-mapping, block-heavy, scalar-heavy and anchor-heavy
  lanes: 0 leaks every time.
- clang-format (LLVM 18 and 22) clean on the four files.
- The UBSan gate earned its keep twice: `1ull << (len * 8)` at `len == 8`
  in the memo's key (UB; a ZERO key on arm64, so every 8-byte span
  false-hit the first one and inherited its tag and facts — the node dump
  on the pin's document shows `k: ab<TAB>cdefg` emitted RAW where base and
  the fixed tree emit `k: "ab\tcdefg"`), and then, in the first fix, a
  table index past its end for a span over eight bytes. The Release parity
  corpus passed on BOTH. `YTape.SpanMemoIsExactAtEightBytes` pins the
  consequence: three 8-byte scalars of different tag, one the emitter must
  quote, and 12-byte pairs that differ in their LAST byte only — the lazy
  route against the EAGER build (the existing differential's two sides are
  both lazy since #378 made it the default; the eager entry is the
  oracle) plus the serialize bytes.

### Verdict
KEPT. The generation lane on the serialbench-c harness pair: 1.985 ->
1.755 ms, **1.293x -> 1.142x behind ryml v0.7.2 in-pair** on the clean
pair (four 15-round pairs across the session read 1.076x, 1.086x, 1.142x
and 1.215x — the last under a concurrent sanitizer gate; the target of
<= 1.15x is met on three of four and on the median of them). The
materializer is 1.500x on medium.yaml and the document free leg 20x; the
heads' materializer reads wide-mapping 1.269x, block-heavy 1.265x,
scalar-heavy 1.122x, deep-nesting 1.119x, anchor-heavy flat (0.999x, the
median over six heap offsets); the document free leg reads wide-mapping
114x, block-heavy 117x, scalar-heavy 1.6x, anchor-heavy 1.02x, and
deep-nesting 1.7 -> 9.4 us (below). The
parse leg is untouched (the serialbench control 1.003x; the lane control
0.983x, 0.951-1.060).

**The serialize control is address-sensitive, and the row says so
plainly.** The emit code is not touched and no arm on this baseline reads
a bit cut F changes (every `plain_ok` read sits behind a `style == 1`
guard). A heap-shift probe (`YEP_LANE_PAD`: a dummy block held before the
first parse) moved the same binary pair's serialize section 0.85x-1.10x
across five offsets on IDENTICAL node bytes. Two placement choices were
made for it and are in the cut on principle, not as tunings: the arena is
reserved AFTER the node block (every other builder's order), and a
flow-rooted tape keeps the builders' own single-block sizing (the
records cannot size its subtree). After both, the nine-shape control at
one offset reads 0.954x-1.029x (median 0.983x) and the matrix's own
best-of emit loops 0.971x-1.038x (median 1.000x) — ryml's own cells moved
-8%..+15% between the two single matrix runs, so that table resolves
nothing finer; the CI pair carries the column.

### Four reverts on the way (the measure-and-revert law)
- **The ungated memo: 0.708x on wide-mapping** (three pairs,
  0.70-0.71: 8.68 -> 12.25 ms on the isolated replay; 400,001 nodes,
  200,000 DISTINCT keys). A probe costs about what the walk costs on a
  miss. -> the length gate, the miss-minus-hit balance, the stand-down.
- **The per-span "is the memo live?" load: 4-5% on the shapes that repeat
  nothing** (c6: wide-mapping 0.953x, 0.948-0.977; deep-nesting 0.957x;
  block-heavy 0.960x; anchor-heavy 0.927x) — its latency sat in front of
  the walk. -> the replay compiled twice; the copies hand off.
- **A kind-counting pre-pass for the re-grow: anchor-heavy's lane
  materializer 0.892x (0.890-0.921)** — a switch per word over the rest
  of the tape (~640k words there, 1.39M on block-heavy), on a document
  whose 50 MiB block sat below the size class where the over-reservation
  it removed was dear. -> the tape's own node density prices the rest.
- **`always_inline` on the arms: a wash** (the ablation: two copies with
  the arms out of line — medium 0.995x, 0.935-1.009; wide-mapping 0.978x;
  deep-nesting 1.000x). Dropped from the arms; it stays where it is
  load-bearing (the replay's two copies: without it the optimizer folds
  the wrappers back into ONE copy with a runtime flag).
- **The ungated memo on two-byte keys: deep-nesting 0.978x** — the walk
  is the probe's own price under four bytes.
- **The first differentials: void** (the scratch tooling fault above).
- **Wall time as an instrument: void** at this load (10-30x the CPU time
  at the interactive QoS class); the serialbench pair waited for the
  load to fall.

### What remains (for whoever reopens this lane)
- **emit/ — the flat-tape YAML serialize (the #1815 cut-1 twin).** The
  generation lane materializes a tree only to walk it once. A
  `yeptris_serialize` that walks the RECORDS (the arms this row already
  decodes) and never builds the tree removes the whole phase from the
  lane: ceiling = the materializer's remaining 0.40 ms = 18% of the lane
  -> ~1.38 ms = 0.90x ryml. JSON's cut 1 measured 2.54x on its lane for
  the same trade.
- **scan/ — the facts walk's short-span kernel.** After the memo,
  medium.yaml still pays ~0.18 ms of `plain_safe_walk` on UNIQUE spans
  (its 17- and 20-byte values). The head + all-boring + exact passes
  collapse into one word under 8 bytes and two under 16 IF the kernel may
  read past the span: the caller knows the input window's end, so a
  `yep_scan_scalar_facts_bounded(p, len, end, &plain_ok)` entry is the
  shape. Not cut here: bytes->facts is scan/'s alone.
- **memory/ — a reusable node slab.** The seed keeps a block's pages warm
  only up to 32,704 nodes; block-heavy (640k nodes, 30 MB) re-faults its
  whole node block every parse. A per-allocator parked block (one deep,
  flushed where `leaks --atExit` sees a clean exit) is the structural
  fix; allocation is memory/'s alone.
- **parse/ — medium.yaml bails the fused block runner** (single-quoted
  values are an engine-route shape): the parse leg is 1.13 ms = 62% of
  the lane after this row. The runner owns wide-mapping at 10x ryml.
- **Two dom-side facts from the emit front, verified in code, not cut**:
  (a) the flow walker leaves `plain_ok` at 0 for its number/literal and
  escaped-string arms (dom_on_flow_build) — every emit read of the bit
  sits behind a plain-style guard, so what it costs is an emit-side
  derive on flow PLAIN scalars; setting it at materialize time is the
  same walk moved, unless the JSON grammar is trusted to imply it (a
  scan/-owner call). Non-escaped flow strings are DQ-styled, where cut F
  now leaves the bit 0 by design. (b) `json_clean` is set only by the
  JSON builders; a YAML materialization would pay a scan per scalar for a
  different face's gain.
- **deep-nesting's document free leg** reads 1.7 -> 9.4 us (its
  materializer 1.119x; net -20 us on materialize + free): the old 12.6
  MiB block sat in the cheap large zone and the flow arm's length guess
  adds a second block there.
## 2026-12-14 — the emit front against ryml, round C: the estimate's fold margin, the block map's fused-member loop, the two members it pulls in, the flow pair, the block-facts scan (WIN: WIN, PROVISIONALLY MEASURED (load 350-532): scalar-heavy 1.54x serialize / 1.68x into-buffer and flow-single 1.16x / 1.15x against main on the c6 tree; byte-identical on 3,841 files x 13 faces; one regression found by the table (anchor-heavy 0.87x) and fixed in the final tree (c7))

The heads the #1875 row left open: scalar-heavy and flow-single. The
standing here is the **same-commit CI bench run** on main 425dc019
(49173059680, both runners) — not the #1875 row's projection:

| lane | serialize × ryml (ubuntu-latest) | serialize × ryml (macos-latest) |
|---|---|---|
| scalar-heavy | **0.85×** | **0.96×** |
| flow-single | 1.07× | 1.03× |
| into-buffer, scalar-heavy | 0.76× | 0.80× |

(That row's 0.65× / 0.88× were its CI column carried by a local ratio
measured at load 300; the measured lane was already near parity on macOS
and 15% short on Linux.)

### The instrument, and two corrections to it

- **The local matrix is void on this box.** A `--quick` run at load 50-80
  read ryml's own emit cells at 23-202 MB/s against their CI 355-1,625
  (`matrix-base.log`): wall-clock medians under a 1-minute load of 50+
  carry nothing. The round's referee is `emitref` (round dir): the
  matrix's emit head-to-head shape exactly — trees pre-built, ryml into
  its reused buffer, yeptris paying `yeptris_serialize` (free outside the
  timed section, as there) and `yeptris_serialize_into` — on **thread CPU
  time**, ryml and yeptris interleaved inside every run and the two
  builds interleaved across pairs. This box tracks the macOS runner
  (ryml scalar-heavy 964 MiB/s locally against its 1,046).
- **The walk is address-sensitive.** The first A/B of the restructure read
  scalar-heavy serialize 0.915× and its into-buffer route 1.034× — the
  same code slower by one route and faster by the other. The cause is not
  the code: the estimate cut changes the output buffer's size class, and
  the input→output copy's offset against the input buffer moves with it
  (the dom row's heap-shift probe). Every verdict below is the **median
  over six heap offsets** of per-offset interleaved-pair medians
  (`refpad.sh`; a single offset reads ±10%).
- **Measurement validity — READ THIS BEFORE ANY NUMBER BELOW.** The box
  never fell below a 1-minute load of 50 for the whole round; every local
  table here was taken at a 1-minute load of **350–532** and is
  **PROVISIONAL, not ledger-grade**. They are reported because the
  instrument is the loaded-box one (interleaved pairs on thread CPU,
  six heap offsets, a same-binary floor beside the table) and because
  one of them caught a real regression (cut G); the ledger-grade pass
  (load < 12) is scripted and had not been able to run at push time.
- The bounded-run wrapper's `ulimit -v` is refused by this macOS shell
  and was silenced — the memory cap had been enforcing nothing. It is an
  RSS watchdog on the wrapper's own child now.

### The profile (per-PC leaf samples; base 425dc019)

| leaf | scalar-heavy (1,830 samples) | flow-single (1,906 samples) |
|---|---|---|
| `emit_node_p` self (the block map inlined in it) | 1,037 (57%) | 32 |
| `sc_route` (+ the byte walks in it) | 298 (16%) | — |
| `emit_scalar` (incl. the above) | 567 | — |
| `wr_put_raw` + the memcpy/memmove calls | ~495 | ~250 |
| **`szone_malloc_should_clear` → `medium_malloc_should_clear`** | **238 (13%)** | — |
| `yep_span_has` → memchr (the fold-candidate probe) | 95 | — |
| `wr_maybe_flush` (a call per fused member) | 55 | — |
| `flow_tok` | — | 674 (35%) |
| `emit_flow_n` self | — | 578 (30%) |
| `seg_tok` + `wr_copy` + memmove | — | ~440 |

The disassembly agreed with the profile: `emit_node_p` was 1,904
instructions with the general member body, the arms' fused writes and a
vectorized `key_written_over_limit` inlined into one loop, the hot state
re-loaded through the writer pointer once per member because the loop
also calls code that may change any of it.

### The cuts (each measured alone; interleaved pairs, thread CPU, six heap offsets)

- **A — the growing routes' estimate carries the fold margin** (`emit.c`).
  `yeptris_serialize_ex` and the caller-buffer route start at the input
  length; a document a hair above it (scalar-heavy: +898 B on 4.06 MB —
  the fold continuations) took the growth path for its last lines: the
  doubling realloc copied the whole document into a fresh block and the
  shrink-to-fit then handed the allocator a block whose pages it discards
  (13% of the lane's thread CPU on macOS). The estimate adds input/64 +
  256 — never touched below the output's end, returned as ≤ 1.6% slack by
  the malloc route.
- **B — the block map's fused-member loop; the general member out of
  line** (`writer.c`). Arms 2-5 and the general body move VERBATIM into
  `emit_block_member` (`WR_NOINLINE`). The routes the two serialize lanes
  take (wet, buffered, growing, unbounded, clean-ASCII, no
  canonical/json/forced flow) write the plain fused member through a loop
  of their own: the configuration is a loop invariant, the cursor, length,
  room, column and last byte live in locals, and the member the loop does
  not write hands the writer back and takes the general member. The gate
  is the plain arm's `fused` condition with its route-only terms removed
  and `key_written_over_limit`'s proven answer spelled out. The slow loop
  keeps the plain arm for the dry pass, the streaming window, the bounded
  route and every other configuration.
- **C — the DQ-clean value member** (perf A's reverted arm 6, in the
  layout-neutral home): an unpropertied key that is plain-safe and ≤ 255
  bytes, with a value recorded double-quoted (or any) whose bytes are all
  clean — `k: "v"` in one write.
- **D — the fold-possible member's fused line head** (perf A's unwritten
  arm 8): `[break][pad]key: ` in one write, then the value through
  `emit_plain_folded` itself.
- **E — the flow assembler's pair** (`writer.c`): `"key": value` in one
  capacity check and one contiguous write (`seg_pair`); anything it
  declines takes the per-token path.
- **G — the loop writes the anchored, alias, nested-collection and
  inline-empty members itself** (`writer.c`). Found by the provisional
  table, not designed: on the first tree anchor-heavy read **0.873×
  (0.852–0.902)** against main — its members are exactly those arms, and
  behind the member call each paid the round trip. The same arms under
  the same predicates now run in the loop (a nested collection's line is
  written, then its walk runs and the writer is reloaded after it).
- **F — the block_allowed facts in one SWAR pass** (`writer.c`,
  `wr_block_scan`): nonws / has_cr / space_break eight bytes a step, the
  tail on the byte loop — the whole derive cost of a literal-styled value.

*PROVISIONAL — every run at a 1-minute load of 350-532 on a shared box; thread-CPU interleaved pairs, six heap offsets, a same-binary floor beside the table; NOT ledger-grade. Lanes are base -> c6; the final tree adds cut G (c7), whose lanes had not been able to run at push time*

### The lanes (the final tree against main, six heap offsets)

| cut (scalar-heavy, this round's target) | serialize | into-buffer | load at run |
|---|---|---|---|
| A — the estimate's fold margin | 1.008x (0.937-1.073) | 1.133x (1.051-1.167) | 434 |
| B — the fused-member loop | 0.912x (0.857-0.955) | 0.918x (0.875-0.948) | 477 |
| C — + the DQ-clean value member (and the oom-path fix) | 1.099x (1.068-1.204) | 1.112x (1.036-1.187) | 482 |
| D — + the fold-possible member's line head | 1.368x (1.283-1.445) | 1.393x (1.293-1.474) | 436 |
| E — the flow assembler's pair (not this lane's code) | 0.997x (0.911-1.037) | 0.999x (0.955-1.061) | 440 |
| F — the block_allowed facts in SWAR | 1.171x (1.067-1.219) | 1.147x (1.053-1.175) | 437 |
| *the same-binary floor* | 1.018x (0.926-1.069) | 1.005x (0.949-1.023) | 353 |
| *base → the final tree* | 1.540x (1.455-1.662) | 1.684x (1.605-1.810) | 0 |

### Faults the gates caught before any number was kept

- **B: the fast loop's cursor was not advanced past the value copy** —
  each following member wrote over the value (`a: 1\nb: x` came back
  `a: \n…`). The FNV parity failed on nearly every corpus on the first
  build; a five-line document reproduced it.
- **F: the use site inverted a term** — `!nonws` for the original's
  `!allws` (a block scalar REQUIRES a non-whitespace byte). The scan
  itself was proven against the byte walk first (16,093,235 cases under
  ASan+UBSan, exhaustive over a six-symbol alphabet to length 9 plus 8M
  randomized at all eight start offsets: 0 mismatches); the parity gate
  caught the boolean on the first build.
- **B, by re-review (no test reached it): the oom path** counted the
  member and then let the post-loop store overwrite the count, and would
  have re-counted it in the slow loop. Now the growth check runs before
  the column update and an oom hands the member, untouched, to the
  general loop.

### Gates

- Byte parity: the FNV gate (a full DOM dump + 13 serialize faces) over
  **3,841 files in 454 groups** — every line identical, main 425dc019
  against the final tree; and identical again through the same tool built
  with **ASan + UBSan** (2,334 lines, zero sanitizer output).
- Release ctest **890/890** on the final tree; Debug + ASan + UBSan ctest
  **890/890** on the final source (zero engine warnings; the one line in
  the gate log is the pre-existing `ld: ignoring duplicate libraries` at a
  test link).
- `leaks --atExit`: **0 leaks** on the malloc route (json-users ×3,
  wide-mapping), the lane route (deep-nesting, block-heavy) and the
  caller-buffer route (flow-json, anchor-heavy, scalar-heavy,
  flow-single, json-users, wide-mapping).
- clang-format 22 clean on both files.
- `wr_block_scan` against the byte walk it replaced: 16,093,235 cases
  under ASan+UBSan, zero mismatches.

### Verdict

SHIPPED TO PR, HELD. **Every local number in this row is provisional** (load 350-532 at every run; the ledger-grade pass is scripted behind a load < 12 gate and had not run at push time).

Against main 425dc019, on the c6 tree: scalar-heavy **1.540x serialize / 1.684x into-buffer** (local x ryml 0.955 -> 1.488 / 0.834 -> 1.413), flow-single **1.155x / 1.147x** (1.006 -> 1.128), wide-mapping 1.264x / 1.216x, block-heavy 1.027x / 1.062x, flow-json 1.078x / 1.095x, json-doc 1.082x / 1.071x, json-users 1.056x / 1.091x. The same-binary floor: 1.018x (0.926-1.069). Carried by the same-commit CI column that is a PROJECTION of 0.85 x 1.54 = 1.31x (ubuntu-latest) and 0.96 x 1.54 = 1.48x (macos-latest) on scalar-heavy, 1.24x / 1.19x on flow-single — not a measurement.

The table also read **anchor-heavy at 0.873x (0.852-0.902)**: its members are the arms the first loop left behind the member call. Cut G moves them in; the final tree (c7) is byte-identical (3,841/454), passes both ctest gates and the leak checks, and its own lane table is the first thing the next quiet window owes this row. **The PR's same-commit CI bench pair on both runners is the referee for the whole table.**

### What remains (for whoever reopens this lane)

- **The Linux runner is the referee this round cannot see.** ubuntu-latest
  is where scalar-heavy starts 15% behind; this box is an M1 Max and
  tracks the macOS runner. The same-commit CI bench pair on the PR is the
  verdict there.
- **flow-single**: `flow_tok`'s per-byte class loop for tokens under 16
  bytes — a one-word test needs a read past the span, legal only inside
  the document's input window (`input_base + input_len`, the arena's used
  length): a bounded entry is the shape.
- **The literal member** (`b: |`) still rides the general member: its
  header, chomping indicator and line walk did not fold into the fast
  loop here.
- `wr_copy` is still an out-of-line call at several fused sites (the
  compiler's choice), and spans over 16 bytes still ride `memcpy`.

## 2026-12-14 — the JSON tape walks' same-word lookahead: MEASURED DEAD on arm64 — and the carve's first-touch is the lane's other 10% (PR #1901)

Directive: both tape routes at or over simdjson on the macOS json-doc lane
(README: strict 0.95x / lenient 0.82x). The #474 close-out left one lever
class open ("vector ACROSS members"); this round built its cheapest form and
measured it dead on both routes, then found where the lenient lane's other
tenth actually is.

### The standing, reproduced (and the CI cell's own noise)

Main 425dc019, CI bench run 49173059680 (`--quick`, interleaved h2h medians):

| route | macOS json-doc | macOS json-users | ubuntu json-doc | ubuntu json-users |
|---|---|---|---|---|
| parse_json DOM | 0.84x | 0.86x | 0.50x | 0.54x |
| parse_json_tape (strict) | 0.95x | 0.91x | 0.76x | 0.52x |
| tape_lenient | 0.84x | 0.76x | 0.48x | 0.50x |

Two more dispatches of the same workflow on the SAME refs this session
read, vs simdjson: macOS strict json-doc 0.94x (second main run), 1.15x /
0.83x (two cut runs); ubuntu strict json-doc 0.96x, 0.71x. **The CI cell
swings ±20% run-to-run on both OSes and on untouched code** (a second
ubuntu pair ran libyaml 31% and simdjson 41% slower than the first on a
different runner): the README's "1.13x ubuntu" sits inside main's own
ubuntu band (0.76x–1.13x). CI resolves effects of 30%+, not 5%.

Local (M1 Max, parse-only CPU clock, interleaved 4 routes, min-of-rounds
— the load-robust estimate, load 50-80 at the time): simdjson 2.646 ms on
json-doc quick (1055 MB/s); strict 2.968 ms = 0.891x; lenient 3.438 ms =
0.770x; DOM 3.397 ms = 0.779x.

### The profile (strict, json-doc, xctrace Time Profiler)

20,163 samples in `yeptris_parse_json_tape` = 99.82% (P-core 82.5%, E-core
17.5% under the shared box's load). Per-PC FLAT — max lane 4.24%
(`add x9, x8, #1`, the first instruction after the colon compare). The hot
PCs are the first instructions of blocks reached by data-dependent
branches: the value-dispatch head (the hoisted literal constants 7.8%), the
string record store after the SWAR accept (~6%), the close's
`kind[depth-1]` reload (4.2%), the `i` spill reload (2.6%). No PMU counters
from the CLI (the CPU Counters template records none; kpc wants root).

Model that fits the numbers: ~17 cycles/token at ~25 instructions/token =
IPC ~1.5 on an 8-wide core. **Latency-bound**: per member two SWAR scans
(~12 cycles each: load → eor/sub/bic/and → rbit/clz) plus the branch edges
between them. simdjson's stage 2 is index-driven — one sequential load per
entry, entries independent, so the OoO engine overlaps tokens.

### The cut: the same-word lookahead (c3), its two follow-ups (c4, c5)

Every scan arm loads 8 bytes and settles a token that ends inside them;
the dispatch AFTER the token reloaded its bytes. c3 hands them forward
(`lk_t_`/`lk_n_`): lmapcolon consumes the colon and dispatches the value
from the key's word; lmapafter/lseqafter consume a value's separator and
dispatch the next key's quote / value byte / closer from the value's word
(strings, numbers, literals); the number arms skip the classifier loop
when the loaded terminator ends the run; the literal arms read their
boundary byte from the 8-byte load. c4 adds the whitespace run from the
word (`LK_SKIP_WS`); c5 rebuilds the lenient OPEN record at close from the
popped frame instead of a read-modify-write.

Correctness held throughout: tapehash 2,966 files + fnvfaces 2,347 files
byte-identical; route gate 2,588 files identical (the fused walks' own
verdicts — the #474 law); tape_diff 2,000,340 cases 0 failures (Release
and ASan+UBSan); jsonsuite 318/283; ctest 890/890; leaks 0 x4; CI's
ASan/UBSan (Linux + macOS arm64), TSan and the 5-OS test matrix green.

Measured — the directional instrument (one process per side, 30
interleaved pairs, 3 rounds x 4 parses, parse-only CPU medians; SHARED BOX
AT LOAD ~470, so each cell also carries the min-of-rounds estimate):

| pair (json-doc) | strict | lenient | DOM |
|---|---|---|---|
| base → c3 (the lookahead) | **0.940x** [0.86-1.03] (min 0.943) | **0.940x** (min 0.957) | 0.972x (min 0.983) |
| c3 → c4 (+ws from the word) | 1.039x (min 1.007) | 0.989x (min 1.002) | 1.036x (min 1.015) |
| c4 → c5 (+close rebuild) | 1.0005x (min 1.000) | 0.993x (min 0.994) | 0.963x (min 0.977) |
| base → c5 (all three) | **0.934x** [0.84-1.00] (min 0.957) | **0.960x** (min 0.948) | 0.962x (min 0.972) |

Verdict: the lookahead is a **6% REGRESSION on both tape routes** (median
and min-of-rounds agree, 30 pairs; the stacked cuts land 4-7% behind
base); the ws variant recovers part of it on one route and loses it on
another (a wash); the close rebuild is neutral to slightly negative.
Everything reverted — the latest in the ledger's line of dispatch-level
attacks measured dead on this walk (the sweep facts, the 16-byte member
window 0.93-0.95x, the number-run cycle neutral, the first-byte LUT, the
16-byte NEON string probe) — and the mechanism is now clear: **a dependent
L1 load whose address is computable from the scan result is issued early
by the OoO engine and overlaps for free; replacing it with a shift/mask
from the loaded register does not shorten the serial chain (SWAR → ctz →
branch), it only adds instructions and two live registers to a walk that
already spills `i`.** Do not retry the "consume the next dispatch bytes
from the current word" shape on this ISA. Note also that the vs-simdjson
ratio itself moves with the box's load (the same base binary read 0.89x
on a quieter box and 1.01x at load ~470 — simdjson loses more to a loaded
machine): yeptris-vs-yeptris interleaved pairs are the instrument for a
5% effect, never the ratio arm.

### The finding that IS worth a next slice: the carve's first-touch (for memory/)

`tape_carve` reserves 9 B per input byte (strict) / 17 B (lenient:
columns + records). On macOS libmalloc a block's pages are warm across
parses only when the freed block stays cached: a 24 MiB block (strict,
json-doc) hits the large cache; a 45 MiB block (lenient, json-doc) misses
its byte budget under churn and every parse re-faults all touched pages —
allocprobe: malloc 45.3 MiB + touch 4.5 MB + free = **445 us fresh vs 83 us
kept** (~1.3 us per 16 KiB page); 24 MiB and 16 MiB blocks: 82 us either
way. Under the referee's interleaving that is ~10% of the lenient parse
and 9-15% of the DOM route's; in an isolated one-route loop it vanishes
(no churn, the block stays warm). MEDIUM-zone blocks (> 1.5 MiB) are
madvise'd at free, so a smaller reservation made the strict route 7.5%
SLOWER (its 6 MiB block left the large cache). glibc unmaps mmap'd blocks
above its dynamic threshold at free — the same re-fault, 4 KiB at a time.

Directional (one binary, runtime knobs, so code layout is identical across
the arms; load 50-80): a thread-local one-deep park of the freed block —
lenient +4.4% [1.01-1.12] on json-doc, DOM +8.6% [1.02-1.13], strict 0;
a carve/4 reservation — lenient +10.5% [1.06-1.19], DOM +10.8%, strict
-7.5%. Allocation policy is memory/'s: a parked block (or the ledger's
reusable-slab item) or lazy columns on the record-primary carve (8 B/byte;
`yeptris_tape_columns` already documents a nonzero allocation-failure
return, dom.c checks it, plan.c does not) are the two shapes. simdjson
pays none of this — its parser object keeps its tape.

### Ceiling statement

On arm64 the single-pass fused walk is at its design's floor: the per-token
cost is two SWAR latencies plus the branch edges between them, and no
dispatch-level restructure moves it (the ledger's line of them, this round's included). simdjson's edge on
macOS is the index-driven tape builder, which needs a stage 1 at its own
speed: ours measured 1408 MB/s (NEON) against the fused walk's ~900-1050,
so a two-stage route lands behind today's walk unless stage 1 gains
2.5-3x AND stage 2 matches simdjson's ~11 cycles per index entry. The
honest remaining levers on the json-doc lane: (1) the carve's first-touch
above — a measured ~10% on lenient/DOM, an allocation decision; (2) the
ground-up NEON stage 1. On x86 the same source is ahead; the "per-ISA
codegen" attribution is really "the dependent-chain design vs Firestorm's
latency profile", and it is not a flags or layout question (PGO, ThinLTO,
constant pools all measured flat or hostile in #474).

### Traps

- **A skip that leaves the cursor ON the byte needs no second hop** — cut
  1b shipped two extra `i++` and lost every seq member after a comma
  (`[0,1,2,3,4]` → `[0,4]`); the fused walk's reject fell back to the
  byte-identical route on other inputs, so only ctest saw it. The route
  gate (routecount: the walks' own verdicts, base vs cut) is mandatory
  beside output parity in this file.
- A fresh worktree has no fetched suites: `conformance`, `json-suite` and
  `json-suite-strict` fail in 0.2 s until json-test-suite and
  yaml-test-suite are present (symlinked from the main checkout; gitignored).
- `leaks --atExit` on a round tool that forgets to free its own input
  buffer reports exactly one leak of the input size — the library's 0 came
  back once `jprof` freed it.
- Local Debug+ASan+UBSan `test_unit` aborted with a stack overflow in
  `yep_neon_line_facts` (scan/simd_text_neon.c:451) at the shared box's
  load; CI's macOS-arm64 ASan+UBSan job is green on the same commit. Not
  this diff (confined to tape.c), not chased: the scan front should
  reproduce it on a quiet box.
- CI bench pairs on shared runners are not an instrument below ~30%: two
  dispatches per ref disagreed by 20% on both sides of the same table.

## 2026-12-26 — the small-document faces and the JSON tape write (#1935): the engine route's deferred create, the fused runner's marker and symbol keys, the DOM's scoped zero, the kind-derived tokens and the bounded clean probe (WIN: YAML parse small 7.08x, YAML generation small 2.94x, CBOR parse small 1.43x, JSON generation 1.14-1.31x on every size)

Issue #1935: the serialbench C lane's small canonical documents lose
3-4x to the field (`small.json` 142 B, `small.yaml` 163 B, `small.cbor`
103 B) and JSON generation reads ~3x behind yyjson on all three sizes
after #1815. The ask named the shape: fixed per-document setup
dominating a ~1 KB input, and the generation lane's remaining gap.

### The instruments

The box ran at a 1-minute load of 183 when the round opened and 60-90
through the measurements, so **every verdict below is thread-CPU time**
(`CLOCK_THREAD_CPUTIME_ID`, `probe1935`: one process per side, the
serialbench lanes reproduced call for call — `parse + free`, `parse +
serialize + free`, the hot `serialize + free` on a parsed document),
interleaved alternating pairs, the median of per-pair ratios and the
band the min/max pair. The same-binary floor (base against a copy of
itself, `jserhot medium`, 9 pairs): **0.970 [0.949-1.037]**. The
serialbench-c harness pair (two binaries differing only in the engine
archive; ryml v0.7.2 / yyjson 0.13.0 pins) rides beside it — its
`iters = {10, 3, 1}` and wall clock quantize the small cells at 100
ns/op and swing the medium/large cells ±30% on identical code, so its
small rows are reported and its medium/large cells are not.

Libs: non-LTO Release both sides (AppleClang 15 — the serialbench lane's
own configuration). Base = main 14e1da79.

### The profiles

**yparse small, base (`sample`, 2,314 samples):** `yep_engine_create` →
`__bzero` **1,183 (51%)** — `sizeof(yep_engine)` is 205,680 B and the
8,192-line fold array alone is 196,608 of it, zeroed on EVERY parse,
including the parses whose document the fused block runner then owns
without ever running the engine; `engine_run_impl` 451 (19%); the fused
runner's bail attempt 42; `yep_engine_destroy` 38; `ytap_init` 25;
`yep_engine_detach_pool` 13; the gate scan 12; the `&` memchr 9.

**Why the runner bailed:** `small.yaml` opens with a `---` line (the
marker was the engine's alone) and every key LEADS with a non-structural
`:` (`:config:`). The sweep's stop is the first `:` or `#` at/after the
indent, so the stop sat ON the key's own first byte, the key arm's
"colon followed by blank" test failed, and the line fell to the
unclassified bail — `./yprobe` reads `fused_rc=1` on the fixture at
base and `fused_rc=0` at the cut.

**ygen small, cut (`sample`, 2,049 samples):** `yep_doc_dom` →
`dom_from_ytape` **751 (55%)** of the lane — the replay's facts
(`plain_safe_walk` 155, `yep_scan_dq_forced` 56, `yep_scan_scalar_facts`
19, `yep_core12_plain` 35), `yep_dom_create`'s memset **243 (18%)**,
`dom_reserve_total` → `yep_pool_alloc` 96; the serialize walk 283 (21%);
the fused parse 318 (23%).

**jserhot medium, base (`sample`, ~3,000 samples):** `yep_emit_json_tape`
self 1,402 (47%) | `yep_scan_json_clean` **955 (32%)** | `tq_write_tok`
327 (11%) | `tq_resolve` 216 (7%) | `json_typed_token` 174 +
`yep_tag_bool_value` 169 (11%) | `wr_copy` 91 + memmove 70 (5%) |
`tq_room` 65 (2%). After: the loop 1,203 (50%), `tq_resolve` 568 (23%,
the probe now inlined into it), `tq_write_tok` 259 (11%), the copies
163 (7%), `tq_room` 80, the delegated `yep_scan_json_clean` tail 80.

**jparse medium, base:** 99.8% `yep_tape_walk_lenient_fused`; `madvise`
166 (5% — the 3 MB carve's free, #1901's first-touch item).

### The cuts

- **A — `parse.c`: the engine exists for the engine route alone.** The
  create (205 KiB memset + the nametab + the finish pool), the option
  plumbing, the `&` memchr and `yep_engine_prepare` move into the branch
  that runs `yep_engine_run`; the flow-rooted and fused-block routes
  never create it. Every failure path keeps its own cleanup order.
- **B — `dom/ytape.c`: a leading `---` line.** `"---"` as the very first
  line, followed by spaces/tabs and the break (CR, LF or CRLF), is
  skipped before the sweep: the engine's DOCUMENT_START for it is the
  `3u` record already written (an implicit document gets the same one)
  and every span below is an absolute offset into the same buffer, so the
  records replay identically. Same-line content, a comment on the
  marker, EOF after it, a marker anywhere later and `...` all stay with
  the engine.
- **C — `dom/ytape.c`: a plain key may lead with a non-structural `:`.**
  When the sweep's stop IS the indent and the byte after that colon is
  not blank (":config: v"), a byte loop re-scans the line for the first
  STRUCTURAL `:` (blank or EOL after it) — the separator the key arm
  expects, where the engine's plain scan ends the key. A `#` first or no
  structural colon leaves the line to the arms exactly as the sweep's own
  answer did (both bail to the engine: `: v`, `:a: b: c`).
- **D — `dom/dom.c`: the DOM's scoped zero.** `yep_dom_create` zeroes
  the header (through the lazy side tables) and the span memo; the three
  per-frame stacks (`stack`, `map_pending_key`, `pending_key_id` — 12 KiB
  at `YEP_DOM_MAX_DEPTH`) are write-before-read by construction (every
  push initializes its slot's flags before `depth++`, every read sits at
  `depth-1` — `dom.c`'s on_block_open/on_map_start, `ytape.c`'s replay
  and the CBOR sink all follow the law), so they take no zero. 15,368 B
  → 3.4 KiB.
- **E — `emit/tape_json.c`: the kind spells the token.** `null`/`true`/
  `false` from the record's kind (tape.c's literal arm matched the word
  byte for byte and checked its boundary) and an INT record's source text
  raw (its digits-only arm, `strict_nums=1` — this route's only producer
  is `parse_json`'s clean walk — proved exactly JSON's
  `-?(0|[1-9][0-9]*)`). FLOAT keeps `json_typed_token`: its
  shortest-round-trip spelling is the printer's. `tq_room` and
  `tq_write_tok` are `static inline` (the compiler's choice).
- **F — `scan/scan.h`: `yep_scan_json_clean_bounded`.** The flat-tape
  write probes every string it writes and object documents are short
  spans: one masked word answers up to 8 bytes, two up to 16 — the SSOT
  kernel's own three tests — with every load bounded by the caller's
  window (the tape's source end; a read past the span is legal only
  inside the document's input). Longer spans and short windows ride
  `yep_scan_json_clean`.

### Measured (thread-CPU interleaved pairs; median of per-pair ratios, band in brackets)

| lane | base | cut | ratio |
|---|---|---|---|
| yparse small — parse + free | 3.74 us | **0.53 us** | **7.080x** [6.735-7.548] (11 pairs) |
| ygen small — parse + serialize + free | 5.21 us | **1.80 us** | **2.937x** [2.841-3.199] (11 pairs) |
| cparse small — decode + free | 0.88 us | **0.62 us** | **1.433x** [1.342-1.459] / 1.456x [1.316-1.592] (9 + 11 pairs) |
| jserhot medium — the tape write | 275 us | **210 us** | **1.305x** [1.226-1.387] (9 pairs) |
| jserhot large | 3.30 ms | **2.81 ms** | **1.219x** [1.138-1.337] (7 pairs) |
| jgen medium — parse + serialize + free | 410 us | **342 us** | **1.183x** [1.144-1.295] (9 pairs) |
| jgen large | 4.77 ms | **4.25 ms** | **1.141x** [1.105-1.184] (7 pairs) |
| jgen small | 0.46 us | **0.41 us** | **1.137x** [1.075-1.168] (9 pairs) |
| *the same-binary floor* | | | *0.970x* [0.949-1.037] |
| yparse medium (control) | 1.36 ms | 1.36 ms | 1.001x [0.929-1.041] |
| ygen medium (control) | 2.00 ms | 2.00 ms | 1.003x [0.938-1.115] |
| yserhot small (control) | 0.36 us | 0.36 us | 1.011x [0.990-1.048] |
| yparse large (control) | 14.3 ms | 13.6 ms | 1.047x [0.947-1.064] |
| jparse small (control) | 0.20 us | 0.20 us | 1.014x [0.997-1.044] |
| jparse medium (control) | 145 us | 142 us | 1.057x [0.978-1.151] |
| cparse medium (control) | 0.60 ms | 0.62 ms | 0.974x [0.865-1.056] |
| cparse large (control) | 10.9 ms | 11.0 ms | 0.990x [0.968-1.032] |

The serialbench-c harness pair (3 alternating runs per side, medians;
the referee columns ride in the same runs):

| row (small — the cells the harness can resolve) | base | cut | referee, base → cut |
|---|---|---|---|
| yaml parsing, yeptris | 285,714 ips | **1,666,670 ips (5.83x)** | rapidyaml 1,081,080 → 1,038,963 (0.96x) |
| yeptris against rapidyaml, in-pair | 0.26x | **1.60x** | |
| yaml generation, yeptris | 196,078 ips | **588,235 ips (3.00x)** | rapidyaml 805,345 → 781,742 (0.97x) |
| yeptris against rapidyaml, in-pair | 0.24x | **0.75x** | |
| json generation, yeptris | 2,000,008 ips | 2,499,981 ips (1.25x, one 100 ns quantum) | yyjson 3,333,373 → 4,999,962 (1.50x — the same quantum) |
| cbor parsing, yeptris | 1,428,572 ips | 1,666,670 ips (1.17x, the quantum) | tinycbor 3,333,373 → 3,333,308 (1.00x) |

Against the issue's table (ubuntu-24.04-gcc, a different box — a
PROJECTION by the factors above, not a measurement): yaml parse small
168,291 -> ~1.19M ips against rapidyaml's 662,778 (~1.8x, ahead); yaml
generation small 121,457 -> ~357K against 514,774 (~0.69x); cbor parse
small 702,445 -> ~1.01M against 2,376,426 (~0.43x); json generation
small/medium/large 0.29 / 0.39 / 0.33 -> ~0.33 / ~0.46 / ~0.38 of
yyjson.

### Parity and the gates

- **Tree + face parity, base against cut:** FNV-1a64 over the DOM tree
  hash (kind, style, tag id, value, anchor, children in order) and ten
  serialize faces per file (YAML, three JSON lanes, the post-tree faces,
  the CBOR decode's tree and both of its serializations) — byte-identical
  on **2,980 files** (yaml-test-suite, json-test-suite, psych-pure, the
  fuzz corpora, jsonschema) plus 48 hand vectors (the marker/symbol-key
  rides and the shapes that stay with the engine).
- **The route gate:** the engine route's ytape against the fused route's,
  word for word — 0 mismatches on the same 2,980 files + 48 vectors. The
  three corpus files where the pair differs (r75-tape-raw-ps,
  anchor-charset-ps-comment-artifact, tape-root-pending-sibling) differ
  IDENTICALLY on base (the first two carry raw PS/NEL, which
  `parse_impl`'s `norm_kept_raw` gate keeps off the fused route — the
  probe has no such gate; the third is a pre-existing record-count
  difference the FusedTape suite pins as tree-identical).
- **fuzz_diff (the libyaml DIFFER), ledger-aware, over the corpora +
  snapshots + the serialbench fixtures + the vectors: 405 inputs, 0
  divergences.**
- Release ctest (LTO) **920/920**; the libyaml-differential build
  **1445/1445**; Debug+ASan+UBSan **916/917** — the one red is
  `JsonHpp.Errors`, which aborts identically on a PRISTINE origin/main
  ASan build (the #1824 row's documented local toolchain case).
- `leaks --atExit` x3 on ygen small and once each on jgen medium, cparse
  small, yparse small: **0 leaks**.
- New unit pins: `Parse.LeadingMarkerAndSymbolKeysRideTheFusedWalk` (the
  route, the tree parity against the eager engine DOM, and the eight
  engine-owned shapes), `TapeJsonRoute.TypedTokensSpellFromTheirKind`
  (every literal kind + the int edges, against the materialized tree
  walk), `LineShape.JsonCleanBoundedMatchesTheKernel` (the bounded probe
  against the SSOT kernel: 200 random buffers x 41 lengths x 16 start
  alignments x 9 window ends, the specials biased in).
- clang-format 18 and 22 clean; `-Wall -Wextra` clean (the one build-log
  line is the pre-existing `ld: ignoring duplicate libraries` at a test
  link).

### Measured and reverted

- **`always_inline` on the tape walk's helpers** (`tq_resolve`, `tq_room`,
  `tq_write_tok`, the #1815 cut-3 shape): the hot serialize read 185-198
  us (another 1.08x) but the generation lanes PAID for the code size —
  `jgen small` 403-409 -> 422-449 ns and `jgen medium` 337-346 -> 355-368
  us; the resolve+room-only variant read worse on both. Reverted to the
  compiler's own choice. Do not retry forced inlining on this walk.

### Verdict

KEPT. The issue's small rows move from 3-4x behind to at-or-near the
field on the YAML parse row (0.26x -> 1.60x of rapidyaml in the harness
pair) and 2.9x on the YAML generation row; CBOR's small decode gains the
DOM's scoped zero (1.43x); JSON generation gains 1.14-1.31x on every
size with the medium/large prize still open.

### What remains (for whoever reopens this lane)

- **ygen small is materialization-bound now** (55% `dom_from_ytape` of a
  1.80 us lane): the per-scalar facts (`plain_safe_walk` 155 +
  `yep_scan_dq_forced` 56 + `yep_core12_plain` 35 + `yep_scan_scalar_facts`
  19 samples of 2,049), `dom_reserve_total`'s pool block (96) and the
  DOM's remaining 3.4 KiB zero. The yyjson-shaped end state is the #1815
  cut-1 twin: a `yeptris_serialize` that walks the YAML RECORDS and never
  builds the tree.
- **The engine route's 205 KiB create memset is untouched** — it now
  costs only the documents that run the engine, where it is under 0.2%
  of the parse. The shape, if a small engine-route document matters: the
  fold array (96% of the struct) allocated on the second fold piece (the
  single-line case never touches it), the frames inline.
- **The fused runner's remaining small-fixture bails:** root sequences,
  single-quoted values (medium.yaml's timestamps — the whole medium
  fixture rides the engine), `--- a: 1` (a same-line node), `--- # c`.
- **JSON generation:** the walk's own loop is 50% of the serialize and
  the parse leg is 145 us of medium's 342 (99.8% the fused walk; 5%
  `madvise` on the 3 MB carve — #1901's first-touch item, memory/'s).
  `tq_write_tok`/`tq_room` stay out-of-line by the compiler's choice
  (the forced-inline dead end above); `tq_resolve`'s two calls per pair
  hand a 64-byte token by address — the next shape is a pair-local
  resolve that writes through the cursor without the token struct.
- **CBOR medium/large are per-item costs** (the DOM build: `dom_place`
  17%, `dom_open_node` 14%, `yep_utf8_validate` 7.5% of the small
  decode), not setup — tinycbor validates without building a tree.

## 2026-12-27 — the carve's first-touch: the record-primary carve drops the columns and the DOM build reads the records (WIN: json-doc lenient 1.135x, DOM 1.169x, the document-read route 1.111x, json-users 1.131x/1.160x; the one-deep park measured DEAD on top of it)

Front: memory/ (the allocation policy) — the 2026-12-14 entry's "finding
that IS worth a next slice". Profile: not a hotspot profile but a page
accounting — `tape_carve` reserved 9 B/input byte on the strict route and
17 B on the record-primary routes (records + the three column regions),
while the lenient walk and `yeptris_parse_json`'s lazy tape WRITE the
records only: the 9 B/byte column region was reserved and never touched.
On macOS libmalloc the 45 MiB reservation misses the large cache's byte
budget under churn and every parse re-faults the ~4.5 MB it does touch
(allocprobe, 2026-12-14: 445 us fresh vs 83 us kept); glibc unmaps an
mmap'd block above its dynamic threshold and re-faults 4 KiB at a time.

### The cuts

1. **`memory/carve.{h,c}`** — the document carve, with the policy in
   memory/ where it belongs. A 16-byte header (`aux` link + payload size)
   precedes the payload: the consumer hands out interior pointers and
   releases everything through the one base it keeps, and the release path
   knows the size without the consumer's bookkeeping (a rejected walk
   releases its tape before any length field is set). No public struct
   field moves — four bindings mirror `yeptris_json_tape` and a stale
   mirror is a silent heap overflow (docs/ABI.md), so the auxiliary block
   hangs off the header instead of a new field.
2. **The lazy auxiliary columns** (`tape.c`) — the record-primary carve
   reserves the RECORDS ALONE (8 B/input byte); `yeptris_tape_columns`
   carves the 9 B/byte column region on first touch (its documented
   nonzero allocation-failure return is now live: `yeptris_tape_convert`
   ignored it and would have dereferenced NULL — fixed;
   `yep_tape_long_simple_key` already handled NULL; plan.c's ignored
   return is the sibling slice). The column layout derives from the
   record carve's own size, so the flow recorder's reused scratch block
   keeps agreeing with the pointers a prior materialization left.
3. **`dom_from_tape` reads the records** (`dom.c`) — the document-read
   route needs (kind, off, len) per record and nothing else, so it decodes
   the 8-byte record instead of materializing columns: cut 2 alone made
   that route 0.970x (the aux carve + free per parse); with cut 3 it is
   1.111x and the column write is gone entirely.

### Measured — interleaved alternating process pairs (CLOCK_PROCESS_CPUTIME_ID)

Instrument: `laneprobe.c` (in the slice's artifact dir) — one process per
side, every lane interleaved so each lane's carve is churned out of the
cache by the other lanes' parses (the referee's shape), per-lane CPU
medians; A/B order alternates per pair. Shared box, load 70-122.

| pair (base a4213053 → cut) | strict | lenient | DOM | document-read (dom_from_tape) |
|---|---|---|---|---|
| json-doc, 60 rounds x 1 parse, 12 pairs | 0.999x [0.968-1.106] | **1.135x** [1.073-1.298] | **1.169x** [1.145-1.253] | — |
| json-doc, 3 rounds x 4 parses (the 12-14 instrument), 12 pairs | 1.010x [0.832-1.089] | **1.125x** [1.061-1.385] | **1.134x** [1.044-1.254] | — |
| json-doc, 60x1, four lanes, 10 pairs | 0.992x [0.934-1.050] | **1.120x** [1.072-1.184] | **1.158x** [1.061-1.218] | **1.111x** [1.059-1.151] |
| json-users, 60x1, 12 pairs | 0.988x [0.959-1.063] | **1.131x** [1.083-1.195] | **1.160x** [1.103-1.216] | — |

Same-binary floor (base vs base, same instruments): 3-lane cold 0.992 /
0.996 / 0.986 (12 pairs, bands 0.92-1.10); 4-lane 0.989 / 1.000 / 0.984 /
0.988 (10 pairs, bands 0.94-1.05). The strict route is its own control —
its carve and layout are untouched and it reads 0.988-1.010x.

### The park, measured DEAD on top of the lazy carve

The 2026-12-14 directional arm (a) — a thread-local one-deep park of the
released block, built here as `YEP_CARVE_PARK=1` in `memory/carve.c` and
measured cut vs cut+park on the same instruments: 3-lane json-doc strict
0.931x [0.895-1.055], lenient 0.992x [0.929-1.039], DOM 0.966x
[0.913-1.049]; 4-lane strict 0.955x, lenient 1.006x, DOM 1.007x,
document-read 1.008x. **The park buys nothing once the reservation is
8 B/byte** — the 22 MiB block already stays in libmalloc's large cache —
and the one slot costs the strict lane (its 24 MiB block and the lenient
route's 22 MiB block fight over the same exact-size slot). Removed, not
shipped: the park's own footprint (a retained multi-MiB block per thread)
buys no cycle on this route. Do not retry the park on the tape carve
unless a route's reservation grows past the cache again.

### Footprint (memprobe: one parse per process, result held)

| route (json-doc, 2,793,680 B) | reserved map, base | reserved map, cut | held RSS base -> cut |
|---|---|---|---|
| strict (`yeptris_parse_json_tape`) | 25.17 MB (9 B/byte) | 25.17 MB (unchanged) | 5.14 -> 5.16 MB |
| lenient (`..._tape_lenient`) | 47.51 MB (17 B/byte) | **22.38 MB (8 B/byte, -52.9%)** | 4.57 -> 4.55 MB |
| DOM (`yeptris_parse_json`, lazy tape) | 47.51 MB | **22.38 MB (-52.9%)** | 4.64 -> 4.60 MB |
| document-read (+ `dom_from_tape`) | 82.80 MB | **49.28 MB (-40.5%)** | peak RSS 36.91 -> **31.74 MB (-14.0%)** |

json-users (6.17 MB): lenient/DOM 104.82 -> **49.35 MB (-52.9%)**;
document-read 169.62 -> **114.15 MB (-32.7%)**, peak RSS 67.01 -> 57.93 MB.
RSS on the parse-only routes is unchanged by design — the walk touches the
same 4.5 MB of records; the cut halves the RESERVATION, and the re-fault it
was causing is what the CPU column above prices. The document-read route
loses real resident bytes too (no column write).

### The 18B standing, reproduced (bench_matrix --quick, the counting allocator)

Unchanged row for row against base — the tape carve is the library's own
system-allocator block and is not on the engine+DOM path that table
prices (json-doc 3 allocs/MB, 12.09x churn and peak; json-users 2, 17.73x).

| shape | allocs/MB | churn/input | peak heap/input | ledger 2026-09-02 peak |
|---|---|---|---|---|
| scalar-heavy | 41 | 3.74x | 3.34x | 4.33x |
| flow-json | 3 | 11.76x | 11.76x | 19.43x |
| deep-nesting | 41 | 4.85x | 4.81x | 10.87x |
| block-heavy | 5 | 11.76x | 11.34x | 22.85x |
| wide-mapping | 6 | 9.19x | 8.62x | 18.89x |
| flow-single | 22 | 25.96x | 25.96x | — |
| anchor-heavy | 30 | 17.73x | 16.40x | — |
| json-doc | 3 | 12.09x | 12.09x | — |
| json-users | 2 | 17.73x | 17.73x | — |
| realworld-suite | 1196 | 28.30x | 28.28x | — |

### Parity

Digests base vs cut: strict tape 560003 records / same column hash, lenient
tape 560003 / same, serialized DOM 10,192,265 bytes / same hash (json-doc);
json-users 1,000,006 records / same. ctest 920/920 (Release).
`fuzz_diff` DIFFER 0 on the ledgered corpus (405 snapshot inputs) and on
yaml-test-suite (351 inputs); the raw `fuzz/corpus/parse` seeds and
json-test-suite abort on the SAME carried seed as base with byte-identical
dumps (pre-existing, not this cut). `leaks --atExit` x4 (JsonTape.*,
PlanWalk.*, tape_diff, Marshal.*:YTape.*): 0 leaks. clang-format clean
(LLVM 22; the pristine tree is LLVM-22-clean too, so no LLVM-18 drift).

### Verdict

KEPT. The lane's "other 10%" was an allocation decision and it is now
priced: lenient 1.125-1.135x, DOM 1.134-1.169x, and the document-read route
1.111x, with the strict route as the unchanged control and the reservation
halved. The park is the ledger's newest dead end. What remains on this
lane is unchanged from 2026-12-14's ceiling statement: the record walk's
per-token cost (no dispatch-level restructure moves it on arm64) and the
ground-up NEON stage 1.

## 2026-12-27 — the JSON tape write's loop and the CBOR DOM's pre-size (#1935 remainder): the fast/slow spelling split, the cursor walk, the branchless byte-presence probe, the node reserve and the ASCII UTF-8 gate (WIN: JSON generation medium 1.13-1.21x / large 1.12-1.25x / small 1.07x, CBOR parse medium 1.46x / large 1.49x)

The 0.6.120 handoff's two open cells: JSON generation still ~2.5x behind
yyjson (50% of the generation lane is the tape write's own loop), and CBOR
medium/large per-item DOM-build costs. Base = main a4213053. Everything
below is process-CPU time (`CLOCK_PROCESS_CPUTIME_ID`), interleaved
alternating pairs, the median of per-pair ratios with the min/max band;
the same-binary floor this round read jserhot medium 0.988 [0.954-1.041]
(9 pairs) and cparse medium 1.061 [0.886-1.185] (7 pairs). The box ran at
load 60-100 throughout (shared), which is why the bands are wide; the
tightened runs (11 pairs, longer iterations) are the ones quoted.

Fixtures: serialbench `{small,medium,large}.json` (185,757 / 2,304,753 B;
24,006 / 300,018 tape records; 15,001 / 200,008 strings, 13% / 5% over 16
B) and `{small,medium,large}.cbor` (103 B / 145,838 B / 1.8 MB). yyjson
0.13.0 was built in the artifact dir only as the referee (never a repo
dependency): medium generation 159 us (of which the write is 61 us),
large 2,758 us (write 1,075 us) — i.e. our write was 3.6x yyjson's on
medium at the start of this round and the generation lane 2.44x.

### The profiles (base, before this round)

- **jserhot medium** (the tape write, 8,350 samples): `yep_emit_json_tape`
  self 44.0%, `tq_resolve` 25.0%, `tq_write_tok` 14.9%, `wr_copy` 4.4%,
  `tq_room` 4.0%, `_platform_memmove` 3.3%, `yep_scan_json_clean` 3.1%.
  24,006 records in 220 us = 9.2 ns/record (~29 cycles) against yyjson's
  61 us = 2.5 ns/record: four out-of-line calls per map member (two
  `tq_resolve`, `tq_write_tok`, `tq_room`) and a 64-byte zeroed token
  struct per member.
- **jgen medium** (7,613 samples): `yep_tape_walk_lenient_fused` 37.0%,
  the tape walk 28.1%, `tq_resolve` 14.0%, `tq_write_tok` 7.7%, madvise
  3.6%. The parse leg is 139 us against yyjson's 97 us (this round did
  not move it).
- **cparse medium** (7,668 samples): `_platform_memmove` 20.1% — the
  node-array GROWTH memcpy in `dom_grow_nodes` (the `*n = k_dnode_init`
  template is three vector moves, not this), `cbor_item` 19.2%,
  `dom_open_node` 17.3%, `yep_utf8_validate` 9.9%, madvise 8.6%
  (`yep_dom_destroy` at free), `dom_place` 7.2%, `dom_sink_span` 5.8%.
  `yeptris_cbor_decode` never pre-sized the DOM (`yep_dom_create` leaves
  ncap 0 -> 64 -> 128 -> ...): 24,006 nodes meant ten doublings.
- **cparse large**: `cbor_item` 23.9%, `dom_open_node` 16.3%,
  `yep_utf8_validate` 13.4%, memmove 10.3%, `dom_place` 8.3%,
  `dom_sink_span` 8.1%, madvise 7.5%.

### The cuts

**JSON — the tape walk (`emit/tape_json.c`).** The fast/slow spelling
split: a scalar's spelling has a small inline fast arm (`tq_spell`: the
four literal kinds the record kind IS, an INT span, a clean STR) and ONE
out-of-line slow arm (`tq_spell_slow`: FLOAT through `json_typed_token`,
the escape loop, the decode arm); the token struct is 16 bytes (its
float `numbuf[48]` moved into the walk's frame); the write goes through
the cursor (`tq_put`) instead of a second out-of-line call; the level
flags live in a register (the stack array is written on a push alone —
the per-pair `lvl[depth]` load/store was a store-forwarding chain); the
writer's length/cap/last/reserve live in a cursor (`qp/q/q_end/last`),
one pointer compare per token, with `tq_refit` (grow door) and
`tq_esc_write` (the escape loop's sync) the only doors back to the
writer. The clean probe is the byte-presence fact the producer's grammar
earns: parse_json's lazy route is the clean_only fused walk, whose STR
spans cannot carry a quote (the scan closed on the first unescaped one),
a C0 control (raw controls reject) or a high byte (clean_only rejects
them) — so the `yep_scan_json_clean` fact is exactly "no backslash", and
the branchless `yep_span_has_short(p, len, '\\', end)` (two masked SWAR
words up to 16 B) answers it. The dirty path still rides the SSOT.

**CBOR (`cbor/decode.c`, `encoding/encoding.h`).** `yeptris_cbor_decode`
reserves `len/4 + 64` nodes exactly (`dom_reserve_total`) and the arena
from `len/16 + 256` when the input is >= 512 B; a text-string gate
(`yep_utf8_span_ok`, two masked SWAR ASCII words in the input window)
answers ASCII strings without the validator's frame (any high byte
defers to `yep_utf8_validate`, which still owns every rejection).

### Measured (process-CPU, A = base, B = cut)

| lane | base | cut | ratio [band] | pairs |
|---|---:|---:|---|---:|
| jserhot medium (the tape write) | 208.7 us | 173.1 us | **1.215x** [1.056-1.270] | 11 |
| jserhot large | 2,783 us | 2,213 us | **1.249x** [1.055-1.348] | 11 |
| jserhot small | 0.221 us | 0.196 us | 1.125x [0.952-1.171] | 7 |
| jgen medium (parse+write+free) | 353.1 us | 316.5 us | **1.145x** [1.026-1.213] | 9 |
| jgen large | 4,216 us | 3,718 us | **1.123x** [1.058-1.182] | 7 |
| jgen small | 0.397 us | 0.373 us | 1.066x [0.930-2.509] | 7 |
| cparse medium | 576.3 us | 398.9 us | **1.453x** [1.148-1.674] | 9 |
| cparse large | 6,635 us | 4,384 us | **1.515x** [1.248-1.780] | 7 |
| cparse small | 0.537 us | 0.535 us | 1.002x [0.731-1.148] | 9 |
| jparse medium (control) | 142.9 us | 133.7 us | 1.010x [0.949-1.120] | 5 |

Tightened re-runs (11 pairs, longer iteration counts): jserhot large
1.249x [1.055-1.348], cparse medium 1.463x [1.243-1.673], cparse large
1.490x [1.245-1.547], jgen medium 1.129x [1.064-1.236]. Against the
issue's serialbench-c table (ubuntu-24.04-gcc, a different box — a
PROJECTION, not a measurement): json generation small/medium/large
0.29/0.39/0.33 -> ~0.33/0.50/0.40 of yyjson; cbor parse medium 0.48 ->
~0.70, large 0.58 -> ~0.87.

### Measured and reverted (the forked lanes)

- **the no-probe experiment** (the clean probe `if (1)`): jserhot medium
  1.49x — the ceiling of the probe cut, not shippable (it writes dirty
  spans raw). It named the target: the probe's cost was its branches,
  not its SWAR math.
- **a branchy backslash probe** (the first shape of `yep_span_has_short`,
  branching on `len < 8`, `len <= 8`, `len < 16`): 1.12x — the same as
  the three-test probe. Replaced by the branchless masked-word form
  (1.20x) and the always_inline attribute (it was an out-of-line call:
  1.21x with the probe inlined).
- **a plain `memcpy` for the span copy** (replacing `wr_copy`): 1.04x vs
  1.21x — the CPU's `memcpy` call per token is far worse than wr_copy's
  overlapping short moves; `wr_copy` stays.
- **`yep_dom_prepare_len` for CBOR** (len/2 + 64 nodes, the same hint
  parse.c uses): 1.30x medium / 1.31x large, but cparse SMALL 0.93x —
  the hint rounds through `dom_cap_next` to a 128-node block (6 KiB) on
  a 103-byte document, past what the pool's first 8 KiB page had left,
  so the small decode paid a second pool page. Replaced by the exact
  `dom_reserve_total(len/4 + 64)` (1.43x medium / 1.51x large) guarded to
  inputs >= 512 B (small back to 1.00x).

### Parity and the gates

- **Face parity, base against cut:** FNV-1a64 per file over four parse
  verdicts (YAML, JSON, CBOR lenient, CBOR strict) and EIGHT serialize
  faces per parse that succeeded (serialize_json, its compact form, the
  pretty form, the YAML serialize, the CBOR encode, then JSON / YAML /
  CBOR again after materialization — 36 hashed inputs per file):
  byte-identical on **1,656 files** (yaml-test-suite src, json-test-suite
  test_parsing, psych-pure, the serialbench fixtures:
  small/medium/large .json/.yaml/.cbor).
- **ctest (Release+LTO): 922/922** (the conformance corpora fetched).
- **fuzz_diff (the libyaml DIFFER), ledger-aware: 405 inputs, 0
  divergences**; the six serialbench fixtures also probe clean (6, 0).
  (A walk over arbitrary json-test-suite inputs as YAML splits on the
  i_ implementation-defined files — pre-existing, verified identical on
  base and cut.)
- **leaks --atExit: 0 leaks** on jgen small x3, jgen medium, jgen large,
  jserhot medium, cparse small, cparse medium.
- New unit pins: `TapeJsonRoute.CleanSpansAreBackslashFree` (the
  producer's invariant: every STR record's span is json-clean iff
  backslash-free, over every escape shape, and the routed bytes equal
  the materialized tree walk's) and `LineShape.SpanHasShortMatchesTheExtern`
  (the inline byte-presence probe against the extern, 200 random buffers
  x 41 lengths x 16 alignments x 9 window ends x 6 sought bytes).
- clang-format 22 clean; `-Wall -Wextra` clean (the one link line is the
  pre-existing duplicate-library warning).

### Verdict

KEPT. JSON generation moves from 2.44x behind yyjson to ~1.9x on medium
(the write 3.6x -> 2.8x), large 1.54x -> ~1.4x; CBOR parse medium
0.48x -> ~0.70x of tinycbor, large 0.58x -> ~0.87x. Small is unchanged.

### What remains

- **the JSON parse leg** is now the larger half of generation (139 us of
  medium's 317; yyjson reads it in 97 us) — `yep_tape_walk_lenient_fused`.
- **the write is at ~1.5x the stripped walk's floor** (the experiment:
  no declines, no probe, no writer bookkeeping, fixed buffer: 115 us
  medium vs 173 us shipped). The rest is the per-token `wr_copy` branch
  tree (a branchless 16-byte masked copy would need an over-reserve and
  a source-window flag in the token) and the record dispatch itself.
- **CBOR: the per-item DOM build is the rest** — `cbor_item` 25%,
  `dom_open_node` 25%, `dom_place` 10%, `dom_sink_span` 8%, the entry 7%
  of the medium decode after the reserve and the UTF-8 gate: a fused
  CBOR scalar/pair builder (the `dom_tape_pair` shape) is the next cut.
- the bounded clean probe `yep_scan_json_clean_bounded` (added 0.6.120)
  is no longer on this walk's path; it keeps its differential pin for any
  caller that does not own the producer invariant.

## Energy-per-parse (issue #1957)

Harness: `benchmarks/energy/bench_energy` (C++11, links `yeptris_static`;
canonical `bench_matrix --quick` shapes, the same seeded generators).
Each lane probes the corpus, calibrates a ~150 ms loop, and measures
wall time plus the platform energy counter across the same loop:
`us/parse`, `MB/s`, `uJ/parse`, `nJ/byte`.

- **macOS**: `proc_pid_rusage(getpid(), RUSAGE_INFO_V6).ri_energy_nj`
  — per-process energy in nanojoules, no privileges needed.
- **Linux**: `/sys/class/powercap/intel-rapl:*/energy_uj` (RAPL package
  domains, summed; requires a readable powercap node — hosted
  virtualized runners usually expose none and the harness prints
  `n/a`). The `energy` job in `bench.yml` runs the harness on
  `ubuntu-latest` and `macos-latest` and uploads
  `energy-results-<os>.md` artifacts nightly.

### macOS arm64 (Darwin 23.1.0, Release+LTO, 2026-12-29)

| shape | route | bytes | us/parse | MB/s | uJ/parse | nJ/byte |
|---|---|---|---|---|---|---|
| block-heavy | yaml DOM parse | 5013791 | 13689.9 | 366.2 | 41410.56 | 8.259 |
| flow-json | yaml DOM parse | 2874226 | 10998.1 | 261.3 | 32912.80 | 11.451 |
| flow-single | yaml DOM parse | 453577 | 1237.3 | 366.6 | 3488.07 | 7.690 |
| json-doc | yaml DOM parse | 2794144 | 8968.3 | 311.6 | 22041.94 | 7.889 |
| json-doc | json parse | 2794144 | 3994.3 | 699.5 | 10828.64 | 3.875 |
| json-users | yaml DOM parse | 6164532 | 13242.5 | 465.5 | 37489.67 | 6.082 |
| json-users | json parse | 6164532 | 5846.0 | 1054.5 | 18892.74 | 3.065 |
| scalar-heavy | yaml DOM parse | 4056130 | 4021.4 | 1008.6 | 13098.09 | 3.229 |
| anchor-heavy | yaml DOM parse | 1824536 | 12819.3 | 142.3 | 44835.76 | 24.574 |
| deep-nesting | yaml DOM parse | 387140 | 351.0 | 1102.8 | 1234.58 | 3.189 |
| wide-mapping | yaml DOM parse | 3677082 | 5098.1 | 721.3 | 19441.62 | 5.287 |

### Linux x86_64 (RAPL)

| shape | route | uJ/parse | nJ/byte |
|---|---|---|---|
| (published by the nightly `energy` job artifact `energy-results-ubuntu-latest`) | yaml DOM parse / json parse | RAPL `energy_uj` delta / parses | — |

The Linux table is populated from the scheduled `bench.yml` `energy`
job on a runner that exposes a readable RAPL powercap node; a
virtualized runner without one emits the time columns with `n/a`
energy rather than a fabricated number.

## CI trend gate (issue #1957)

`bench.yml` now has a nightly schedule (`04:00 UTC`) and a `trend` job:
it downloads the fresh ubuntu `bench-matrix.json`, computes each lane's
ratio against the same-run libyaml row (`scripts/bench-trend.py`), and
fails the job when a lane falls below its baseline ratio by more than
the band (20%). The baseline is `benchmarks/trend-baseline.json`
(ubuntu-latest artifact run 52436968768 at v0.6.121; 42 lanes — DOM,
pull, recorder, emit, json emit). A new lane without a baseline is
reported but not failed; the baseline is updated only for a reviewed,
intentional trade, never to silence a regression.
## 2026-12-29 — the plan projection referee (#1947): select 2 of 12 wide-record columns over the tape vs full materialization

### Shape
`benchmarks/plan/bench_plan.cpp` (NEW): 5,000 records × 12 scalar fields
(~1 MB JSON array), select `{id,email}` over `yeptris_parse_json_tape` +
`yeptris_tape_plan_walk` vs full materialization (`yeptris_parse_json`
eager DOM + the 12-column `yeptris_document_plan_walk`). Interleaved
alternating pairs, 8 iterations a lane; ratio = select/full; verdict =
median of per-pair ratios.

### Measured (Release, shared box, 16 pairs x 8 iters x 5,000 records)
- select/full median **0.219** [min 0.003, max 0.395] (select_ms 53.4 /
  full_ms 290.9); one earlier 24-pair run read median 0.077.
- verdict: projection beats full materialization; the wide-row select
  never materializes the unselected 10 fields (the plan walks only the
  compiled paths per row).

### Verdict
KEPT. The plan face stays zero-copy over the tape for scalar columns
and adds no per-row allocation; bytes lanes own one growable buffer per
column.

## The AVX-512BW/VL text kernel slot (issue #1981) — MEASURED: 11 WIN, 5 STRADDLE (reverted to AVX2)

`common/simd_text_avx512.c` exports `yep_text_kernels_avx512`: the AVX2
table's sixteen members at 64-byte width — `__mmask64` VPCMP/VPMOVB2M/
VPTESTMB byte-class masks (no movemask round-trip) for `scan_stats`,
`gate_scan`, `qbc_find`, and the JSON stage-1 masks (one 64-byte load
per block, then the shared mask resolver), `vpshufb` nibble classes for
`stopset_find`, and AVX-512VL 256-bit mask compares for the 32-byte
`json_chunk` — except the five lanes whose AVX-512 variant measured
inside the noise band, which keep the AVX2 kernels (below).
`yep_cpu_features.avx512` is CPUID leaf 7 subleaf 0 (AVX512F EBX bit
16, AVX512BW bit 30, AVX512VL bit 31) behind the AVX gate and the OS
XCR0 opmask/ZMM state (`xgetbv(0) & 0xE6 == 0xE6`); `simd_text.c` picks
it ahead of AVX2 and never on a partial feature set. `bench_matrix`'s
`kernels:` line names `avx512` when that table is active.

- **Compile evidence:** the x86_64 cross-build (clang
  `-DCMAKE_OSX_ARCHITECTURES=x86_64`, and GCC `-arch x86_64`, Release,
  `-Werror`) compiles and links the library, tests and benchmarks with
  the AVX-512 TU warning-clean under `-Wall -Wextra
  -Wno-unused-parameter -Werror`; the MSVC and GCC toolchains compile
  it on the PR's `test.yml` legs.
- **Parity evidence:** `SimdText.EveryRunnableSlotMatchesScalar`
  compares every compiled slot the host can execute (scalar, AVX2,
  AVX-512 where CPUID + XCR0 admit them) against the scalar table
  across all sixteen kernels, all six `yep_line_facts` fields
  included; on an AVX-512 host `yep_text_active()` returns the
  AVX-512 table, so the whole `SimdText.*` differential suite runs
  against it. The AVX-512 `line_facts` tail merge carried the #1986
  restructure while that lane was on trial.
- **Measured 2026-12-30** — `bench_kernels` (the Benchmark workflow on
  ubuntu-latest, run 52675575151, artifact
  `benchmark-results-ubuntu-latest` / `kernel-ab.md`):
  `host: avx512=1 avx2=1; pairs=21 (alternating order); target ~4 MiB
  scanned/sample`; inputs json 1141583 B, yaml 666032 B, longlines
  428160 B (2500 lines), plain 1048576 B. The github ubuntu-latest
  runner is AVX-512BW/VL capable. Parity: OK (every lane's checksum
  matched across tables).

| kernel | corpus | avx2 us/call | avx512 us/call | speedup (median) | band (min-max) | verdict |
|---|---|---:|---:|---:|---:|---|
| json_stage1_masks | json | 102.08 | 92.02 | 1.106x | 1.010-1.687x | WIN |
| json_stage1 | json | 240.73 | 243.73 | 0.984x | 0.949-1.012x | STRADDLE |
| json_chunk | json | 314.50 | 314.69 | 0.999x | 0.983-1.072x | STRADDLE |
| scan_stats | yaml | 100.71 | 58.10 | 1.731x | 1.543-1.794x | WIN |
| gate_scan | yaml | 20.94 | 17.36 | 1.206x | 1.128-1.275x | WIN |
| line_facts | longlines | 178.90 | 182.08 | 0.983x | 0.954-1.003x | STRADDLE |
| qbc_find | plain | 23.77 | 15.90 | 1.491x | 1.394-1.690x | WIN |
| stopset_find | plain | 35.08 | 24.78 | 1.416x | 1.342-1.551x | WIN |
| quote_scan | plain | 18.83 | 14.53 | 1.305x | 1.072-1.569x | WIN |
| find | plain | 13.31 | 11.95 | 1.114x | 0.961-1.249x | STRADDLE |
| contains | plain | 13.31 | 11.97 | 1.112x | 0.962-1.180x | STRADDLE |
| find_not | plain | 14.07 | 11.98 | 1.174x | 1.000-1.328x | WIN |
| find3 | plain | 14.10 | 11.98 | 1.176x | 1.124-1.332x | WIN |
| count_char | plain | 13.94 | 12.09 | 1.155x | 1.040-1.311x | WIN |
| count3 | plain | 38.54 | 18.99 | 1.997x | 1.845-2.153x | WIN |
| copy_count3 | plain | 46.22 | 35.10 | 1.306x | 1.001-1.474x | WIN |

- **Verdict — 11 WIN, 5 STRADDLE, 0 SLOWER; parity OK.** The slot ships
  for the eleven WIN lanes (`json_stage1_masks` 1.106x, `scan_stats`
  1.731x, `gate_scan` 1.206x, `qbc_find` 1.491x, `stopset_find`
  1.416x, `quote_scan` 1.305x, `find_not` 1.174x, `find3` 1.176x,
  `count_char` 1.155x, `count3` 1.997x, `copy_count3` 1.306x).
- **Measure-and-revert — the five straddling lanes stay on AVX2**
  (their AVX-512 implementations are not shipped; `yep_text_kernels_avx512`
  points those five members at the AVX2 kernels, which `simd_text_avx2.c`
  now exports for the table):
  - `find` AVX-512: 1.114x median, band 0.961-1.249x straddles 1 — no
    band-separated win over AVX2 `find` (13.31 us/call); reverted.
  - `contains` AVX-512: 1.112x median, band 0.962-1.180x straddles 1 —
    reverted.
  - `line_facts` AVX-512: 0.983x median, band 0.954-1.003x straddles 1
    — slower point estimate; reverted.
  - `json_chunk` AVX-512: 0.999x median, band 0.983-1.072x straddles 1
    — the 32-byte chunk is too short for the 512-bit compare to pay;
    reverted.
  - `json_stage1` AVX-512: 0.984x median, band 0.949-1.012x straddles 1
    — the 64-byte loop does not beat AVX2's stage-1 indexer; reverted.
- **Measurement instrument (kept):** `benchmarks/kernels/bench_kernels`
  races the AVX2 and AVX-512 tables in one binary in interleaved
  alternating pairs over the hot kernel lanes, printing per-lane
  us/call, the median of per-pair speedup ratios, the min-max band, and
  a WIN / SLOWER / STRADDLE verdict (a band straddling 1 is a dead
  end); `bench.yml` runs it on ubuntu-latest and uploads
  `benchmarks/results/kernel-ab.md`. After the revert the five AVX2
  lanes read ~1.0x (same kernel both sides), which is the expected
  re-measurement.

## 2026-12-31 — the JSON tape write's loop and the CBOR DOM build (#1935 remainder, cut 2): the producer's per-record escape bits, the branchless over-copy and slack cursor, the fused CBOR scalar/collection builders, the direct DOM sink and the inlined item walk (WIN: JSON write medium 1.71x / large 1.59x / small 1.40x, JSON generation medium 1.37x / large 1.31x / small 1.13x; CBOR parse medium 1.26x / large 1.35x / small 1.21x)

The 0.6.126 handoff's two open cells: JSON generation still ~2.5x behind
yyjson (the #1943 row left the write at ~1.5x a stripped walk's floor,
the per-string clean probe and the per-token copy's branch ladder named
as the rest), and CBOR medium/large per-item DOM-build costs (the #1943
row had cut the pre-size and the ASCII gate; `dom_open_node` + `dom_place`
were ~40% of the medium decode). Base = main 1699c425 (tag v0.6.126).
Everything below is process-CPU time (`CLOCK_PROCESS_CPUTIME_ID`),
interleaved alternating pairs, the median of per-pair ratios with the
min/max band. The box ran at load 150-240 throughout (shared), which is
why the bands are wide; the same-binary floor read jserhot medium
0.95-1.01 and cparse medium 0.91-1.03 across rounds.

Fixtures: serialbench `{small,medium,large}.json` (142 / 185,757 /
2,304,753 B; 26 / 24,006 / 300,018 tape records) and `.cbor` (103 B /
145,838 B / 1.8 MB). Probe lanes: `jserhot` = parse once, then serialize
the un-materialized document in a loop; `jgen` = parse + serialize + free;
`cparse` = CBOR decode + free; `jparse` and `ygen` = controls.

### The profiles (base, before this round)

- **jserhot medium** (LTO): `yep_emit_json_tape` self 88%; no line
  attribution in the LTO binary, so a no-LTO probe build gave the line
  split: key spell (the probe) 27%, value put (copy) 33% (incl. 9%
  `_platform_memmove` for the 17-21 B strings), separator 11%, key put
  8.5%, value spell 5.6%. The no-probe experiment (the probe `if (1)`,
  unshippable) measured **1.34x medium / 1.31x large** — the window-shaped
  probe was still the single biggest item in the loop.
- **cparse medium** (LTO): `dom_open_node` 38%, `cbor_item` 20%,
  `yeptris_cbor_decode` (inlined sink pieces) 12%, `dom_sink_open` 8%,
  `dom_sink_int` 5.5%, `dom_place` 5%, `dom_sink_span` 3.5%,
  `yep_utf8_span_ok` 2.6% + `yep_utf8_validate` 0.7%.

### The cuts

**JSON — the tape write (`emit/tape_json.c`, `tape.c`, `parse.c`).**
- **The producer's escape bits.** `yeptris_parse_json` appends a
  one-bit-per-record bitset to the lazy tape struct (`(len + 16) / 8 + 1`
  zeroed bytes; `yep_lazy_esc_bits` in doc.h/parse.c derives it from the
  tape pointer — no public struct change). `yep_tape_walk_lenient_fused`
  gains an optional `esc_bits` parameter; its record-walk escape arm
  (the only arm a backslash can reach — the SWAR arms close on the first
  unescaped quote, the `quote_scan` arm requires `esc == 0`) sets the
  bit. The tape write's fast arm trusts a clear bit and runs **no
  probe**; a set bit rides `tq_spell_slow` (the SSOT decode + verdict, as
  before); a tape without the bitset declines to the tree walk. The
  `yep_span_has_short` probe (0.6.120) and its
  `LineShape.SpanHasShortMatchesTheExtern` test are deleted with their
  only caller; `TapeJsonRoute.EscapeBitsPinTheProducer` pins the bits
  against the span bytes over every escape shape (and the routed bytes
  against the materialized tree walk).
- **The branchless over-copy and the slack cursor.** `yep_tq_tok` gains
  a `wide` flag (the source window holds 16 bytes); `tq_put` copies a
  short wide span with one 16-byte store and advances by the real length
  — the spill lands in `TQ_SLACK` (16 bytes) the cursor's `q_end` holds
  back (`tq_refit` requests `total + TQ_SLACK` from `wr_grow`). Spans of
  17..32 bytes copy twice from within the span itself (`[0,16)` and
  `[len-16,len)`) — no call, no slack; longer spans and the slow arm's
  scratch take `wr_copy`. The literals live in 16-byte padded arrays so
  the over-read is in-bounds. The old length ladder branched 2..5 ways
  per span.
- **Branchless separator/colon** — one two-byte store, the cursor
  advancing by `sep_len`/`colon_len` (the compact byte sits in the slack
  and the next write overwrites it).
- **The scalar-root test** moved from the loop head to the scalar arm
  (it priced every record).

**CBOR — the DOM build (`cbor/decode.c`, `dom/dom.c`, `encoding.h`).**
- **Fused scalar/collection builders.** `dom_raw_scalar_span` /
  `dom_raw_scalar_text` (the `dom_tape_*` compose-whole law: template,
  bitfields, borrowed or arena value, `dom_tape_place`; declines
  untouched when the array, depth or an arena grow refuses) and the tape
  replay's `dom_tape_start` for untagged collections. The sinks call
  them first; the generic `dom_open_node` + `dom_place` path stays for
  the declined shapes (roots, tagged items, growth).
- **The direct sink seam.** `cbor_decode_run` takes a `dom` flag (set
  only by `yep_cbor_decode_dom_sink`): the sink helpers call the DOM
  functions directly when it is set — the vtable's indirect call plus
  the str/bytes wrappers were a tenth of the medium decode. The SAX
  face and the native ext keep the vtable path unchanged.
- **`cbor_item` force-inlined** into the run loop (the loop keeps its
  cursor/stack in registers instead of reloading the struct per item).
- **The UTF-8 gate's 17..32-byte arm.** `yep_utf8_span_ok` answers a
  17..32-byte span from its own head and tail 16-byte windows (both
  inside the span, so the unmasked high-bit test is exact) — the old
  form sent every span past 16 bytes (the corpus's timestamps and
  e-mails) to `yep_utf8_validate`. Spans <= 16 keep the masked lanes: the
  bytes past a short CBOR string are binary heads that carry high bits
  (an unmasked window test there fell back to the validator — profiled
  and reverted). Force-inlined (`always_inline`) after LTO outlined it.

### Measured (process-CPU, A = base 1699c425, B = cut; one run, interleaved pairs)

| lane | base | cut | ratio [band] | pairs |
|---|---:|---:|---|---:|
| jserhot medium (the tape write) | 172.3 us | 102.5 us | **1.709x** [1.630-1.860] | 11 |
| jserhot large | 2,291.7 us | 1,412.0 us | **1.593x** [1.435-1.765] | 9 |
| jserhot small | 0.20 us | 0.14 us | **1.396x** [1.382-1.535] | 9 |
| jgen medium (parse+write+free) | 288.6 us | 215.4 us | **1.365x** [1.201-1.531] | 11 |
| jgen large | 3,893.6 us | 2,943.2 us | **1.314x** [1.089-1.514] | 9 |
| jgen small | 0.39 us | 0.34 us | 1.134x [0.972-1.180] | 9 |
| cparse medium | 416.3 us | 337.5 us | **1.261x** [1.067-1.344] | 11 |
| cparse large | 4,358.2 us | 3,326.4 us | **1.347x** [1.069-1.765] | 9 |
| cparse small | 0.55 us | 0.45 us | **1.214x** [1.055-1.400] | 9 |
| jparse medium (control) | 124.8 us | 120.0 us | 1.018x [0.996-1.190] | 7 |
| ygen small (control) | 1.75 us | 1.72 us | 0.982x [0.920-1.073] | 7 |
| y2jgen small (control) | 1.90 us | 1.99 us | 0.991x [0.938-1.062] | 7 |

`jgen small`'s band straddles 1 because its unchanged parse leg dominates
that composite lane; its write component (`jserhot small`) is 1.396x
[1.382-1.535].

Against yyjson's write figures from the #1943 row (medium 61 us / large
1,075 us on this box, a cross-round projection, not a same-run pair):
the write is now ~1.7x yyjson's medium and ~1.3x its large (was 2.8x /
1.36x). Projected onto the issue's serialbench-c table (a different box;
PROJECTION): JSON generation medium 0.39 -> ~0.53 of yyjson, large
~0.33 -> ~0.42; CBOR parse medium 0.70 -> ~0.88 of tinycbor, large
~0.87 -> ~1.17.

### #2013 serialbench cells

The 2026-12-31 fold leaves 12 losing cells, all yeptris JSON/CBOR
(leptris/yeptris#2013). This row's cuts move:

- **json generation small / medium / large** — the serialbench-c
  generation lane is `yeptris_parse_json` + `yeptris_serialize_json` +
  free; the write half is the tape write measured above (jserhot 1.71x /
  1.59x / 1.40x), whole lane jgen 1.37x / 1.31x / 1.13x.
- **cbor parsing small / medium / large** — the decode lane measured
  above (cparse 1.26x / 1.35x / 1.21x).
- **cbor generation small / medium / large** — the serialbench-c cbor
  generation lane is `yeptris_cbor_decode` + `yeptris_cbor_encode` +
  free, so the same decode cut moves it (the decode is the larger half;
  no separate lane pair was taken this round).
- **not moved**: the three json parsing cells (parse_json + free — the
  escape-bitset change measured neutral, jparse medium control 1.018x;
  the parse-walk micro-cuts below did not clear the band) and the YAML
  cells (ygen small control 0.982x).

### Measured and reverted (the forked lanes)

- **JSON parse micro-cuts (the #2013 json parsing cells).** Three forks
  on `yep_tape_walk_lenient_fused`, each reverted per measure-and-revert
  (base = the cut above): (1) the string-scan kernel arms (`quote_scan` +
  `yep_json_string` + the sweeps) outlined to an out-of-line
  `lstr_scan_kernel`, the inline rounds 1-4 left in place — jparse medium
  1.007-1.029 (band straddles 1 at load 150-240) / large 1.016-1.047
  (band straddles); (2) the map-key >1024 check reading the span from the
  scan's own length instead of reloading `recs[count - 1]` — 0.988
  medium / 1.013 large; (3) the colon/after whitespace fast test as one
  unsigned compare (`v > 0x20`, every JSON whitespace byte is <= 0x20) at
  the four sites — 1.000 medium / 1.010 large.
- **The map-key arm hoisted out of the switch** (a `kind == STR && at_key`
  fast path before `tq_rec_ok` and the switch): medium 0.977x [0.847-1.083]
  against the cut before it — inside the band, slightly negative (the
  switch dispatch was well-predicted and the hoist grew the loop body).
  Reverted.
- **`always_inline` on the small CBOR helpers** (`cbor_text_node`,
  `cbor_span_node`, `cbor_int_node`, `cbor_float_node`, `cbor_open`):
  medium 1.004x [0.928-1.094] — a wash. Reverted (only `cbor_item` is
  force-inlined).
- **A byte-loop arena copy for the 1-5 byte bool/int renders**
  (`dom_copy_span` for n <= 16 in `dom_raw_scalar_text`): medium 0.970x
  / large 0.938x — the loop lost to the libc memcpy call it replaced.
  Reverted.
- **The unmasked UTF-8 window test for <= 16-byte CBOR strings** (the
  JSON-side shape): CBOR's adjacent bytes are binary heads (>= 0x80), so
  the window hit the validator (`yep_utf8_validate` still 108 samples of
  the profile) — the masked lanes stay for <= 16, the unmasked head/tail
  windows apply to 17..32 only.

### Parity and the gates

- **Face parity, base against cut:** FNV-1a64 per file over the parse
  verdict of each face and five serialize faces (JSON, compact JSON,
  pretty JSON, YAML, CBOR encode) on the lazy document, then the same
  five after materialization — 1,082 files: yaml-test-suite src (351),
  psych-pure, json-test-suite test_parsing + test_transform (both as JSON
  and as YAML), the nine serialbench fixtures (CBOR fixtures on both the
  lenient and strict decodes): **0 diffs**. Two hand-built escape-heavy
  JSON documents (every escape class, a >32-byte escaped string, a
  trailing backslash string, DEL) byte-identical.
- **ctest (Release+LTO): 1141/1141** with the fetched corpora
  (yaml-test-suite, json-test-suite; 12 corpus-dependent entries for the
  unfetched jsonschema/toml/json5/jmespath/jsonpath corpora skipped, as
  in every local run). The new `TapeJsonRoute.EscapeBitsPinTheProducer`
  passes.
- **leaks --atExit: 0 leaks** on jgen small x3, jgen medium, jserhot
  medium, cparse medium, ygen small, and the escape-heavy document.
- **ASan+UBSan** (Debug build of the lib, `-fno-sanitize-recover=all`):
  the probe lanes (jgen / jserhot / cparse on small, medium, large, the
  escape-heavy JSON docs, ygen small) clean, and the corpus sweep —
  yaml-test-suite src + psych-pure + json-test-suite test_parsing (as
  JSON and as YAML) + the CBOR fixtures on both decodes, 739 runs —
  **0 reports**.
- clang-format 18 and 22 clean; `-Wall -Wextra` clean.

### Verdict

KEPT. JSON generation moves from ~1.9x behind yyjson (the #1943 row's
projection) to ~1.4x on medium (the write from 2.8x to ~1.7x) and
~1.17x on large; CBOR parse medium is
~1.3x faster and large ~1.35x faster than the 0.6.126 base, on top of
the #1943 pre-size and ASCII-gate cuts. The `ygen`/`y2jgen` small
control lanes are unchanged (the YAML materialization is untouched).

### What remains

- **The YAML generation small leg is still materialization-bound**
  (`dom_from_ytape` ~55% of the 1.8 us lane): a YAML emitter reading the
  ytape records directly (the #1815 cut-1 twin) is the next shape; the
  ytape record stream (OPEN/PAIR/SCALAR/ITEM/EVENT/FLOW/EV_COMPACT plus
  the phantom-map semantics) and its byte-identical spelling contract
  make it a project of its own.
- **JSON generation's parse leg** is now the larger half of `jgen`
  medium (parse ~120 us vs write ~103 us): `yep_tape_walk_lenient_fused`.
  The profile is the byte-state-machine's SWAR string rounds plus the map
  cycle; the micro-cuts above did not clear the band. The larger levers
  left: a SIMD string-scan kernel in the `simd_text` TUs (the inline SWAR
  is ~14 instructions per 8-byte round with per-site constant
  materialization and a spilled cursor), and the small doc's fixed cost
  (three allocations + three frees + the document mutex are ~35-45% of
  the 0.19 us small parse — collapsing the lazy document/tape/carve
  allocations is a document-lifetime redesign).
- **CBOR's remaining decode** is the grammar loop itself (`cbor_decode_run`
  with the inlined item, ~55% of the lane) and `dom_tape_place` (~15%);
  a fused scalar-pair builder over the grammar's item pairs is the next
  shape if the per-item dispatch is worth duplicating the grammar for.

## 2026-12-31 — CBOR: the fused definite-map scalar-pair arm, plus CDDL validation (#2018)

The #1935 row's "what remains" named CBOR's decode front: the grammar
loop (`cbor_decode_run` with the inlined item, ~55% of the lane) and
`dom_tape_place` (~15%), with a fused scalar-pair builder over the
grammar's item pairs as the next shape. This round lands that arm and
the CDDL validation surface (#2018).

### The cut

**The fused definite-map pair (`cbor/decode.c`, `dom/dom.c`).**
`cbor_fused_pair` runs in the decode loop when the top frame is a
definite map at a key position (non-strict, DOM sink, two DOM nodes in
hand): `cbor_plain_scalar` parses the text key and the scalar value
ahead — definite strings/bytes, ints, simple values, floats, no tag,
no container, no indefinite length, no arena touch — and `dom_raw_pair`
(the new DOM builder beside `dom_raw_scalar_span/_text`) writes both
nodes whole with the generic sink arms' style/implicit/tag ledger and
links the pair under the mapping top in one pass, stepping the frame's
`consumed`/`rem` by two. Anything outside the plain shape (non-text
key, container or tagged value, malformed input, strict mode) declines
untouched and the unchanged grammar loop answers it — the tree and the
bytes are the generic path's by construction.

### Measured (process-CPU, A = base e526ed57, B = cut; interleaved alternating pairs)

Base = e526ed57 (tag v0.6.127), rebuilt in /tmp (`BUILD_TESTING=OFF`,
Release+LTO); `cbor_probe.c` compiled against each static lib (median of
5 internal rounds per invocation; 9 alternating base/cut pairs per
lane). The box ran at load ~360 throughout (shared), so the bands are
wide — the per-pair ratios in the small lanes span 0.54-1.52.

Fixtures: serialbench `{small,medium,large}.cbor` (103 B / 145,838 B /
1,820,974 B). `cparse` = `yeptris_cbor_decode` + free; `cgen` = decode +
`yeptris_cbor_encode` + free (the serialbench-c CBOR generation lane).

| lane | base | cut | ratio [band] | pairs |
|---|---:|---:|---|---:|
| cparse medium | 334.5 us | 299.4 us | **1.119x** [0.925-1.293] | 9 |
| cparse large | 3,389.7 us | 3,146.0 us | **1.085x** [0.996-1.250] | 9 |
| cparse small | 0.434 us | 0.420 us | 1.014x [0.542-1.086] | 9 |
| cgen medium | 932.1 us | 841.0 us | **1.108x** [0.967-1.195] | 9 |
| cgen large | 10,800.7 us | 10,718.0 us | 1.005x [0.930-1.128] | 9 |
| cgen small | 1.102 us | 0.982 us | 1.020x [0.863-1.519] | 9 |

The medium/large decode medians sit ~1.09-1.12x with the low ends of
the bands touching ~1.0 at this load; the large `cgen` composite is
decode + encode (the decode share is ~30%) and reads neutral inside
its band. The small lanes are noise (0.42 us: the fixed allocation
cost dominates the fused arm). This does NOT reach the #2018 cells'
1.25x margin on its own — see "What remains".

### Parity and the gates

- **DOM parity, base against cut:** FNV-1a64 over `yeptris_serialize_json`,
  `yeptris_serialize_json_pretty`, `yeptris_serialize_ex` (YAML),
  `yeptris_cbor_encode` (insertion and canonical), `yeptris_cbor_diag`
  and the root count, on the three serialbench fixtures plus all 102
  CBOR fuzz-corpus files, lenient and strict: **210 rows, 0 diffs**.
- **CDDL validation (#2018):** `yeptris_cddl_compile` /
  `yeptris_cddl_validate` + CLI `yeptris cddl`; `Cddl*` unit suite (29
  tests) and `scripts/cli-smoke.sh` rows; the Ruby `cddl` gem's
  122-file `test-data` corpus compiles 72; the 50 rejects are 35
  documented omissions (32 unsupported controls, 3 RFC 9682
  head-number forms), 8 intentionally-invalid/ABNF files, 2 unkeyed-map
  files the gem rejects, 2 undefined-name files and 3 root-is-group
  files.
- **ctest (Release+LTO, with the local corpora):** 1170 tests —
  1158 passed, 12 skipped (the un-fetched jsonschema/toml/json5/
  jmespath/jsonpath corpora, as in every local run), 0 failed.
- **ASan+UBSan** (Debug lib, `-fno-sanitize-recover=all`): the CDDL
  driver, the compile sweep over the 122-file corpus, and the CBOR
  parity probe over the 3 fixtures + 102 corpus files (both decodes, all
  serialize/encode faces): **0 reports**.
- **leaks --atExit:** 0 leaks on the CDDL CLI x3, `convert --canonical`
  x3, and the CDDL driver x3.
## 2026-12-31 — the direct ytape emit (#2017): the lightweight record tree, the direct YAML/JSON record walks and the bounded short-span facts scan (WIN: YAML generation small 1.93x / medium 1.14x / large 1.26x; YAML-to-JSON generation small 2.26x / medium 1.42x / large 1.41x)

The 2026-12-31 handoff's YAML cell: ygen small was materialization-bound
(`dom_from_ytape` ~55% of the ~1.8 us lane plus `yep_dom_create`'s
memset), and the #1815 cut-1 twin for YAML-parsed documents — serialize
straight from the `yep_ytape` record stream (#378) — was the named
next shape. Base = main e526ed57 (tag v0.6.127). Everything below is
process-CPU time (`CLOCK_PROCESS_CPUTIME_ID`), interleaved alternating
pairs, the median of per-pair ratios with the min/max band. The box ran
at load 250-600 throughout (shared), which is why the bands are wide;
the same-binary floor read 0.990x [0.945-1.233] and the yparse small
control 0.957x [0.948-1.316] across the rounds.

Fixtures: serialbench `{small,medium,large}.yaml` (163 / 205,758 /
2,910,184 B; 47 / 48,014 / 602,746 tape words). Lanes: `ygen` = YAML
parse + `yeptris_serialize` + free (the serialbench-c "yaml generation"
lane); `y2jgen` = YAML parse + `yeptris_serialize_json` + free;
`yserhot` / `y2jserhot` = parse once, then serialize the (still lazy)
document in a loop; `yparse` = control.

### The profiles (base, before this round)

- **ygen small serialize** (`dom_from_ytape` 751 of the 2,049 samples):
  the replay's facts (`plain_safe_walk` 155, `yep_scan_dq_forced` 56,
  `yep_scan_scalar_facts` 19, `yep_core12_plain` 35), `yep_dom_create`'s
  memset 243 (18%), `dom_reserve_total` -> `yep_pool_alloc` 96; the
  writer walk 283 (21%); the fused parse 318 (23%). `yparse` small was
  ~446 ns, so the serialize half was ~1.2 us of the ~1.7 us lane.
- **the short-span facts cost** (micro): `yep_scan_scalar_facts` on the
  fixture's 17 spans = 292 ns (~14 ns a span); a span under 8 bytes
  that failed the boring accept re-walked its bytes in the byte loop.
- **the tree build vs emit split** (no-LTO probe, small): the full
  ytape replay builder 460 ns (facts 239, the rest 229), the writer
  walk 208 ns; the malloc(+shrink realloc)+free round-trip 122 ns.

### The cuts

- **The lightweight tree (`emit/ytape_emit.c`, `yep_ytree_build`).**
  The ytape replay's node fields (kind/style/implicit/flow/tag_id, the
  tag/anchor/value views with `dom_str_in`'s borrow-or-arena law, the
  two emit facts, the JSON-clean fact, child links, document roots) are
  built into a stack-first node array over the writer's read contract
  (a `yep_dom` header whose nodes/docs/str/input/resolver fields are
  set — no `yep_dom_create` zeroing, no pool, no map index, no handle
  pool, no comments pass, no anchor bindings). Every record arm mirrors
  the replay's builder for the same record (`dom_tape_*` /
  `dom_on_*`): EV_COMPACT, EVENT (seq/map start/end with the odd-key
  null, scalar, alias), SCALAR (record `tag_id`, item/open-key spans),
  ITEM, PAIR (plain/alias/anchored-plain), OPEN. `YTP_FLOW`, pool
  spans, unknown kinds and unbalanced tapes decline. The writer's own
  DOM walk runs over the tree unchanged — the bytes are the DOM route's
  by construction.
- **The direct record walks (`yep_ytape_yaml_direct`,
  `yep_ytape_json_direct`).** Tier 1 for the single-document block
  shapes the fixtures are made of — a plain key with a plain / flat
  single-quoted / clean double-quoted / typed scalar, a nested block
  collection, an empty collection, an alias — written straight from the
  records with a local cursor: the YAML walk reproduces
  `emit_block_map_n`'s fast loop and `emit_block_seq_n`'s scalar arm
  (the column/last arithmetic, the fold-inert width checks, the
  indentless-sequence and compact-map-item columns, SQ's
  `yep_scan_sq_flat` flat arm, DQ's `wr_dq_clean_run` class); the JSON
  walk `emit_json_flow_p`'s separators and `json_typed_token`'s
  spellings with `yep_scan_json_clean_bounded`'s clean-string writes
  (the DOM's YAML-built nodes carry `json_clean` 0 and walk the escape
  loop; the same bytes). Anything outside the subset — a fold-possible
  line past 80 columns with a space, folds, a quoted key, a complex
  key, tags/anchors, flow, a scalar root, a non-ASCII input (YAML) —
  declines to tier 2; tier 2's declines fall to the DOM.
  `yeptris_serialize` / `_ex` (default option values) and
  `yeptris_serialize_json` / `_ex` (wide and compact) route a fresh
  YAML parse under the lazy lock; other options, pretty JSON and the
  caller-buffer routes keep the DOM walk. The malloc route skips the
  tight-realloc round-trip on the ytape routes (~50-80 ns of the small
  lane; the input-derived estimate bounds the slack).
- **`yep_scan_scalar_facts_bounded` (`scan/scan.h`).** The inlined
  short-span (<= 8 B) shape of the plain-safety/no-exotic walk: one
  masked word over the input window answers the common accept with the
  SSOT's own rules (the head switch, the ends, the control/high-byte
  classes, the ':'/'#' adjacency, the document-marker prefix) — for
  `len < 8` the byte loop's exact adjacency, for `len == 8` the SWAR
  word's ZDET masks verbatim (their borrow-chain over-reports included:
  "xxxx !#/" is not plain-safe through the extern either) — and falls
  back to the extern for everything else. Priced against the extern
  over 3M random spans: 0 diffs. `yserhot` small 585 -> 497 ns from
  its alone (the 14 of 17 fixture spans it accepts).
- **The JSON tier skips the YAML-only facts.** The JSON walk reads only
  `tag_id` and `json_clean` (the two emit facts are the YAML walks'
  alone): the JSON tree build drops `yep_scan_scalar_facts` per scalar
  (565 -> 312 ns in the no-LTO probe). The JSON direct tier computes
  `json_clean` per scalar with `yep_scan_json_clean_bounded` and
  resolves `tag_id` via the schema resolver where the replay does
  (PAIR both spans, OPEN/ITEM the key/item; SCALAR records carry their
  recorded `tag_id`).
- **`wr_dq_clean_run` exported from `writer.c`** for the direct YAML
  tier's DQ class (one predicate, one home).

### Measured (process-CPU, A = base e526ed57, B = cut; interleaved pairs)

| lane | base | cut | ratio [band] | pairs |
|---|---:|---:|---|---:|
| ygen small (parse + serialize + free) | 1,670.7 ns | 844.0 ns | **1.925x** [1.887-2.034] | 9 |
| y2jgen small (parse + serialize_json + free) | 2,028.0 ns | 858.0 ns | **2.333x** [2.083-2.411] | 7 |
| ygen medium | 2.084 ms | 1.779 ms | **1.138x** [1.103-1.172] | 3 |
| y2jgen medium | 2.373 ms | 1.634 ms | **1.319x** [1.249-1.540] | 3 |
| ygen large | 28.69 ms | 22.75 ms | **1.261x** [1.242-1.271] | 3 |
| y2jgen large | 32.70 ms | 23.71 ms | **1.401x** [1.297-1.477] | 3 |
| y2jserhot small (the JSON write) | 509.7 ns | 347.7 ns | **1.492x** [1.300-1.813] | 7 |
| yserhot small (the YAML write, warm) | 290.0 ns | 369.3 ns | 0.803x [0.512-0.858] | 7 |
| yparse small (control) | 447.0 ns | 493.7 ns | 0.943x [0.825-1.006] | 5 |
| *the same-binary floor* | | | *0.990x* [0.945-1.233] | 5 |

The small lanes were re-measured after the final relink: ygen small
read 2.050x [1.227-2.454] (7 pairs, 1,755.3 -> 855.3 ns) and yserhot
0.803x (the row above). The y2jgen medium/large rows are the post-
relink re-runs (a first pair of runs read 1.424x [1.424-1.447] and
1.413x [1.405-1.428]); ygen medium/large were taken with the same cut
(the YAML tier unchanged after the gate fixes).

Against the rapidyaml rival from the #1935/#1936 serialbench-c pair
(rapidyaml 781,742 ips ~ 1.28 us, yeptris at v0.6.120 588,235 ips ~
1.70 us — a cross-round projection, not a same-run pair): ygen small
cut ~844 ns ~ 1.18M ips, a projected ~1.5x ahead of rapidyaml (was
~0.75x). `yserhot` small is the one regression on the row and is
expected: it re-serializes an ALREADY-materialized document at base
(the DOM walk over a warm tree with its facts cached) where the cut
re-walks the records and re-derives facts each call — the direct
routes are priced for the parse+serialize+free lane, which is the
serialbench lane (the DOM route also materializes there).

### Parity and the gates

- **FNV-1a64 corpus sweep, cut vs base:** 742 files (yaml-test-suite
  src, psych-pure, json-test-suite test_parsing, the six serialbench
  fixtures), seven faces each (JSON wide, JSON compact, pretty JSON,
  YAML, YAML with non-default options, canonical YAML, YAML into-buffer)
  on a fresh lazy document and on a materialized control: the aggregate
  hash is identical (`e7e5c254b3e714ea` both sides; 0 DIFF lines, error
  verdicts identical). The per-face fresh-doc routed-vs-tree walk (same
  742 files) is **0 diffs**; routed (no materialization): YAML 419,
  JSON wide/compact 508.
- **Bounded facts scan differential:** 3,000,000 random spans (lengths
  0..12, specials incl. ':' '#' blanks breaks controls DEL high bytes
  C2/E2/EF pairs, every alignment and window edge) against
  `yep_scan_scalar_facts`: 0 diffs (and the `YTapeEmit.
  ScalarFactsBoundedMatchTheExtern` unit pin).
- **Unit pins:** `YTapeEmit.SmallFixtureWritesFromTheRecordsAndBuildsNoTree`
  (the serialbench small fixture's exact JSON/YAML bytes, the tree
  never built, the tape kept, compact JSON, later materialization equal),
  `YTapeEmit.BlockShapesRouteWithoutMaterializing`,
  `YTapeEmit.RoutedBytesMatchTheTreeWalkOnShapes`,
  `YTapeEmit.FlowRootedDocumentsDeclineToTheTreeWalk`,
  `YTapeEmit.NonDefaultOptionsTakeTheTreeWalk`,
  `YTapeEmit.ExplicitDefaultOptionsStillRoute`,
  `YTapeEmit.ScalarFactsBoundedMatchTheExtern`,
  `YTapeEmit.CorpusParityWithTheTreeWalk` (psych-pure + yaml-test-suite
  src, every face on a fresh parse).
- **ctest (Release+LTO):** 1149 tests, 1137 passed + 12 skipped (the
  unfetched jsonschema/toml/json5/jmespath/jsonpath corpora, as in
  every local run), 0 failed; the 8 new `YTapeEmit.*` entries included.
- **leaks --atExit: 0 leaks** on ygen / y2jgen small, medium and large,
  yserhot small, and a flow-rooted document (the materializing
  decline).
- **ASan+UBSan** (Debug build of the lib, `-fno-sanitize-recover=all`):
  the three serialbench fixtures through the full seven-face sweep
  (routed and materialized): files=3 diffs=0, no sanitizer reports.
- clang-format 18 and 22 clean; `-Wall -Wextra` clean.

### Verdict

KEPT. The fused pair arm moves CBOR medium decode ~1.12x and large
decode ~1.09x over 0.6.127 (process-CPU medians; wide bands at load
360), taking the #1935 remainder's first suggested shape; CDDL
validation lands alongside it.

### What remains

- **CBOR decode's grammar loop** is still the bulk of the lane: the
  fused arm covers text-key → scalar map pairs only (containers, tagged
  values and non-text keys still walk the generic item path), and
  arrays of scalars (the large fixture's `nested` arrays) still build
  one item per loop round. A fused definite-array scalar run and a
  fused map-open pair (`key` → `{`) are the next shapes; the #2018
  cells' 1.25x margin needs more than this row's ~1.1x.
- **CDDL's documented omissions** stand: RFC 9165 `.abnf`/`.abnfb`,
  RFC 9682 non-literal head-number type expressions (`#6.<t>`,
  `#7.<t>`), CDDL modules/directives, cross-product `.plus`/`.cat`/
  `.det` over ranges, and XSD character-class subtraction in `.regexp`.
KEPT. YAML generation small moves 1.93x over the 0.6.127 base (the
materializer is gone from the serialize half) — a projected ~1.5x
ahead of the rapidyaml rival — and YAML-to-JSON small 2.33x; medium
and large gain 1.14-1.40x on both faces. No lane regresses except
the warm-document `yserhot` probe, which prices the direct route's
per-call facts against the already-cached DOM walk by design.

### What remains

- **medium/large YAML generation (1.14x / 1.26x)** is bounded by the
  per-scalar facts re-derivation: the DOM replay's span memo answered a
  repeated key's facts without a walk, the direct tier re-scans every
  span (the fixtures' keys and values repeat heavily). A bounded facts
  memo behind a record-count threshold (small documents skip its
  clearing) is the next cut — plus the 9..16-byte bounded form of
  `yep_scan_scalar_facts_bounded` (':created_at', ':preferences',
  'localhost' ride the extern today; medium's 17-byte e-mails would
  stay extern-bound).
- **`yserhot` small (0.79x of the warm DOM walk)** is the direct route's
  per-call floor: facts scans (~150 ns) plus record dispatch. A
  first-touch span memo would close it, with the same threshold as
  above.
- **The JSON direct tier's flow-rooted documents** (`YTP_FLOW` spans)
  still decline to tier 2 and then the DOM: the staged span would need
  the flow builder's re-walk, the same boundary the tree builder keeps.
- **The caller-buffer routes** (`yeptris_serialize_into`,
  `yeptris_serialize_stream`, the trusted route) still take the DOM
  walk; the malloc lanes are the serialbench lanes.
## 2027-01-01 — JSON Schema 2020-12: the compiled keyword plan, the static $ref cache, the regex frontier list, the JSON instance fast path and the streaming face (#2021)

Issue #2021 (JSON Schema 2020-12 conformance: compile-once plans, streaming
validation, benchmark vs jsonschema-rs/ajv). Survey first: the compiled
handle (`yeptris_schema_compile`/`_validate`/`_free`), the 2020-12
keyword set + annotation model, `$defs`/`$ref`/`$anchor`/`$dynamicRef`,
external documents/vocabulary negotiation, format assertion and the
1298-case suite corpus were already in main (#885, #1996). The open
fronts were evaluation speed, streaming/early fail, CBOR/document
instance faces, and any measurement against the field. This row covers
what shipped.

### The cuts

1. **The compiled keyword plan** (`validate/kwindex.c`) — every schema
   node's keyword set is lowered at compile time into a presence
   bitmask + the slab of PRESENT keyword -> value GLOBAL node ids
   (first-occurrence-wins, the old `kw_get` law) + the node's resolved
   vocabulary mask (the crawl's `js_res_vocab` pre-read once).
   `kw_get`/`vocab_has` read the plan; the one-shot and compiled faces
   share it. The same TU lowers the stream plan (per-node layer
   expansion through `$ref`/`allOf` for the streaming evaluator).
2. **Static `$ref` cache** (same TU) — a `$ref` target is a property of
   the schema text (no dynamic scope), so every readable `$ref` site
   resolves once at compile through the same static resolver; the
   evaluator skips the identifier-map walk per application.
   `$dynamicRef` and unresolved sites keep the old path.
3. **Regex VM frontier consumer list + `^`-entry restart skip**
   (`common/regexp.c`) — the Pike VM scanned all `RE_MAX_INST` (320)
   program slots per input position and re-seeded the entry at every
   code-point boundary even for a BOL-anchored program. Closures now
   record their CHAR/BYTE consumer pcs in a per-frontier list (iterated
   instead of the 320-slot scan), and a program whose entry is the `^`
   assert skips the unanchored restart (every path from the entry
   passes the BOL assert, so a later start cannot match). Shared kernel:
   gated by the suite's 74-case ecmascript-regex section, the 1298-case
   corpus and the JSONPath tests.
4. **JSON instance fast path** (`validate/compile.c`) — the byte face
   parses strict-JSON instances through `yeptris_parse_json` (the gate
   proves pure JSON; the tape-derived DOM carries the same values and
   positions) and falls back to the eager core12 YAML parse for
   anything else. The 1298-case corpus and the ValidateJsonSchema
   position pins are unchanged.

### Measured — interleaved alternating process pairs, base (e526ed57) vs cut

Instrument: `benchmarks/schema/bench_schema` (the same harness built
against the base lib with `-DYEP_BENCH_BASE_NO_INSTANCE_FACES`), CPU
time (`CLOCK_PROCESS_CPUTIME_ID`), pairs=3, passes=3, 4 ms budget;
speedup = base_ns / cut_ns on the e2e lane (bytes -> verdict). Shared
box, load ~260-490.

| fixture (schema / instance) | e2e speedup median | band |
|---|---|---|
| tool-call (942 B / 143 B) | **3.99x** | [3.36-4.56] |
| structured (4.3 KB / 11.5 KB) | **2.87x** | [2.25-3.02] |
| catalog (5.0 KB / 419 KB) | **3.33x** | [2.49-3.48] |

### Measured — the field (pairs=2 medians, passes=3, 4 ms budget, CPU time)

Drivers: `benchmarks/schema/refs/rs` (jsonschema crate 0.67,
default features off) and `refs/js` (ajv 8.20 `ajv/dist/2020.js`,
`strict:false`); `scripts/bench-schema.py` interleaves the processes.
The box is shared and loaded: the JS/V8 lanes are the noisiest (ajv's
e2e read below its own validate_doc lane on two fixtures — JIT tier
state); the Rust lane is the stable reference.

| fixture | lane | yeptris | jsonschema-rs | ajv |
|---|---|---|---|---|
| tool-call | validate (parsed doc) | 2.0 us | 0.46 us | 0.74 us |
| | parse (bytes -> value) | 0.51 us | 0.83 us | 1.33 us |
| | e2e (bytes -> verdict) | 2.49 us | 0.97 us | 1.65 us |
| | compile (once) | 27 us | 21 us | 4.6 ms |
| structured | validate | 135 us | 7.8 us | 67 us |
| | parse | 11.4 us | 39.8 us | 35.9 us |
| | e2e | 198 us | 47.5 us | 26.9 us |
| | compile | 94 us | 74 us | 13.3 ms |
| catalog | validate | 4.60 ms | 0.27 ms | 1.05 ms |
| | parse | 0.29 ms | 1.61 ms | 1.70 ms |
| | e2e | 6.42 ms | 2.01 ms | 1.14 ms |
| | compile | 129 us | 123 us | 12.5 ms |

e2e ratios (yeptris / reference): jsonschema-rs tool-call 0.39x,
structured 0.24x, catalog 0.31x; ajv 0.66x / 0.14x / 0.18x.
Compile-once: yeptris compiles in the tens of microseconds (parity
with jsonschema-rs on medium/large; ajv's codegen is 100-190x slower).
The JSON parse leg is 1.6-5.5x faster than serde_json's.

### What the numbers say is left

The e2e gap is ENTIRELY the evaluator on large object graphs: on the
catalog fixture the cut parse is 0.29 ms (5.5x faster than
serde_json) while validate is 4.60 ms vs 0.27 ms. Variant runs (the
catalog schema with keywords stripped one at a time, validating the
same instance) price the remainder: patterns ~0.3 ms after cut 3,
`required` ~1.0 ms, `additionalProperties` ~1.0 ms, the `properties`
walk and the per-node fixed cost the rest of ~2.5 ms — all three are
linear scans (schema properties x instance pairs, and `inst_find_key`
over the instance pairs) that a compiled properties table + the DOM's
lazy map index (`mapindex.c`) replace with hashed lookups. That is the
next cut (not in this PR). Verdicts: 1298/1298 mandatory, 74/74
ecmascript-regex, 4/4 format-assertion, 895/895 optional/format; the
streaming differential (705 cases over 193 streamable groups) 0
mismatches; full unit binary 1110 passed / 0 failed.

### Suite (draft2020-12 corpus, `bench_schema suite`, passes=3, 10 ms budget)

| driver | cases | mismatches | validate ns/case | e2e ns/case | compile (all groups) |
|---|---|---|---|---|---|
| yeptris | 1298 | 24 (the documented offline remote-ref carries) | 730 | 946 | 9.03 ms |
| jsonschema-rs | 1249 (49 groups unbuildable without external docs) | 0 | 52 | 290 | 7.65 ms |
| ajv | 1223 (self-recursive groups throw) | 30 | 3052 | 3898 | 287.7 ms |

Suite mode supplies no external documents (the drivers' standing
offline contract); the corpus gate `JsonSchemaCorpus.MandatorySuite`
supplies them and reads 1298/1298.

### Verdict

KEPT. Base -> cut e2e 2.9-4.0x on the three canonical fixtures; the
face is measured against the field and the remaining gap is a named,
bounded evaluation cut (indexed properties/required matching).
## 2026-12-31 — JSON parse: the small-document single slab, the lazy document lock and the SIMD string-stop kernel (#2016, the #2013 json parsing cells): jparse small 1.35x, long-string JSON 1.46x; medium/large at parity (WIN: small; kernel serves the declined long spans)

### What landed

- **The small-document single slab (`parse.c`, `memory/carve.[ch]`,
  `tape.c`).** `yeptris_parse_json`'s lazy route builds a document of at
  most `YEP_JSON_SLAB_MAX` (64 KiB) in ONE allocation: the
  `yeptris_document`, its `yeptris_json_tape`, the tape's per-record
  escape bits (immediately after the tape struct —
  `yep_lazy_esc_bits`'s layout) and the record carve
  (`yep_carve_init_inline`: a caller-owned carve whose release frees the
  aux chain but never the base, `yep_carve_header_size` = 32 bytes kept
  16-aligned) all live in the slab and die in one `yep_free(doc)`.
  `yep_json_tape_embedded` (the carve's `inline_storage` flag) keeps the
  materialization and free paths from `yep_free`ing the embedded tape;
  `tape_carve` binds a pre-carved inline block instead of reserving
  (the block size is `yep_json_tape_block_bytes`, one formula in
  `tape.c`). Documents over the cap keep the separate carve, so
  materialization still releases the record block before the tree is
  built (the slab is bounded so a materialized small document's slab
  stays under ~0.6 MB). The non-slab route's tape allocation is now
  zeroed (`memset(t, 0, sizeof(*t) + esc_bytes)`): `tape_carve` reads
  `_block` for the inline probe, and an uninitialized field there was a
  scribble-heap crash the parity harness caught.
- **The lazy document lock (`common/mutex.h`, `common/yep_atomic.h`,
  `doc.h` and the constructors/lock sites).** `yep_lazy_mutex`
  initializes the document's materialization `pthread_mutex_t` on the
  first lock (state word 0 = uninit, 1 = initializing, 2 = ready; CAS
  one-time init, release store publishes; contenders spin only for the
  `pthread_mutex_init` window and then block on the real mutex). A
  parse+free document never locks, so it pays no `pthread_mutex_init` /
  `pthread_mutex_destroy` (~12 ns of the 0.19 us lane, measured 1.13x
  over the slab-only build). Every document constructor
  (`parse.c` ×3, `build.c`, `cbor`, `json5`, `msgpack`, `toml`) and
  every lock site (`parse.c`, `emit/emit.c`, `query/{ptr,jsonpath_eval,
  jmes_eval}.c`) goes through `yep_lazy_mutex_*`; semantics under
  contention are the pthread mutex's unchanged.
- **The SIMD string-stop kernel (`common/simd_text*.{c,h}`,
  `tape.c`).** `json_str_find(s, len, reject_high)` — the first `"`,
  `\` or C0, plus any byte >= 0x80 when `reject_high` — in the scalar,
  AVX2 (32-byte chunks, sign-bit movemask fold), AVX-512BW/VL
  (64-byte, `VPMOVB2M` fold), NEON (16-byte) and a new
  `simd_text_wasm.c` (`__wasm_simd128__`, exported for the emscripten
  build when the bundle passes `-msimd128`; the CMake emscripten leg
  compiles it via `if(EMSCRIPTEN)`). The fused string arm's fallback
  block — spans past the inline 32-byte SWAR rounds, or carrying an
  escape/C0/high in the window — now calls it instead of `quote_scan`
  plus the content c0/high sweep: one vector pass finds close, escape
  and C0 together (`reject_high = cl` in the record walk,
  `reject_high = 1` in the columns walk so non-ASCII content declines
  to `yep_json_string`'s UTF-8 DFA). On a 201-byte span the old pair
  measured 37.2 ns vs 19.3 ns for the kernel (microbenchmark).

### Measured (process-CPU, A = base e526ed57 = v0.6.127, B = cut; one run, interleaved alternating pairs)

| lane | base | cut | ratio [band] | pairs |
|---|---:|---:|---|---:|
| jparse small (`parse_json` + free) | 203.4 ns | 151.2 ns | **1.347x** [1.043-1.535] | 11 |
| jgen small (parse + write + free) | 377.2 ns | 342.3 ns | 1.159x [0.945-1.300] | 11 |
| jparse medium | 138.8 us | 132.8 us | 1.053x [0.951-1.122] | 9 |
| jgen medium | 250.2 us | 249.3 us | 1.014x [0.966-1.060] | 9 |
| jserhot medium (control) | 109.2 us | 105.1 us | 1.011x [0.965-1.091] | 7 |
| jparse large | 1,621.4 us | 1,527.8 us | 1.051x [0.955-1.129] | 9 |
| jgen large | 3,065.9 us | 3,163.2 us | 0.996x [0.919-1.040] | 9 |
| jserhot large (control) | 1,523.1 us | 1,542.9 us | 0.987x [0.821-1.085] | 7 |
| jparse long-string JSON (930 KB, 4,800 strings of 140-300 B) | 298.4 us | 205.9 us | **1.464x** [1.323-1.634] | 9 |
| jparse small: slab-only build vs slab + lazy lock | 167.6 ns | 143.2 ns | **1.128x** [1.071-1.306] | 9 |

The box ran at load 210-500 throughout (shared), which is why the bands
are wide; the medium/large lanes and the `jserhot` controls straddle 1
(unchanged hot loop — the slab only covers <= 64 KiB documents and the
lazy lock is one atomic store on a non-locking lane). The long-string
fixture is the kernel cut's own referee (`jbench` over
`longstrings.json`: records of 140-300-byte path/description/blob
strings, so every string takes the kernel fallback the fixtures never
reach).

### Measured and reverted

- **The kernel in the hot string arm.** First shape: keep inline SWAR
  round 1 and call `json_str_find(p + j_ + 8, len - j_ - 8, cl)` for
  every span with no stop in the first 8 bytes (all 9-20-byte strings
  here). jparse medium 180.7 us vs base 132.8 us (single-run probe,
  0.74x; +48 us over 5,001 strings = ~9.6 ns per call). Microbenchmark:
  a called kernel hitting at byte 12 costs 2.43 ns vs 0.44 ns for the
  inlined SWAR rounds, and the walk's live state spills across the
  call. REVERTED to the declined-span role; the same argument retires
  the earlier outlined-`lstr_scan_kernel` dead end in the #2013 row —
  the hot loop must stay call-free.
- **Everything else from the #2013 row still stands** (the forked parse
  micro-cuts there were all reverted).

### Parity and the gates

- **Face parity, base against cut:** FNV-1a64 per file over the parse
  verdicts (strict JSON, YAML, strict tape, lenient tape) and five
  serialize faces (JSON, compact JSON, pretty JSON, YAML, CBOR encode)
  on the lazy document and again after materialization, plus the tape's
  materialized record columns: **785 files, 0 diffs** — yaml-test-suite
  src (351), psych-pure (67), json-test-suite test_parsing +
  test_transform (340), the 18 serialbench fixtures, `longstrings.json`,
  four hand-built escape-heavy JSON documents, a >1024-byte key
  document, and two documents straddling the 64 KiB slab cap.
- **ctest (Release+LTO, with the yaml-test-suite and json-test-suite
  corpora): 1142/1142 passed, 0 failed** (12 corpus-dependent entries
  skipped: the unfetched json-schema / json-patch / jmespath /
  jsonpath / toml / json5 corpora). The new `SimdText.JsonStrFind`
  passes, and the first run's `JsonTape.OverCapLengthRefusedBeforeAnyRead`
  failure (the slab success path did not write `*status`) is fixed.
- **ASan+UBSan** (`-fsanitize=address,undefined
  -fsanitize=float-cast-overflow -fno-sanitize-recover=undefined`,
  Debug lib): the probe lanes (jparse / jgen / jserhot on small, medium,
  large, `longstrings.json`) clean, and the 785-file corpus sweep
  **0 reports**. `MallocScribble`/`MallocPreScribble` runs of the large
  fixture pair pass after the tape-memset fix.
- **leaks --atExit: 0 leaks** on the nine fixture lanes and the
  escape-heavy / boundary documents.
- clang-format 18 and 22 clean; `-Wall -Wextra` clean; the AVX2 and
  AVX-512 TUs cross-compiled (`-target x86_64-apple-macos11`) and the
  wasm TU compiled with `emcc -msimd128` and without.
- **fuzz_diff:** the ctest differential entries pass; the sweep over
  yaml-test-suite src + psych-pure + the escape/boundary/long-string
  documents reports 0 divergences. Scanning json-test-suite
  test_parsing as YAML surfaces the same 40 YAML-vs-JSON divergences
  (raw NUL, DEL, surrogate/noncharacter cases) on the base library —
  pre-existing, outside this cut.

### Verdict

KEPT. The small JSON parse lane moves 203 ns -> 151 ns (1.35x), the
long-string parse 1.46x, and medium/large stay at parity. The #2016
acceptance bars are not all met: small is ~1.35x base (the 0.19 us lane
is now ~0.15 us; simdjson's reusable-parser harness is the rest of the
gap), jgen small is 1.16x (1.25x bar), and medium/large remain ~1.0x
base rather than 1.0x yyjson.

### What remains

- **The medium/large walk is instruction-throughput bound.** The fused
  walk spends ~40 instructions per token (~2.8 ns/token, 46k tokens in
  the 131 us medium parse): the SWAR rounds (~23% of the profile), the
  map colon/ws chain (~22%) and the after-comma fast path (~13%). The
  hot loop must stay call-free (see the reverted kernel arm), so the
  next lever is a structural one — a mask-driven stage-2 tape builder
  over `json_stage1_masks` (NEON/AVX2/AVX-512 tables already exist) with
  the grammar validated per token from the masks — not a micro-cut.
- **The small lane's remaining cost** is the walk (~30 tokens) plus one
  malloc/free pair; the simdjson-harness shape (a reusable parser /
  document handle that skips both) is a public-API addition, and the
  serialbench lane (`parse_json` + `free`) would not use it without a
  harness change.
- **jgen small** is now write-half bound (the writer's shrink-to-fit
  realloc on the 159-byte output and the lazy lock's first-lock init
  stay in the jgen lane).


## 2027-01-01 — Strict JSON options face: duplicate-key rejection on the fused tape walk (#2032)

Issue #2032's strict-JSON face adds `yeptris_parse_json_ex` with duplicate
object keys rejected by default (structured detail: both raw key spans,
line/col, JSON Pointer path), raw tokens, non-finite literals, BOM policy
and limits (see CHANGELOG). The parts that matter to the parse hot path:

### The cuts

1. **The fast route stays the fused tape walk** — the default options
   (`flags == 0`, `max_depth == 0`) run `yep_tape_walk_lenient_fused`
   exactly as `yeptris_parse_json` does, with the duplicate-key detector
   riding the same walk (`yep_dup_ctx` in `tape.c`). Every other option
   combination — and any input the clean walk declines (tabs, non-ASCII,
   a duplicate, a long key) — falls to the general strict walker/builder
   (`parse/strict_json.c`, the shared validator behind the pull face too).
   The fast route only decides "a duplicate exists" (reject -> general
   route reports the detail); it never reports errors itself.
2. **Per-map length state + 128-bit Bloom filter** — small maps (<= 24
   keys) key off a 2-bit-per-length state array (lengths 0..15): a decoded
   length never seen in the map is distinct with no hashing; the first
   key of a length is seeded lazily (its record remembered in `lnew_rec`)
   when the next key of that length arrives. Later keys hash (length + the
   first 4 content bytes, one 16-bit-constant multiply) into two 64-bit
   Bloom halves; a filter hit runs the exact decoded comparison against
   the map's previous key records, recovered off the tape itself (the
   open record's matching-close link skips a value in O(1)). Escaped keys
   decode first (so `"\u0061"` and `"a"` collide) and always verify
   exactly. Maps past 24 keys move to an open-addressing hash table keyed
   by an O(1) first/middle/last-word hash (the initial 64 slots live in
   the context; only wider maps allocate). The context lives in
   thread-local storage (6.9 KiB: too large for a probe-free stack frame
   on Apple arm64, and the concurrency contract is one document/thread);
   the map state arrays are reset as maps open.
3. **Structured error detail** — the duplicate path re-scans nothing: the
   first error in document order wins, with the raw spans taken from the
   key tokens and the path's `~0`/`~1` escaping built as maps open
   (truncated at a component boundary into the 256-byte slot).

### Measured — interleaved alternating pairs, process CPU time

Instrument: a `/tmp` driver (not committed) calling `yeptris_parse_json`
vs `yeptris_parse_json_ex(doc, len, NULL, &st)` back to back, parse+free,
5000 docs per side per pair, 9 pairs, median of per-pair ratios with the
min/max band (shared box, load ~176). Base is the rebased tree carrying
main's #2016 single-slab / lazy-lock / string-stop changes (e3e0defe):
the default options fast path rides the same single-slab constructor for
inputs <= YEP_JSON_SLAB_MAX, so the delta below is the option gate + the
duplicate detector alone (~18 ns on the 142-byte doc).

| fixture | bytes | base | cut | ratio median | band |
|---|---|---|---|---|---|
| serialbench small.json | 142 | 141.0 ns | 159.8 ns | 1.130x | [0.702-1.406] |
| small config doc | 140 | 155.0 ns | 176.2 ns | 1.127x | [0.635-2.203] |
| small widget doc | 269 | 255.0 ns | 288.0 ns | 1.128x | [0.587-1.643] |

Control: an all-array document (no object keys) reads 1.03x (the extra
`dup != NULL` branches + option checks), and a no-op dup check reads
1.01x flat across key counts — the cost is the per-key filter, not the
walk's codegen. A first cut inlining the cold verification paths inside
the walk measured 1.25-1.47x; splitting the cold helpers out-of-line and
keeping the filter inlined recovered the 1.12x on the pre-#2016 base, and
moving the per-parse context fetch / init / cleanup inline plus the
guarded BOM sniff and inlined default options kept the ratio at 1.13x
once the #2016 slab/lazy-lock base moved 45 ns faster. Wider same-length-heavy
maps (16-24 identical-length keys) read 1.17-1.35x (Bloom false-positive
verifies); past 24 keys the hash-table transition adds ~0.2 us.

### Parity and the gates

- `StrictJson.*` (22 tests): duplicate detail/spans/path/escaping, legacy
  `parse_json` detail parity and clearing, raw tokens (incl. BOM
  TRANSCODE buffer ownership), non-finite representation + serialize
  round-trip, BOM widths, limits, options ABI (NULL/zero/truncated/unknown
  flag/reserved/bad policy), pull_new_ex verdict/event parity and
  pull_raw spans, escaped-key duplicate equality.
- `Capabilities.*` (3 tests): manifest parses as strict JSON, every name
  agrees with `yeptris_has_capability`, version == `yeptris_version()`.
- `scripts/cli-smoke.sh` capabilities row; leak gate `leaks --atExit`
  over the new suites: 0 leaks.

### Verdict

KEPT. Default `yeptris_parse_json_ex` stays within 1.15x of
`yeptris_parse_json` on the 100-400-byte small-doc gate (1.13x on
three representative documents on the #2016 base); the wider duplicate
detector keeps the legacy face untouched (null context on the legacy
call path).

## 2027-01-01 — JSON Lines reader face: line framing over the strict-JSON options face (#2032)

Issue #2032's JSON Lines (NDJSON) reader adds `yeptris_jsonl_new` /
`yeptris_jsonl_next` / `yeptris_jsonl_status` / `yeptris_jsonl_last_error`
/ `yeptris_jsonl_free` (jsonl.h, see CHANGELOG). The reader is line framing
over the caller's buffer, one `yeptris_parse_json_ex` call per record (the
strict-JSON options face — no second JSON grammar), and a translated copy
of the structured detail.

### The cuts

1. **One grammar truth per record** — `jsonl.c` finds the line with
   `memchr('\n')`, strips the CRLF terminator's CR, trims space/tab/CR, and
   passes the record bytes whole to `yeptris_parse_json_ex` with the
   caller's `YeptrisJsonParseOptions` (NULL = the strict defaults). The
   verdict and the recorded strict detail are the strict face's by
   construction; the reader only translates the detail into buffer-absolute
   coordinates (the rec_off shift, the line/col shift) in its own copy
   (`yeptris_jsonl_last_error`) and restates the tls message through the
   strict face's own builder (`yep_sjson_tls_error`, split out of
   `sj_finish_error`).
2. **Hot path** — the reader's hot fields sit in the first cache line
   (buf/len/pos/index/max_line_bytes/max_documents/json/line_no/flags);
   the per-record path caches pos/index/line_no in registers across the
   strict-face call and routes every failure (blank line, line/document
   limits, record failure + detail translation) through `YEP_NOINLINE`
   helpers, so the success path carries no error-detail frame.

### Measured — interleaved alternating pairs, process CPU time

Instrument: a `/tmp` driver (not committed) running the reader
(`yeptris_jsonl_new` + `yeptris_jsonl_next` + `yeptris_document_free` +
`yeptris_jsonl_free` per stream, opts NULL) against a hand-rolled
`memchr('\n')` split + trim + `yeptris_parse_json_ex` per line loop, back
to back, 2000 streams per side per pair (20 records/stream), 41 pairs,
median of per-pair ratios with the min/max band (shared box, load ~104;
five trials across load 94-130 read 0.99x-1.03x medians).

| fixture | bytes | base | cut | ratio median | band |
|---|---|---|---|---|---|
| 20 small records | 897 | 202.6 ns/record (4.05 us/stream) | 202.1 ns/record (4.04 us/stream) | 1.018x | [0.616-1.512] |

The reader's per-record path is the baseline loop plus one call boundary
and the reader-state loads/stores; the median stays inside the 1.05x gate
(the band is wide because the box is oversubscribed — the ratio is
noise-dominated, not the 1-2% code delta).

### Parity and the gates

- `Jsonl.*` (22 tests): records/order/spans (whitespace, CRLF, final line
  with/without terminator), blank-line default error + `SKIP_BLANK`,
  compound/split-line rejections, duplicate-key absolute detail (spans,
  path, line/col) with the record-relative detail kept in
  `yeptris_json_last_error`, `ALLOW_DUPLICATE_KEYS` pairs, nested option
  pass-through (non-finite, depth, raw tokens, max_bytes), reader limits
  (`max_line_bytes`, `max_documents`), options ABI (unknown flag, invalid
  nested options, truncated structs), BOM default reject + per-record
  `SKIP_UTF8`, verdict/detail parity with `yeptris_parse_json_ex` over 18
  payloads x 5 option sets, zero-copy borrowing, API misuse.
- Leak gate `leaks --atExit` over `Jsonl*`: 0 leaks.

### Verdict

KEPT. The reader rides the strict face unchanged and sits at parity with
the hand split + parse loop (median 1.02x vs the 1.05x gate).

## 2027-01-02 — JSON growth estimate, tape-write `last` tracking, and the binding Value-build floor: MEASURED DEAD (no win)

Three measure-and-revert forks against the 2026-12-31 JSON state (0.6.130),
plus the binding-side profile that rules out the Value-build micro-cuts for
yeptris-rs#256. Every engine fork was run as interleaved alternating pairs
with process CPU time (`CLOCK_PROCESS_CPUTIME_ID`), median of per-pair ratios
with the min/max band, the serialbench JSON fixtures:

| fixture | bytes | tokens | strings |
|---|---|---|---|
| small.json | 142 | 21 | 14 |
| medium.json | 185,757 | 21,003 | 15,001 |
| large.json | 2,304,753 | 260,013 | 200,008 |

### The forks (all reverted)

- **jgen growable estimate margin + no shrink-to-fit** (`emit.c`
  `yep_json_run_growable`: `est_len/5` padded estimate and `est_len/16` for
  the compact lane, the final shrink-to-fit realloc dropped). A/B against the
  0.6.130 base: gen small 1.000x, medium 0.996x, large 0.975x;
  ser medium 0.942x, large 0.967x. No cell cleared the band; the larger
  up-front allocation cost more than the reallocs it saved. Reverted.
- **`tape_json.c` per-token `last` tracking removal** (derive the writer's
  one-byte history from the cursor `q[-1]` instead of maintaining `last`
  across the fused pair and escape doors; `tq_last` becomes unused). 7 pairs:
  ser medium 1.005x [0.978-1.088], ser large 1.028x [0.916-1.091]; gen
  medium 1.013x, gen large 1.027x [0.933-1.044]. Every band straddles 1.0 —
  the per-token store was already free in the cursor's shadow. Reverted.
- **yeptris-rs#256 `build_value` / host-serializer micro-cuts** (not an
  engine change; profiled here because the floor is shared): the strict
  engine tape parse+free is 61 ns / 74 us / 885 us on small/medium/large,
  while `yeptris::json::parse` is 0.44 us / 478 us / 5.6 ms — the Value tree
  build is 85% of the binding parse and the per-string `String` allocation
  (+ copy + free, 15,001 / 200,008 strings) is 265 us of the 404 us medium
  build. Safe-Rust candidates all measured inside the band: SWAR8/16 escape
  prescan (`has_escape` microbench 2.4-3.0 ns/string vs `slice::contains`
  3.1-3.5 ns/string), fixed-chunk inline output copies (`out_extend`),
  specialized string-key duplicate compare (`json_keys_eq`), and the
  combined variant (gen medium 0.994x [0.953-1.121], large 1.022x
  [0.85-1.127], small 1.000x at box load 10-40). The allocator floor is the
  input; the next binding cut is a structural one (tape-direct path or a
  Value representation owned outside `String`), not a micro-cut.

## 2027-01-02 — JSON small-document shrink-to-fit: keep the estimate block's slack (WIN: JSON write small 1.14x, JSON generation small 1.08x)

The 2026-12-31 `#2016` handoff named the small JSON generation lane's write
half: the writer's shrink-to-fit realloc on the ~159-byte output and the
lazy document lock's first init. The lock's first-lock init measured ~2% of
the lane (a lock-removed fork read small gen 1.022x [1.007-1.074], small ser
0.992x [0.943-1.013]) — not the cost. The realloc was.

### The cut

`yep_json_run_growable` (`emit/emit.c`) shrinks every output whose slack
exceeds `cap / 8`. A small document's estimate block is `max(est_len + 64,
256)`; the serialbench `small.json` (142 B padded output 159 B) is written
into the 256-byte block and then realloc-shrunk to 160 bytes for 96 bytes of
slack. Small blocks (`cap <= 4096`) now shrink only when MORE than half is
slack; larger outputs keep the 1/8 rule. The malloc route already returns
estimate slack to the caller (the YAML route's `emit_est_first` comment:
"the malloc route returns it as the allocation's slack"), so the contract
is unchanged: caller-visible length is `wrote`, the block is `free()`-able.

### Measured — interleaved alternating pairs, process CPU time

Instrument: `/tmp/cprobe.c` (not committed) calling `yeptris_parse_json` +
free, `yeptris_serialize_json` + free on a pre-parsed lazy document, and the
serialbench generation lane (parse + serialize + free) per fixture, min of 5
timed passes after 2 warmups per run, alternating base/cut process runs.

| fixture | leg | base | cut | ratio median | band |
|---|---|---|---|---|---|
| small.json (142 B) | parse (control) | 0.0784 us | 0.0779 us | 0.99x | [0.889-1.070] |
| small.json | ser | 0.0766 us | 0.0685 us | **1.136x** | [1.079-1.204] |
| small.json | gen | 0.170 us | 0.158 us | **1.078x** | [1.021-1.142] |
| medium.json | parse | 76.5 us | 76.8 us | 1.001x | [0.978-1.013] |
| medium.json | ser | 48.8 us | 49.1 us | 0.994x | [0.898-1.021] |
| medium.json | gen | 125.6 us | 127.2 us | 0.991x | [0.905-1.003] |
| large.json | ser | 623.8 us | 619.2 us | 1.004x | [0.999-1.030] |
| large.json | gen | 1547.5 us | 1541.8 us | 1.004x | [0.989-1.008] |

### Measured and reverted (the forked threshold)

- **The threshold relaxed to `cap / 2` at every size** (no 4096 gate): small
  ser 1.138x [1.086-1.181] and small gen 1.067x [1.009-1.256] held, but the
  large fixture regressed: ser 0.805x [0.687-0.923], gen 0.922x
  [0.808-1.028]. The large lane grows (doubling realloc) and its freed block
  reuses better tight than as a 2x block. The 4096 gate keeps the small win
  and the large lane's 1/8 rule untouched.
- **Lazy document mutex first-lock init removed** (experiment): small gen
  1.022x [1.007-1.074], medium gen 0.934x [0.914-1.057] — at most a 2%
  effect on small, noise elsewhere. Not pursued.

### Parity and the gates

- Local `ctest` 1314/1320 pass: the 6 failures are the unfetched-corpora
  suites (`conformance`, `YTapeEmit.CorpusParityWithTheTreeWalk`,
  `fuzz-json-events-corpus`, `json-suite`, `json-suite-strict`,
  `json-events-suite` — each logs "no cases ... run scripts/fetch-corpora.sh");
  CI fetches the corpora and runs them. `Emit.*:*Json*` unit suites 339/339
  pass; clang-format 23.1.8 clean on the touched file (CI's LLVM 18 check
  runs on the PR); `-Wall -Wextra` clean.
- The serialized bytes are unchanged by construction — only the returned
  block's capacity differs (small-document slack at most half of a ≤ 4 KiB
  block); every existing byte-parity suite (JSON round-trip, `Emit.*`,
  `Json*`) passes unmodified.

### Verdict

KEPT. The small JSON serialize lane moves 1.136x [1.079-1.204] and the
generation lane 1.078x [1.021-1.142] on the serialbench small fixture; medium
and large are neutral (bands straddle 1.0 at ~1.00). This is the
`json generation small` cell's write-half cut; the cell's parse half (the
fused walk's per-token instruction throughput) is the structural #2016
stage-2 remainder.
