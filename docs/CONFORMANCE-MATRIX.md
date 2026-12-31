# Conformance Matrix

Status: **published** (issue #2019). The reproducible three-axis proof of
YAML 1.2.2 conformance on the C core, the failure-ratchet baseline, and
the differential and vector corpora that ride beside it.

The three-axis harness is `test/conformance/matrix.c`
(`test_conformance_matrix`, ctest `conformance-matrix`); the aggregate
generator is `scripts/conformance-matrix.sh`. The committed
machine-readable artifact is `test/conformance/matrix-baseline.json`.

## 1. What is measured

Every case of the pinned yaml-test-suite (`scripts/fetch-corpora.sh`,
pin `da267a5c4782e7361e82889e76c0dc7df0e1e870`) is scored on three
independent axes:

| axis | question | pass means | na |
| --- | --- | --- | --- |
| verdict (accept/reject) | does the engine's parse verdict agree with the suite's `fail: true` / `error` marker? | valid inputs parse, invalid inputs reject | never (all 395 cases) |
| event stream | does the engine's event stream match the suite's `tree` field (test.event format)? | byte-equal modulo trailing whitespace/newline (the `test_conformance` comparison) | error-marked cases (no tree expectation) |
| JSON value | does the YAML-loaded value equal the suite's `json` field? | the value compare below | error-marked cases and valid cases carrying no `json` field |

**The YAML-loaded value.** The DOM is read under the `12_CORE`
resolver with:

- aliases resolved to their targets (bounded chain, cycles mismatch);
- tags projected: `!!null`, `!!bool`, `!!int`, `!!float` typed to their
  JSON values (ints via the core-schema forms: decimal, `0x`, `0o`),
  `!!str` and custom tags as strings — YAML 1.2.2 §6.9.1 resolves the
  `!` non-specific tag on a scalar to `tag:yaml.org,2002:str`, and
  Example 6.28 pins `! 12` → `"12"`;
- mapping keys stringified the JSON way (a scalar key's value bytes; an
  int key its decimal image; a bool key `true`/`false`; a null key
  `null`); collection keys have no JSON object spelling and mismatch;
- numbers compared by value (int64 exact when both sides are ints, else
  IEEE double), mappings compared order-insensitively, sequences in
  order.

Constraints and suite data conventions handled by the harness:

- **Multi-document inputs**: the suite's `json` field is then a stream
  of JSON values, one per YAML document (e.g. `9WXW`, `6WLZ`, `5TYM`).
  The harness splits the stream into top-level value spans and compares
  document *i* against value *i*.
- **Empty expectation**: the suite spells the JSON value of an empty
  document stream as `json: ''` (e.g. `98YD`, `8G76`, `AVM7`, `HWV9`,
  `QT73`); it is compared as zero JSON values against zero documents.
- **`json` inheritance**: a multi-entry `src/<id>.yaml` file omits a
  field whose value is unchanged from the previous entry; the suite's
  own `bin/YAMLTestSuite.pm` fills `json` (and `tree`/`dump`/`emit`/
  `toke`) from the previous entry of the same file. `suite.c` applies
  the same rule for `json` (two valid cases — `2G84#4` and `4MUZ#2` —
  ride an inherited value).

### Result at v0.6.127

| axis | pass | fail | na |
| --- | --- | --- | --- |
| verdict (accept/reject) | 395 | 0 | 0 |
| event stream | 301 | 0 | 94 |
| JSON value | 273 | 1 | 121 |

395 cases = 301 valid documents + 94 error-marked inputs. 274 of the 301
valid cases carry a `json` expectation (27 carry none in the suite:
duplicate or collection keys, explicit-key and anchor forms with no
unambiguous JSON image); 121 = 94 error cases + 27 without a `json`
field. Per-case rows live in
`test/conformance/matrix-baseline.json`; the same report shape is
written to `build/conformance-matrix/yaml-matrix.json` and
`yaml-matrix.md` by the generator.

#### Known pinned failure

| case | axis | adjudication |
| --- | --- | --- |
| `UKK6#3` | JSON value | Input is `!` (the bare non-specific tag on an empty scalar). The suite's `json` is `null`; YAML 1.2.2 §6.9.1 and Example 6.28 resolve `!` on a scalar to `tag:yaml.org,2002:str`, so the loaded value is the string `""`. Suite data inconsistency, not an engine defect: the case is pinned as `fail` in the baseline so it cannot change silently. |

#### Scope notes

- The suite's `src/` tree holds 403 entries; the harness loads the 395
  that carry an explicit `tree`/`fail`/`error` expectation. The other
  8 are the skip-marked `ZYU8` file and continuation entries whose tree
  comes from the suite's per-file cache. `test_conformance` (ctest
  `conformance`, `YEP_STRICT=1`) is the same 395-case event comparison.
- Entry splitting recognises the suite's `- name:` / `- fail:` /
  `- yaml:` / `- error:` / `- brief:` keys; `SM9W`'s `- tags:` entry
  merges into the previous one (same as `test_conformance`). The loader
  is shared so both harnesses always score the same 395 cases.
- This matrix is the **C core**. The five binding runtimes (ruby, py,
  rs, ts, cli) ride the released engine tag in their own repositories;
  a binding-level matrix is out of this artifact.
- **Differential minefield corpus**: the FH St. Pölten thesis "Parsing
  YAML is a minefield" 245-case corpus is not distributed with the
  repository. The differential corpus used here is the repo's own — the
  yaml-test-suite, psych-pure, the libyaml snapshots and ledger, the
  fuzz corpora, JSONTestSuite, toml-test, json5-tests, the RFC 8949 CBOR
  vectors and the JSON-Schema-Test-Suite (§3 below).

## 2. The ratchet

`test/conformance/matrix-baseline.json` is the committed ratchet
baseline (one row per case, per-axis `pass`/`fail`/`na`, plus the axis
summary).

- `ctest -R conformance-matrix` runs the harness with
  `--baseline test/conformance/matrix-baseline.json`. A case that
  passed on an axis in the baseline and no longer does exits 1 with
  `REGRESSION <id> <axis>: pass -> fail`. A corpus case absent from
  the baseline exits 1 with `NEW <id>` — the baseline is stale and must
  be regenerated.
- Improvements (baseline `fail` -> current `pass`) are reported and do
  not fail. Ratchet them into the baseline with `--update-baseline`.
- Regenerate after a deliberate corpus-pin bump or an improvement:

  ```sh
  ./build/test_conformance_matrix test/conformance/data/yaml-test-suite/src \
      --baseline test/conformance/matrix-baseline.json \
      --update-baseline test/conformance/matrix-baseline.json
  # or
  scripts/conformance-matrix.sh --update-baseline
  ```

  Never hand-edit the baseline. When the suite pin moves, update
  `YTS_PIN` in `scripts/fetch-corpora.sh` and in `matrix.c` together.

## 3. The corpora and the gates

`scripts/conformance-matrix.sh` runs the matrix and every differential
or vector gate the build carries and writes
`build/conformance-matrix/report.{json,md}`. An absent corpus (fetched
by `scripts/fetch-corpora.sh`) or an unbuilt binary is reported as
`skip`, never failed.

| gate | corpus | pin / source | count | what it proves |
| --- | --- | --- | --- | --- |
| `conformance-matrix` | yaml-test-suite `src/` | `da267a5c` | 395 cases | verdict / event / JSON value (§1) |
| `conformance-pure` | psych-pure `.tml` ports | checked in | 67 | event tree 67/67 |
| `libyaml-diff` | libyaml snapshots + ledger | checked in | 405 inputs | libyaml event stream vs yeptris: 338 pass, 67 libyaml-vs-suite splits carried in `test/port/libyaml/ledger.txt`, 0 yeptris divergences |
| `events-crosscheck` | libyaml snapshots | checked in | 405 | push / pull / pull-batch / recorder / iterparse event streams identical |
| `emit-diff` | libyaml snapshots + ledger | checked in | 259 inputs | emitter differential: 0 divergences, 20 ledger-waived |
| `flow-direct-diff` | yaml-test-suite + psych-pure + snapshots | checked in | 848 cases | fast flow path vs engine: 0 failures |
| `block-pair-diff` | same | checked in | 853 cases | block-pair fast path vs engine: 0 failures |
| `fuzz_diff` DIFFER invariant | fuzz corpora, libyaml linked | `.github/workflows/fuzz-nightly.yml` + ctest `fuzz-diff-*` | nightly + per-carry pins | on any input yeptris and libyaml produce the same events or both reject (documented comparator carries in `test/fuzz/fuzz_diff.c` + `family_classify.c`). Needs a libyaml checkout (`-DYEPTRIS_LIBYAML_ROOT`); not part of the script run |
| `json-suite` | JSONTestSuite `test_parsing` | `1ef36fa0` | 318 files | pinned YAML-semantics verdicts 318/318 (`test/flow/jsonsuite-expected.txt`) |
| `json-suite-strict` | JSONTestSuite `test_parsing` | `1ef36fa0` | 283 `y_`/`n_` files | strict RFC 8259 verdicts 283/283 (95 accept, 188 reject; `i_` informational) |
| `json-events-suite` | JSONTestSuite `test_parsing` | `1ef36fa0` | 318 files | JSON pull face verdict parity with `yeptris_parse_json`, events rebuild the DOM, marks address their bytes: 0 bad |
| `tape-diff` | JSONTestSuite `test_parsing` | `1ef36fa0` | 318 files | lazy tape vs tree: 0 failures (162 escaped-span skips) |
| `jsonschema-suite` / `jsonschema-suite-optional` | JSON-Schema-Test-Suite draft 2020-12 (vendored fixtures) | checked in | 46 files | 1274 pass, 24 carried (the `carries.txt` ledger), 0 failed; carried failures enumerated in `test/conformance/jsonschema/MATRIX.md` |
| `jsonschema-corpus` | JSON-Schema-Test-Suite (fetched) | `3f05891c` | GTest | mandatory + format cases; skipped when the corpus is absent |
| `toml-suite` | toml-test (TOML 1.0.0) | `96fd0884` | fetched | verdict + value parity + diagnostics; skip when absent |
| `json5-suite` | json5-tests | `ceb24d40` | fetched | verdict parity + strict-JSON emission + plain-JSON differential; skip when absent |
| `cbor-rfc8949` | `test/fuzz/corpus/cbor` | checked in, 102 seeds (RFC 8949 Appendix A Table 6 + Appendix F.1, `scripts/gen-cbor-seeds.py`) | 102 | decode / canonical re-encode invariants over the normative vectors incl. malformed rejects |
| `cbor-vectors` | GTest `Cbor*` (`test_unit`) | — | 74 tests | RFC 8949 Appendix A decode, canonical re-encode, Appendix F.1 rejects, §8 diagnostic notation, strict minimality, indefinite forms |
| `msgpack-corpus` / `msgpack-vectors` | `test/fuzz/corpus/msgpack` (28 seeds) + GTest `MsgPack*` | — | 28 seeds / 19 tests | MessagePack spec type table, canonical re-encode, timestamp wire forms, malformed rejects |

CBOR canonical-form and CDDL extensions are tracked separately (#2018).

Other repo-level suites that run in the `test_unit` ctest set beside
these (unchanged): `json-patch` (RFC 6902 vectors), `jmespath`,
`jsonpath` (RFC 9535 CTS), `json5`/`toml` parse pins, the JSON-Pointer
and CBOR/MessagePack/Marshal unit pins; the corpus drivers
`fuzz-json-events-corpus` and the fuzz regression corpora ride the
ctest set too. The pinned corpora list, with revisions, is
`scripts/fetch-corpora.sh`.

## 4. Reproduce

```sh
cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=ON -DYEPTRIS_WARNINGS_AS_ERRORS=ON
cmake --build build --target test_conformance test_conformance_matrix test_unit \
    test_jsonsuite json_events_suite tape_diff test_libyaml_diff \
    test_events_crosscheck test_emit_diff flow_direct_diff block_pair_diff \
    test_jsonschema_suite toml_suite json5_suite fuzz_cbor fuzz_msgpack
scripts/fetch-corpora.sh                # pinned corpora into test/conformance/data/

# the ctest gate (baseline ratchet)
ctest --test-dir build -R '^conformance-matrix$' --output-on-failure

# the published aggregate report
scripts/conformance-matrix.sh           # writes build/conformance-matrix/report.{json,md}

# the matrix alone, with the failing-case detail
./build/test_conformance_matrix test/conformance/data/yaml-test-suite/src \
    --baseline test/conformance/matrix-baseline.json --verbose
```

CI: `test.yml` runs `scripts/fetch-corpora.sh` before the full
`ctest` matrix on every platform (Linux/macOS/Windows, arm64/riscv64
QEMU), so `conformance-matrix` is a gate on every leg; an absent corpus
skips (exit 77) rather than failing.

## 5. Published artifacts

- `test/conformance/matrix-baseline.json` — the committed per-case
  matrix (rows + axis summary) at the pinned suite; the ratchet
  baseline.
- `docs/CONFORMANCE-MATRIX.md` — this page.
- `scripts/conformance-matrix.sh` — the generator; its output is
  `build/conformance-matrix/report.json`, `report.md`,
  `yaml-matrix.json`, `yaml-matrix.md` and `logs/<gate>.log`.
