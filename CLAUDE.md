# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project

**yeptris** — the YAML counterpart of **libleptris** (`~/src/leptris/leptris`): `libyeptris` (pure C11, zero required runtime deps, stable C ABI, opaque handles), a `yeptris` CLI, a benchmark suite against the field, and lockstep bindings (Ruby FFI gem + native bundle, Python ctypes, Rust crate, TS/WASM npm).

**State: v0.6.107 is live on all five runtimes.** The read side is at or ahead of the field on the canonical fixtures (yaml at parity with rapidyaml, json within 1.5× of simdjson/yyjson); the JSON write side runs 3.06× over 0.6.104 via the tape-direct emit and the tape face beats native `JSON.parse` in wasm. The active fronts are named in `benchmarks/PERF-LEDGER.md` — read it before designing any performance cut.

Mission, in priority order:

1. **Conformance** — YAML 1.2 core schema (libyaml/Psych-compatible 1.1 lenient mode); the yaml-test-suite bar; `fuzz_diff`'s DIFFER invariant (yeptris and libyaml agree — same events or both reject — on ANY input).
2. **Port the reference suites** — libyaml's harnesses and Psych's Ruby suite run against yeptris drivers/bindings.
3. **Beat everyone on every measure** — parse, emit, stream, allocations, peak memory, end-to-end per binding. Every claim carries harness numbers; every dead end is recorded in the perf ledger.
4. Correctness beats speed; a dimension beats a language; then we make speed catch up.

## Build & test

```bash
cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release   # LTO on by default for Release
cmake --build build
ctest --test-dir build --output-on-failure                # ~1340 tests
```

Options follow leptris naming: `BUILD_TESTING` (ON), `YEPTRIS_BUILD_CLI` (ON), `YEPTRIS_BUILD_BENCHMARKS` (OFF), `YEPTRIS_BUILD_SHARED`/`_STATIC`, `YEPTRIS_ENABLE_ASAN`, `YEPTRIS_ENABLE_FUZZING` (libFuzzer, needs LLVM clang).

```bash
# single test: ctest by name, or the one GoogleTest binary
ctest --test-dir build -R 'JsonTape.*'
./build/test/test_unit --gtest_filter='JsonTape.*'

# the fuzz harnesses: Debug + ASan/UBSan, libFuzzer ON → the *_lf binaries
cmake -B build-lf -S . -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_BUILD_TYPE=Debug -DYEPTRIS_ENABLE_ASAN=ON -DYEPTRIS_ENABLE_FUZZING=ON
./build-lf/test/fuzz_parse_lf -runs=0 corpus          # a corpus walk (ulimit -s 32768)
./build/test/fuzz_diff crash-<sha>                     # standalone file mode (FUZZING=OFF build)

# the performance referees
./build/benchmarks/matrix/bench_matrix benchmarks/results --quick     # vs rapidyaml/simdjson/libyaml
./build/benchmarks/tape/bench_tape_charset                            # the ASCII/WIDE/ALLWIDE/TABS lanes
scripts/validate.sh [build-dir]                       # the pre-completion gate: build→tests→CLI→leaks
```

Leak gates: `leaks --atExit -- <cmd>` ×3 (macOS), `valgrind --leak-check=full --error-exitcode=1` (Linux). Format with `/opt/homebrew/opt/llvm/bin/clang-format` — CI's required check is **LLVM 18** (keep 22 clean locally too). Every binary run in a loop gets `ulimit` + a wall-clock bound. The bindings live in their own repos (`~/src/leptris/yeptris-{ruby,py,rs,ts}`): the Ruby gem is `bundle exec rspec` (single example `spec/…:LINE`); its CI tests the **newest released engine tag**.

## Architecture

Three strict layers, top depends only on the layer below:

```
CLI (cli/)              → argument parsing via a command registry; never touches core structures directly
Public API (src/include/yeptris/) → one header per face (parse, emit, json, tape, cbor, marshal, schema,
                                    plan, events, values, visit, resolve, validate, dom) + types.h; opaque, ABI-stable
Core (src/yeptris/)     → the implementation below
```

- `common/` — `simd_text` (AOT SIMD kernels, AVX2 + NEON + SSE2/scalar TUs, runtime dispatch), `string_view`, `chartype`, `port`.
- `scan/` — bytes→facts: line-start/indentation tables, indicator classification, quoted-span/escape scanning, the JSON clean-scan (`yep_scan_json_clean`, SWAR probes), the plain-safe/dq-forced sets.
- `parse/` — single-pass, non-recursive state machine with an explicit indentation stack; depth guards reject pathological nesting with an error. **The JSON fast path produces a lazy tape, not a tree**: `parse_json` runs the fused record walk (`tape.c`) on gate-proven input — a high byte inside a string is content (the quote block validates non-ASCII in place with the encoding DFA); ill-formed input falls to the strict sequence, whose verdicts the fast routes must match exactly.
- `tape.c` + `dom/ytape.c` — the JSON tape: 8-byte records (`kind:8 | len:24 | off:32`) over the document's own bytes. Spans ≥ 16 MiB are **refused** at the walk (the parser falls to the eager DOM build, byte-identical) — the 24-bit length is never masked and the reserved CONT record is unwired. `dom_from_tape` materializes the DOM on first touch, pre-sized from the record count.
- `dom/` — compact nodes (int32 compressed pointers), interning, O(1) child access; `dom/build` is the eager builder.
- `emit/` — `tape_json.c` walks tape records directly for un-materialized documents (no tree, same scalar spellings, every decline reaches the materialize path); the DOM walks (`writer.c`) share the writer primitives; `float/` is the two-tier shortest-round-trip printer — exported as `yeptris_d2s_json`, the ONE float printer for the library and every binding. Canonical mode: `serialize(parse(serialize(x)))` byte-stable.
- `batch.c` — `yeptris_parse_batch`: one call, N inputs, a fixed worker pool. The library's only pthread TU: `.symver` compat pins + exclusion from the LTO pool keep the documented glibc 2.14 floor on any host toolchain.
- `events/` — pull (StAX-style), push (libyaml-compatible), and the recorder (bulk drain).
- `memory/` — contiguous per-document arena, content-derived sizing; `yeptris_document_free` frees everything in one call.
- `encoding/` — UTF-8 native; UTF-16/32LE/BE input transcoding with BOM sniffing. Output is always UTF-8.
- `cbor/`, `marshal/`, `schema.c`, `plan.c`, `resolve/`, `validate/`, `visit`, `build.c` — the wire and query faces, all riding the same engine.

### Architecture laws (enforced in review)

- **MECE** — bytes→facts is `scan/`'s alone; facts→events is the one parser engine; events→nodes is `dom/`; nodes→bytes is `emit/`. Charset only in `encoding/`; allocation only in `memory/`; every truth table lives once in its owning module.
- **SSOT** — one types header; one string representation (`YepView` offset+length); one engine behind DOM/pull/push/recorder/tape; style decisions made once at parse; version synced only by `scripts/bump-version.sh` (CMakeLists is the source of truth; CHANGELOG and vcpkg.json sync from it).
- **OCP** — extension is registration, never core edits: node kinds (vtable), SIMD ISA slots, event sinks, schema resolvers, emitter style rules, CLI commands, input encodings. A `switch` outside its table's dispatch point is a bug.
- **OOP-in-C** — opaque handles, per-function `Memory:` ownership comments, no struct fields in public headers. ABI changes are append-only; check exported symbols before/after (`nm -gU`) — nothing existing may move.
- **The size-versioned options law** — every options-struct field is gated on its own `offsetof`, never `sizeof(*opts)`; older callers with smaller structs keep working.
- **The route law** — a fast route's declines reach the general path untouched, so bytes cannot drift; a fast route that changes any verdict (not just bytes) is a bug. Comparator carry only when a documented engine divergence is intended.
- **Binding-facing** — binding CI rides the newest released engine tag (a binding PR needing newer behavior merges after the C tag, capability-probed); a binding's FFI mirror of an engine struct must carry a load-time size guard against the pinned tag; **no `FFI::Struct#[]` in Ractor-reachable faces** (ffi's `StructLayout` field cache is written unsynchronized — parallel Ractors tear a colliding slot; read frozen offsets via `get_pointer`) and **finalizers register on the main Ractor only** (MRI's finalizer table desyncs under parallel-Ractor define/undefine). The Ruby census pin holds `lib/` at zero `Struct#[]` call sites.

## Testing and the fuzz treadmill

- `test/unit/` — one GoogleTest binary; `test/compat`, `test/conformance` (yaml-test-suite), `test/flow`, `test/port/libyaml/`, `test/tools`.
- `test/fuzz/` — 11 harnesses: parse, roundtrip, feed, transcode, **diff** (the libyaml differential), cbor, marshal, schema_compile, validate, batch, plus the family classifier. The nightly is `.github/workflows/fuzz-nightly.yml` (no `nightly.yml`); corpora come from `scripts/fetch-corpora.sh`.
- **The DIFFER invariant**: a divergence is a conformance finding. The discipline per catch: repro the artifact with the standalone ASan harness → instrument WHICH detector gate declines → ddmin to a same-gate floor → comparator carry in `fuzz_diff.c` (the `yd_*` detectors cite run id/artifact/floor) → corpus pins + ctest entries riding the standing globs → battery + pre/post corpus comparison (0 regressions) → close with the drill report → dispatch the nightly and verify its headSha is the merge SHA.
- CI: build + ctest matrix (7 platforms incl. QEMU riscv64), ASan/UBSan/TSan, clang-format (LLVM 18), benchmarks on push. Concurrency contract: one document per thread; read-only sharing safe.

## Release train

`gh workflow run release.yml -f next_version=X.Y.Z` cuts the engine: CHANGELOG's `[Unreleased]` section is **required** (the rename gate) and must describe exactly what the tag contains — a fix that lands after the cut is amended ONTO the release branch (a real commit, which also fires the PR checks the workflow's own push never does) rather than re-cut. The release PR merges by rebase; the merge creates the tag + GitHub Release + platform gems. The bindings follow: the Ruby train is in-repo (`release.yml` → bump PR → approve its `action_required` CI → merge → idempotent re-dispatch → tag → trusted publish), rs vendors the engine snapshot at the tag (its crate number trails the engine by one — release-plz bumps from the crate's own version), py publishes wheels from a tag, ts bumps `ENGINE_REF` to the tag. A binding leg against an unreleased tag fails by design.

## Conventions

- **C11** (`CMAKE_C_STANDARD 11`, extensions off — `_Static_assert` is not a keyword in MSVC's C99 mode), `-Wall -Wextra -Wno-unused-parameter`, warning-clean; CI builds `-Werror`. Benchmarks are C++11.
- All allocations reachable from a document live in its arena; ownership is document-scoped, no refcounting.
- **Measure-and-revert**: a perf change ships only outside the noise band of interleaved alternating pairs (medians of per-pair ratios, the band reported); inside the band it reverts and gets a ledger dead-end line. Hotspot profiles are load-robust; medians are not — the box is shared, never kill processes you did not launch, and bound every run.
- Performance claims cite the referee harness; the ledger row (date — front — profile — cuts — measured — parity — verdict) is part of the PR, not an afterthought.
- Work is tracked on TODO boards (`TODO.md` + topical `TODO.*`); one executed plan per item.
- All changes go through PRs. Never commit/push to main, never create tags — releases go through the workflow only. Stage explicit paths, never `git add -A`. No AI attribution anywhere. PR/issue bodies go through `--body-file`, never inline.

## Where to look for context

- `benchmarks/PERF-LEDGER.md` (~4.7k lines) — every perf win and dead end with numbers; cite before designing a cut.
- `TODO.md` + `TODO.impl/NN-*.md` — the implementation board; `PLAN.md` — the roadmap.
- `~/src/serialbench/{serialbench-c,serialbench-ruby,serialbench-js,…}` — the external referee lanes that price the releases (read-only; copy what you need and build against your own worktree).
- `~/src/external/libyaml/src/yaml_private.h` — libyaml internals and 1.1 semantics; `~/src/external/libfyaml/src/lib/fy-atom.h`, `fy-emit.c` — conformance and emitter references; `~/src/external/psych/lib/psych/` — Ruby-side semantics the binding reproduces.
- `~/src/leptris/leptris/CLAUDE.md`, `README.adoc`, `VALIDATION.md` — the conventions this repo inherits.
