# The binding GC-law gate (#1955)

The #279 law (yeptris-ruby): **a GC-managed handle must never be stored
in unscanned malloc'd memory the collector cannot see.**

- Ruby: `VALUE` arrays/structs allocated with `malloc`/`calloc`/
  `realloc`/`ALLOC_N` are invisible to MRI's GC; a mid-parse collection
  can recycle those slots (the arm64-darwin SIGSEGV whose fault address
  was document text). Scanned holders are the machine stack or a
  `TypedData` object with a mark function; a GC-paused window is the
  documented alternative (the CBOR dump walk).
- Python: the analogue is a `PyObject*`/`PyObject**` heap holder whose
  references the interpreter's refcount/GC cannot see.
- TS/WASM: the glue holds no JS handles in the wasm heap; the JS-side
  analogue is a module-scope `Map`/`WeakMap` value cache that pins
  per-parse values (use `WeakMap`, or annotate).

## The gate

`scripts/gc-law-gate.py` is a grep-level scanner:

```sh
python3 scripts/gc-law-gate.py --selftest            # seeded violations must fail
python3 scripts/gc-law-gate.py --baseline scripts/gc-law-baseline.txt DIR...
```

It collects struct types carrying a handle member (`VALUE`, `PyObject*`,
`napi_value`/`JSValue`/`emscripten::val`), flags every heap allocation
of such a type or a raw handle array, and requires the literal
annotation `scanned-holder` in the statement's comment block (or on
the line). Ruby `TypedData_Make_Struct` holders are not flagged (the
mark function is the scanned-holder mechanism). Module-scope
`new Map()`/`new WeakMap()` in the TS JS sources are flagged unless
annotated.

`scripts/gc-law-baseline.txt` is the ratchet for the five existing
reviewed sites in yeptris-ruby whose safety is documented in the
source (the `jspill` TypedData holder; the GC-paused CBOR dump's
`seen`/`recs` tables): new unannotated sites fail, baseline entries
warn when stale.

`.github/workflows/gc-law.yml` runs the selftest and gates the three
binding checkouts (`leptris/yeptris-ruby`, `yeptris-py`, `yeptris-ts`).
The binding repos can invoke the same script from their own CI; the
binding-side src annotations for the five baseline entries ride
separate binding PRs.
