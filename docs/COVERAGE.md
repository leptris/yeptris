# Coverage — the source-based coverage report and floor

Issue #1982: coverage of `src/yeptris/` is measured nightly, published as
a workflow artifact, and ratcheted by a floor file.

## What is measured

Line and function coverage of every source file under `src/yeptris/`
(the engine core), from one instrumented clang build:

- `-fprofile-instr-generate -fcoverage-mapping` on every TU (source-based
  coverage, LLVM's frontend instrumentation — no gcov).
- `YEPTRIS_ENABLE_FUZZING=ON` so the libFuzzer corpus walkers
  (`*_lf`) exist; the walkers imply ASan (and UBSan on Linux), so the
  instrumented binaries are Debug + sanitizers.
- The unit suite (`test/test_unit`, every test) plus the eleven
  non-differential corpus walkers run once over every corpus:
  `fuzz_parse_lf`, `fuzz_roundtrip_lf`, `fuzz_feed_lf`,
  `fuzz_transcode_lf`, `fuzz_batch_lf` over the union seed corpus (the
  generated grammar seeds, the libyaml snapshots, the committed parse
  corpus, the yaml-test-suite and JSONTestSuite `test_parsing` corpora
  when fetched); `fuzz_cbor_lf`, `fuzz_marshal_lf`, `fuzz_validate_lf`,
  `fuzz_json_patch_lf`, `fuzz_schema_compile_lf` over their committed
  corpus directories; and `fuzz_json_events_lf` over the parse corpus
  and JSONTestSuite. `-runs=0` walks each corpus input exactly once (no
  mutation), so the run is deterministic and bounded by corpus size.

`fuzz_diff_lf` stays out of the coverage walk: its job is the libyaml
differential, and it aborts on the documented DIFFER families (it is
driven by the nightly with a curated comparator corpus). Its yeptris
paths ride the other parse legs.

## Reproduce locally — one command

```bash
scripts/fetch-corpora.sh    # optional: adds the conformance corpora to the union seed
scripts/coverage.sh         # build + run + merge + report + floor check
```

Requirements: `clang` / `clang++` (source-based coverage is a clang
feature — the ambient `CC`/`CXX` are ignored; set `COVERAGE_CC` /
`COVERAGE_CXX` to override), `llvm-profdata` and `llvm-cov` (found on
`PATH`, `/opt/homebrew/opt/llvm/bin`, or `/usr/lib/llvm-*/bin`; override
with `LLVM_PROFDATA` / `LLVM_COV`), `cmake`, `ninja`, `python3`.

Useful knobs:

| variable | default | meaning |
|---|---|---|
| `COVERAGE_BUILD_DIR` | `build-coverage` | build directory (also accepted as the positional argument) |
| `COVERAGE_JOBS` | `nproc` / `hw.ncpu` | build parallelism |
| `COVERAGE_FUZZ_RUNS` | `0` | libFuzzer `-runs` (`0` = walk each corpus input once) |
| `COVERAGE_SKIP_FUZZ` | `0` | `1` = unit suite only (quick local loop) |

`scripts/coverage.sh --no-floor` skips the floor check (the report is
still written).

## Outputs

Under `build-coverage/coverage/`:

- `coverage-summary.json` — the machine-readable summary: totals
  (`lines`, `functions`: `covered`, `count`, `percent`) and one entry
  per source file under `src/yeptris/`. Paths are normalized to the
  `src/yeptris/...` prefix so the JSON is machine-independent.
- `coverage-table.txt` — the readable per-file table (filename, line %,
  covered/total, function %, covered/total, TOTAL, floor verdicts).
- `coverage.profdata` — the merged profile; `lcov/<binary>.lcov` — the
  per-binary LCOV exports the report merges.

The merge is a count-sum per line and per function across the
binaries: a line or function is covered when any instrumented binary
executed it at least once. `scripts/coverage-report.py` does the merge,
the summary, the table and the floor check; `--selftest` proves the
merge and that a seeded floor drop fails.

## The floor

`scripts/coverage-floor.json` holds the recorded baseline percentages
for `src/yeptris/`:

```json
{
  "lines": 0.0,
  "functions": 0.0
}
```

`scripts/coverage.sh` fails (exit 1) when a measured dimension is below
its floor. The ratchet is manual and deliberate: after a PR raises
coverage, update the floor to the new measured value; never lower it
without an explicit decision in the PR that does so.

## CI

`.github/workflows/coverage.yml` runs nightly (03:30 UTC) and on
`workflow_dispatch`: it installs `clang llvm`, fetches the conformance
corpora, runs the report selftest, runs `scripts/coverage.sh` (the floor
gate is the job's exit status) and uploads `coverage-summary.json` +
`coverage-table.txt` as the `coverage-report` artifact (`if: always()`,
so a floor failure still publishes the report that explains it).
