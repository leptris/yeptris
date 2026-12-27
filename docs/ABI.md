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
