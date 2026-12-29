# Grammar-derived differential generation (issue #1980)

The conformance corpora are collected (yaml-test-suite, the fuzz corpus,
the consensus-matrix inputs) plus byte-mutated. This harness makes
coverage *systematic*: it derives inputs from the YAML 1.2.2 grammar
productions across a production x context matrix and feeds each input
through the `fuzz_diff` DIFFER invariant (yeptris vs libyaml agree or
both reject), recording a per-cell verdict ledger.

Grammar citations come from `docs/spec/yaml-1.2.2.md` (see
`docs/spec/yaml-grammar-citations.md` for the decision-citation style).

## Files

| path | role |
|---|---|
| `scripts/gen-grammar-corpus.py` | deterministic, seedable generator (`--seed`, `--count`, `--out`, `--selftest`, `--list-cells`) |
| `scripts/run-grammar-diff.py` | bounded harness: runs `fuzz_diff` + `yepdiff` over the corpus, writes the report |
| `scripts/grammar-libyaml-deviations.json` | the known libyaml 1.1 deviation ledger for generated inputs |
| `scripts/run-grammar-nightly.sh` | the workflow's logic: pinned libyaml build, targets, selftest, harness |
| `.github/workflows/grammar-diff.yml` | nightly + `workflow_dispatch`; publishes the `grammar-coverage` artifact |
| `test/CMakeLists.txt` | ctest entries `grammar-gen-selftest` and (with `YEPTRIS_LIBYAML_ROOT`) `grammar-diff` |

## The matrix

A **cell** is one `(production, context)` pair. The generator emits one
input per cell per round (278 cells = 23 productions x their applicable
contexts); `--count N` beyond the cell count starts further rounds with a
fresh per-round seed suffix.

### Productions

| production | rule | citation | kind | cells |
|---|---|---|---|---|
| `plain-single` | `ns-plain-one-line` | [133] ([126] ns-plain-first, [130] ns-plain-char) | node | 14 |
| `plain-multi` | `ns-plain-multi-line` | [135] ([134] s-ns-plain-next-line) | node | 14 |
| `single-quoted` | `c-single-quoted` | [120] ([125] nb-single-multi-line, [117] c-quoted-quote) | node | 14 |
| `double-quoted` | `c-double-quoted` | [109] ([62] c-ns-esc-char, [112] s-double-escaped) | node | 14 |
| `literal-block` | `c-l+literal` | [170] ([162] c-b-block-header, [163] c-indentation-indicator) | node | 12 |
| `folded-block` | `c-l+folded` | [174] ([162] c-b-block-header, [164] c-chomping-indicator) | node | 12 |
| `flow-seq` | `c-flow-sequence` | [137] ([138] ns-s-flow-seq-entries, [139] ns-flow-seq-entry) | node | 14 |
| `flow-map` | `c-flow-mapping` | [140] ([141] ns-s-flow-map-entries) | node | 14 |
| `flow-explicit-key` | `ns-flow-map-explicit-entry` | [143] ([150] ns-flow-pair) | node | 14 |
| `flow-empty-value` | `c-ns-flow-map-separate-value` | [147] (e-node value; [143] explicit empty pair) [145] | node | 14 |
| `flow-empty-key` | `c-ns-flow-map-empty-key-entry` | [146] ([147] separate value; [150] ns-flow-pair; Example 7.17) | node | 14 |
| `block-seq` | `c-l-block-seq-entry` | [184] ([183] l+block-sequence, [186] ns-l-compact-sequence) | node | 12 |
| `block-map` | `ns-l-block-map-implicit-entry` | [192] ([194] c-l-block-map-implicit-value) | node | 12 |
| `block-explicit-key` | `c-l-block-map-explicit-entry` | [189] ([190] explicit key, [191] explicit value) | node | 12 |
| `compact-nested` | `ns-l-compact-mapping` | [195] ([186] ns-l-compact-sequence, [185] s-l+block-indented) | node | 12 |
| `anchor-alias` | `c-ns-anchor-property` | [101]+[104] c-ns-alias-node ([102] ns-anchor-char [103]) | node | 14 |
| `tag-property` | `c-ns-tag-property` | [97] ([98] verbatim, [99] shorthand, [100] non-specific) | node | 13 |
| `empty-node` | `e-scalar` | [105]+[106] e-node | node | 13 |
| `directive-yaml` | `ns-yaml-directive` | [86] ([87] ns-yaml-version, [82] l-directive) | document | 8 |
| `directive-tag` | `ns-tag-directive` | [88] ([89] c-tag-handle, [93] ns-tag-prefix) | document | 8 |
| `doc-explicit` | `l-explicit-document` | [208] ([203] c-directives-end) | document | 8 |
| `doc-end` | `l-document-suffix` | [205] ([204] c-document-end) | document | 8 |
| `comment-prefix` | `l-document-prefix` | [202] ([77] s-b-comment, [78] l-comment) | document | 8 |

### Contexts

**Placement contexts** (node productions — where the node under test sits):

| context | placement |
|---|---|
| `root` | bare-document root [207] |
| `block-map` | value of a block mapping implicit entry [192] |
| `block-seq` | entry of a block sequence [184] |
| `nested` | value at block nesting depth 2 (`outer:` / `inner:`) |
| `deep` | value at block nesting depth 4 (`a` / `b` / `c` / `d`) |
| `flow-seq` | entry of a flow sequence [138] |
| `flow-map` | value of a flow mapping [141] |
| `explicit-key` | explicit block mapping key [190] |
| `anchored` | anchored node referenced by an alias [101]+[104] |
| `tagged` | node carrying a tag property [97] |
| `explicit-doc` | explicit document after `---` [203]/[208] |
| `multi-doc` | second document after `...` then `---` [204]+[203] |
| `directive-led` | document after `%YAML 1.2` [86] |
| `comment-led` | document after a comment prefix [202] |

**Document-shape contexts** (document-level productions — what the
document/stream around the production looks like): `root`, `block-map`,
`block-seq`, `flow-map`, `explicit-doc`, `multi-doc`, `tagged`,
`comment-led`.

Applicability follows the grammar: the block-only productions
(`literal-block`, `folded-block`, `block-seq`, `block-map`,
`block-explicit-key`, `compact-nested`) exclude the flow contexts (a
flow collection entry must be a flow node, [139]); `tag-property`
excludes `tagged` (two tags are not `c-ns-properties`, [96]);
`empty-node` excludes `flow-seq` (a flow sequence entry is a node,
[138]).

## Determinism

Each input's RNG is `random.Random("<seed>|<production>|<context>|<round>")`
(Python's stable string seeding). Cells are emitted in a fixed order, one
per cell per round. The same seed produces byte-identical inputs and
manifest; a different seed changes every seed-varying cell (only the
empty-node documents with no lexical choice are seed-invariant).

`python3 scripts/gen-grammar-corpus.py --selftest` proves, in a temporary
directory: identical output for an identical seed (bytes + manifest),
seed sensitivity (a different seed moves the corpus), full coverage (one
default run covers every cell exactly once), and round naming/uniqueness
(`--count 2x cells`). `--list-cells` prints the matrix; `--out DIR`
writes `<NNNN>-<production>@<context>.in` files plus `manifest.json`
(matrix, per-input cell, bytes, sha256).

## The harness

`scripts/run-grammar-diff.py` (or `scripts/run-grammar-nightly.sh`, which
also builds the pinned libyaml and the targets) runs per input:

- `fuzz_diff <file>` — the DIFFER invariant gate (standalone build; a
  DIFFER or split not carried by the comparator arms / divergence ledger
  aborts);
- `yepdiff <file>` — the verdict classifier (`EQUAL`, `BOTH-ERROR`,
  `DIFFER`, `YEPTRIS-ONLY-ACCEPT`, `LIBYAML-ONLY-ACCEPT`).

Outcome per input:

| outcome | meaning |
|---|---|
| `agree` | `EQUAL` and the gate passed |
| `both-error` | `BOTH-ERROR` (the invariant's "both reject") |
| `carried` | a DIFFER/split the gate accepted: a comparator arm or the divergence ledger carries the documented class |
| `libyaml-deviation` | a split waived by `scripts/grammar-libyaml-deviations.json` (libyaml rejects spec-valid YAML 1.2) |
| `fail` | an unclaimed DIFFER/split, a crash, or a timeout |
| `skipped-budget` | the wall-clock budget ran out before this input |

Every entry in `scripts/grammar-libyaml-deviations.json` waives ONE
verdict class for ONE production — currently `flow-empty-key` x
`YEPTRIS-ONLY-ACCEPT` (libyaml requires a node before the `:` separator,
so `{: v}` and `[: v]` are errors for it; 1.2.2 [146]/[150], Example
7.17, the suite-CFD4/2JQS class). A `DIFFER` or a `LIBYAML-ONLY-ACCEPT`
in that production is never waived.

Bounds: `--budget-secs` (wall clock), `--per-input-timeout` (per child),
core dumps disabled (`RLIMIT_CORE 0`) and a 32 MiB child stack in the
harness; `ulimit -c 0` in the nightly script.

Exit 0 iff every matrix cell is covered and no input failed.

### Artifact

`<out>/report.json`, `<out>/report.md`, `<out>/manifest.json`, and
`<out>/failures/` (failing inputs + stderr). `report.json` carries the
aggregate verdicts/outcomes, the failure list, the deviations applied,
and a `cells` array — one entry per matrix cell with its `hits` count,
per-cell `verdicts`, and `status` (`ok` / `fail` / `partial` / `gap`).
`report.md` renders the production x context hit ledger as a table. The
workflow uploads all of it as the `grammar-coverage` artifact.

## Running locally

```bash
# generator only
python3 scripts/gen-grammar-corpus.py --selftest
python3 scripts/gen-grammar-corpus.py --seed 1980 --out /tmp/grammar-corpus
python3 scripts/gen-grammar-corpus.py --list-cells

# differential run against any libyaml checkout (build/libyaml.a)
cmake -B build-grammar -S . -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DYEPTRIS_LIBYAML_ROOT=$HOME/src/external/libyaml
cmake --build build-grammar --target fuzz_diff yepdiff
python3 scripts/run-grammar-diff.py --build build-grammar --seed 1980 \
    --out /tmp/grammar-out
# or, end to end incl. libyaml fetch/build and the selftest:
YEP_LIBYAML_ROOT=$HOME/src/external/libyaml scripts/run-grammar-nightly.sh 1980 0 900

# ctest entries
ctest --test-dir build-grammar -R 'grammar-gen-selftest|grammar-diff'
```

Expected run: 278 inputs, 264 `agree`, 14 `libyaml-deviation`
(`flow-empty-key`), 0 failures, ~3-15 s depending on host load.

## Findings and the nightly discipline

A `fail` is a conformance finding: repro the input, run the gate
classification (`yepdiff`), ddmin, then either fix the engine and pin it
under `test/unit/` (or a `fuzz-diff-PIN` ctest), or carry/pin the
documented comparator divergence per the nightly discipline.

The first run of the matrix found one engine bug (the `block-explicit-key`
production in the `explicit-key` context):

```
?
  ? a
  : b
: v
```

The inner `:` line completed the inner explicit pair and cleared the
single `q_key_pending` flag while the outer pair was still pending, so
the outer value line read as a bare `:` entry: yeptris emitted
`{ {a: b} => null }, { null => v }, { null => null }` where libyaml reads
`{ {a: b} => v }`. `src/yeptris/parse/engine.c` now keys the `:`
completion on the pending stack (the `qmd_n` depth check); pinned by
`Parse.ExplicitKeyCompactMapValueBindsOuterPair`. The two
`flow-empty-key` splits (`{: v}`, `[: v]`) are a documented libyaml 1.1
deviation (yeptris follows the spec) and are recorded in
`scripts/grammar-libyaml-deviations.json`.
