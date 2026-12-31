# yeptris ABI policy (TODO.impl/20)

## Pinned by test (`test/unit/test_abi.cpp`)

- **Handles are opaque and pointer-sized**: `YeptrisDocument`,
  `YeptrisNode`, `YeptrisParser`, `YeptrisPullParser`,
  `YeptrisRecorder`, `YeptrisIterparse`, `YeptrisEmitter`. No struct
  fields in public headers — bindings hard-code nothing but the
  pointer.
- **Enum values are ABI**: `YeptrisStatus`, node kinds, scalar styles,
  tag ids, event types, `YeptrisPointerKind`. Changing a value requires
  a major bump and a binding rebuild; adding new values at the end is
  compatible.
- **Status codes are 0..11, contiguous, 0 = OK** (9 `SCHEMA`, 10
  `NOT_FOUND` (#1944, JSON Pointer), 11 `PATCH` (#1946, JSON Patch) —
  all appended).

## Option structs are versioned by size

- `YeptrisParseOptions`, `yeptris_emit_options`, `yeptris_batch_options`
  (`parse.h`, TODO.ffi-batch — the batch struct carries the leading
  `uint32_t size` field and gates every reader on
  `offsetof(field) + sizeof(field)`, the #924 law): callers initialize
  with `sizeof(struct)`; the library treats a smaller-than-expected
  `size` as "older caller" and reads only the fields that existed
  then. Never reorder; only append.

## Exported scalar kernels consumed across FFI

- `yeptris_d2s_json` (`json.h`, #1821): the JSON float printer a
  binding's native dump calls instead of vendoring a second copy —
  the emitter's own entry, so the bytes agree by construction. Its
  buffer floor `YEPTRIS_D2S_JSON_MAX` (32) is ABI like an option
  struct's size: bindings allocate the output buffer from it, and
  the printer may write less, never more. An appended export only —
  the symbol set grows, no existing entry changes.

## Result structs consumed across FFI

- `yeptris_json_tape` (`tape.h`, TODO.restructure/85): bindings read
  the column pointers and `count` directly after ONE
  `yeptris_parse_json_tape` call — the drain-columns shape, not a
  per-value call. The struct layout (pointer fields, `int_min`
  flag) is ABI like an option struct: never reorder, only append.
  `_block` is the library's; hosts free via `yeptris_tape_free`
  only. On the record-primary routes (the lenient entry,
  `yeptris_parse_json`'s lazy tape) the parse reserves the 8-byte
  records alone and `yeptris_tape_columns` carves the column region —
  its nonzero return means the pointers are still NULL and a later
  call retries, so a binding reading the pointers makes that call
  first (the shape every binding already rides) and treats a nonzero
  answer as an allocation failure, never as an empty tape.
- `yeptris_schema_column` / `yeptris_desc_node` (`schema.h`): gated
  by `YEPTRIS_DESC_ABI` (see docs/schema-abi.md).
- `yeptris_string_view` (`tape.h`, #2022): the decoded string view a
  consumer reads after `yeptris_tape_string_view` or
  `yeptris_plan_result_str_view` — `p`/`len`/`owned` (pinned by
  offsets in `test_abi.cpp`). Never reorder; only append. `owned ==
  0` borrows the tape's source buffer (or the document for the DOM
  plan leg); `owned == 1` is a heap decode released with
  `yeptris_string_view_free`. The two view accessors are appended
  exports — the symbol set grows, no existing entry changes.
- `yeptris_pointer_view` (`query.h`, #1944): the JSON Pointer answer a
  binding reads after `yeptris_tape_at_pointer` /
  `yeptris_document_at_pointer` — `kind`/`owned`/`exact`/`b` then
  `str`/`str_len`/`i64`/`f64` (pinned by offsets in `test_abi.cpp`).
  Never reorder; only append. A view with `owned == 1` (a tape string
  that had to be unescaped) is released with
  `yeptris_pointer_view_free`; every other view borrows. The JSON
  Patch faces (`yeptris_json_patch`, `yeptris_json_merge_patch`) are
  appended exports — the symbol set grows, no existing entry changes.

## Shared library versioning (when `YEPTRIS_BUILD_SHARED` ships)

- ELF soname `libyeptris.so.MAJOR`; dylib compatibility version
  `MAJOR.0.0`. A change to any pinned value bumps MAJOR.

## Version SSOT

- `project(VERSION)` in the root `CMakeLists.txt`;
  the release workflow syncs `vcpkg.json`, the port manifest, and
  `CHANGELOG.md` from it.

## Mechanical gate (`scripts/abi-gate.sh`, issue #1956)

The append-only law is enforced in CI (`.github/workflows/trust.yml`)
other than by `nm` diffs at review time:

- `scripts/abi-gate.sh` extracts the base ref (default: the latest
  reachable release tag) and `HEAD`, builds `libyeptris.so` at both
  with debug info (RelWithDebInfo, LTO off), checks the exported
  symbol list (`nm -D`: every base symbol must still exist), then runs
  `abidiff --no-added-syms --suppressions scripts/abi-suppressions.txt`.
- `--no-added-syms` makes added exports legal; the suppression file
  allows two shapes only: the size-versioned options-law shape (a data
  member inserted at `end` with `has_size_change = yes`), and layout
  changes of the opaque handle types (forward-declared in the public
  headers and defined only in the library — callers hold pointers, so
  the pointee layout is not ABI; a changed signature that mentions a
  handle still fails). A removed symbol, a changed signature,
  retyped/reordered/removed fields of a visible struct, and any other
  incompatible change fail the job.
- `scripts/abi-gate.sh --selftest` builds tiny libraries and proves a
  seeded ABI break (changed signature) and a removed symbol fail, while
  an added function and an end-appended field pass. The selftest runs
  in the workflow before the real gate.

The same workflow's `repro-bundle` job proves the native bundle is
reproducible (`scripts/repro-native-bundle.sh`: two clean builds at a
fixed workdir path, pinned yeptris-ruby ref, `SOURCE_DATE_EPOCH`
tar/gzip, sha256 compare); the release workflow attests the native
asset (SLSA build provenance, `actions/attest-build-provenance@v4`)
and publishes an SPDX SBOM plus its attestation.
