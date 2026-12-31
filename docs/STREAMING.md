# Streaming & zero-copy faces (#2022)

What the engine guarantees about memory and string bytes for consumers
that must not materialize whole documents, and the zero-copy decoded
string views the tape/columns/plan routes expose.

## Memory contract by face

"Whole buffer" means the caller owns the bytes and the engine borrows
them; no copy of the document is made. "Stream" means chunks are fed
and discarded by the caller.

| face | input | engine memory | bound | string validity |
| --- | --- | --- | --- | --- |
| `yeptris_push_parse` (`events.h`) | whole buffer, borrowed | engine state + finish pool for folded/escaped scalars; no event store, no DOM | independent of document size for borrowed-scalar documents | during the callback |
| `yeptris_json_pull_next` (`json_events.h`, #1960) | whole buffer, borrowed | fixed cursor + one escape scratch | constant, independent of document size | decoded; borrowed from the input when the string has no escapes, pulled scratch when it does; until the next pull call |
| `yeptris_visit_json` (`visit.h`) | whole buffer, borrowed | fixed scan + escape scratch; no records, no DOM | constant, independent of document size | during the callback (borrowed, or decode scratch) |
| `yeptris_recorder_feed` (`events.h`) | chunk stream | engine step + one document's event records and string arena | largest single document, not the stream | copied into the arena; until the next feed |
| `yeptris_iterparse_next` / `yeptris_stream_iter_next` (`events.h`, `parse.h`) | whole stream | one document's events / one document | largest document | until the next call |
| `yeptris_pull_new` (`events.h`) | whole buffer | the document's event capture | proportional to the document's events | puller arena; until the next call |
| `yeptris_parse_json_tape` / `_lenient` (`tape.h`) | whole buffer, borrowed | 8 B per input byte (records), lazy columns (9 B/byte) only on first `yeptris_tape_columns`; no DOM | linear in input; no tree | raw spans, escapes intact; decoded views via `yeptris_tape_string_view` |
| `yeptris_tape_plan_walk` / `yeptris_document_plan_walk` (`plan.h`) | tape / document | result columns only (rows × lane widths), no tree | linear in projected rows | decoded views via `yeptris_plan_result_str_view` |
| `yeptris_parse` / `yeptris_parse_json` DOM | whole buffer, borrowed | DOM nodes | linear in nodes | borrowed from input (or document-owned when decoded) |

The bounded-memory event walks are `yeptris_push_parse`,
`yeptris_visit_json` and `yeptris_json_pull_next`: their heap footprint
is the engine/cursor state, not the document. The chunked recorder is
bounded by the largest document its stream carries: it parses and drains
each document as soon as a `---` boundary closes it, so a stream of any
length holds one document at a time.

The YAML engine's chunked stepping cuts only at document boundaries
(quoted spans, flow collections and directives are tracked so a cut is
never mis-placed); it does not resume a single document mid-structure.
A consumer that must stream ONE huge YAML document without holding it
uses the YAML **push / visit** faces over a borrowed buffer, or frames
the input itself. JSON consumers can use the lazy pull cursor, which
never copies events or strings and allocates a constant cursor.

### Measured numbers

From `test/unit/test_stream_memory.cpp` (engine counting allocator and
platform heap accounting; re-run locally for your allocator):

- **YAML event walk** (`yeptris_push_parse`'s engine path, counting
  allocator): a 2,000-row document (55,780 B, 12,006 events) and a
  20,000-row document (597,780 B, 120,006 events) both walk with
  **206,712 B** peak engine allocation and 3 allocations — the engine
  struct and its stacks; nothing scales with the document.
- **JSON pull** (`yeptris_json_pull_new` + drain, platform heap delta
  around the puller): a 2,000-object array (59,781 B, 12,006 events)
  and a 20,000-object array (637,781 B, 120,006 events) both show a
  **0 B** process-heap delta on macOS zone statistics — the fixed-size
  cursor reuses its blocks and never copies events or strings.
- **Chunked recorder** (a ~2.0 KiB document × 100 vs × 1,000, fed in
  ~8 KiB chunks; 199,186 B / 40,602 events vs 1,992,886 B / 406,002
  events): the peak heap delta stays **256 B** on both streams — the
  recorder drains each document as its boundary arrives and holds one
  document's records, not the stream.

## Zero-copy decoded string views

The tape stores JSON string spans RAW (escape sequences intact) — the
fastest, zero-copy shape for emitting and comparing keys. Consumers that
want the string's **content** (decoded UTF-8) use `YeptrisStringView`:

```c
#include <yeptris/tape.h>
#include <yeptris/plan.h>

/* tape / columns route: the decoded content of STR record `rec` */
YeptrisStringView v;
if (yeptris_tape_string_view(&tape, rec, &v) == YEPTRIS_OK) {
    /* v.p / v.len are the decoded bytes; v.owned tells the lifetime */
    use(v.p, v.len);
    yeptris_string_view_free(&v); /* no-op when v.owned == 0 */
}
```

`YeptrisStringView`:

- `p` points to the decoded bytes (`NULL` only for the empty string,
  `len == 0`); `len` is the decoded byte length (an embedded NUL is
  content and counted).
- `owned == 0`: **borrowed** — the bytes live in the tape's source
  buffer (or, for the DOM plan leg, the document). Valid until that
  buffer dies; keep it alive, the same contract as every borrowed span.
- `owned == 1`: the raw span carried escapes and had to be decoded into
  a heap buffer owned by the view. Release with
  `yeptris_string_view_free` (it zeroes the view and is safe on borrowed
  and zeroed views, and on NULL).

The common case is `owned == 0`: a JSON string without any escape
sequence is already the decoded UTF-8 the parser validated, so the view
is a pointer+length into the input — no allocation, no copy.

### Tape and columns route

`yeptris_tape_string_view(tape, rec, &view)` reads record `rec` (the
same index the columns use; record 0 is the DOC record) from whichever
storage the tape carries — the interleaved records on the record-primary
routes (the lenient walk, `yeptris_parse_json`'s lazy tape) or the
columns on the strict route. It never calls `yeptris_tape_columns`, so a
record-primary tape pays no column carve. Statuses: `YEPTRIS_OK`,
`YEPTRIS_ERROR_ARG` (NULL handles, out-of-range record, or a record
that is not `YEP_T_STR`), `YEPTRIS_ERROR_MEMORY`.

### Plan route

`yeptris_plan_result_str_view(result, col, entry, &view)` answers the
decoded content for a string-column entry on BOTH legs — the tape leg
(where `str_offs`/`str_lens` are the raw spans and `strs` is NULL) and
the DOM leg (where `strs` is the decoded view array). `entry` is the
flat lane index: the row for a scalar column, `seq_offs[row] + k` for a
list column. Both legs answer the same bytes (the route law: the tape
leg resolves the escapes; the DOM leg answers the document's own decoded
scalar). A null slot answers the empty borrowed view; check the row's
nulls bitmap to tell null from empty.

```c
/* plan over a tape, decoded string entry */
YeptrisStringView v;
if (yeptris_plan_result_str_view(result, col, entry, &v) == YEPTRIS_OK) {
    use(v.p, v.len);
    yeptris_string_view_free(&v);
}
```

### Binding notes (follow-up wrappers)

- Python: hold the input as `bytes`/`memoryview`; when `owned == 0` a
  `memoryview(source)[off:off+len]` is zero-copy (compute `off` from the
  view's pointer and the buffer's base); `owned == 1` materialises a
  `bytes` once. The existing `Tape.bytes` / plan string drain stay the
  raw-span faces; wrapper work tracks this issue's binding follow-ups.
- JavaScript/WASM: the source `Uint8Array` can be sliced zero-copy with
  `subarray(off, off + len)` for borrowed views; wasm memory views can
  be refreshed from the returned pointer+length.
- Rust: borrow the input slice for `owned == 0`; copy for `owned == 1`.
- Ruby: `byteslice` bytes for the borrowed span (byte offsets, never
  character indices — the #1362 law).

### What is not zero-copy

- Escaped JSON strings: decoding must produce bytes that do not exist in
  the source; the view owns that heap allocation (`owned == 1`). The
  unescaped case never allocates.
- `yeptris_plan_result_bytes` (kind `"bytes"`) is result-owned storage by
  contract; `yeptris_pointer_view` (JSON Pointer) already answers the
  same borrowed/owned split for its `STRING` kind.
- The tape route materializes 8 B per input byte of records; it is the
  no-DOM face, not a constant-memory face. For constant-memory JSON
  walking use the pull cursor (`json_events.h`) or `yeptris_visit_json`.
