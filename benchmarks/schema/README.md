# benchmarks/schema — the JSON Schema 2020-12 validation referee

Issue #2021. Measures `yeptris_schema_validate` (and its document /
streaming twins) against the two field references on the same
fixtures and the official JSON-Schema-Test-Suite draft2020-12 corpus.

## What runs

| driver | what | build |
| ------ | ---- | ----- |
| `bench_schema` (C++) | yeptris: `yeptris_schema_compile` once, then the `parse_ns` / `validate_ns` (document face) / `e2e_ns` (bytes → verdict) lanes + `suite` mode | CMake: `cmake --build build --target bench_schema` |
| `refs/rs` (Rust) | `jsonschema` crate 0.67 (`default-features = false`), draft 2020-12 | `cd benchmarks/schema/refs/rs && CARGO_TARGET_DIR=/tmp/eng-schema-rs-target cargo build --release --offline` |
| `refs/js` (Node/Bun) | `ajv` 8.20 (`ajv/dist/2020.js`, `strict: false`) | `cd benchmarks/schema/refs/js && bun install --offline` |

All three share the CLI contract and the output keys:

```
<driver> validate <schema.json> <instance.json> [passes=7] [budget_ms=20]
<driver> suite <draft2020-12-tests-dir> [passes=7] [budget_ms=20]

driver=<name> mode=validate fixture=<dir> instance=<file> schema_bytes=<n> instance_bytes=<n>
              verdict=<valid|invalid> compile_ns=<n> parse_ns=<n> validate_ns=<n> e2e_ns=<n>
              ops=<n> passes=<n>
driver=<name> mode=suite suite=<dir> cases=<n> groups=<n> mismatches=<n>
              compile_ns=<n> validate_ns=<n> e2e_ns=<n> passes=<n>
```

Clock: process CPU time (`CLOCK_PROCESS_CPUTIME_ID` / `getrusage` /
`process.cpuUsage`) — the neutral-harness instrument, so descheduling
on a contended shared box is excluded. A measurement is `passes`
passes of a fixed CPU-time budget; a pass carries its mean per op; the
reported number is the median of the passes.

Lanes (validate mode):
- `compile_ns` — schema bytes → compiled validator (fresh every op; ajv
  is fed a fresh `JSON.parse` of the schema so its object-identity
  compile cache does not turn the lane into a cache hit).
- `parse_ns` — instance bytes → parsed value (yeptris: the byte face's
  own instance parse — strict JSON through `yeptris_parse_json`'s tape
  route, anything else the eager core12 YAML parse; Rust:
  `serde_json::from_str`; JS: `JSON.parse`).
- `validate_ns` — the compiled validator over an already-parsed value
  (yeptris: `yeptris_schema_validate_document` + report free; Rust:
  `Validator::is_valid`; JS: `validate(obj)`).
- `e2e_ns` — bytes → verdict (parse + validate + release).

## Fixtures

`fixtures/<name>/{schema.json,instance.json,invalid.json}` — static,
deterministic, JSON Schema 2020-12 `$defs`/`$ref` schemas spanning the
structured-output / agent-tool shapes the issue names:

| fixture | schema | instance | shape |
| ------- | ------ | -------- | ----- |
| `tool-call` | 942 B | 143 B | flat tool-call arguments (enum, pattern, bounds, additionalProperties:false) |
| `structured` | 4.3 KB | 11.5 KB | order envelope: `$defs`/`$ref`, 60 line items, `prefixItems`, `uniqueItems`, `oneOf`, `anyOf`, `allOf`, `not`, `dependentRequired` |
| `catalog` | 5.0 KB | 419 KB | 250-service registry: nested `$defs`/`$ref` chains, arrays of objects, enums, patterns |

## Running the comparison

```bash
scripts/bench-schema.py --pairs 5 --passes 5 --budget-ms 20 --suite
scripts/bench-schema.py --base-bin /tmp/eng-schema-base/bench_schema --pairs 7   # the perf-cut A/B
```

`--base-bin` interleaves the same harness compiled against the base
commit (built with `-DYEP_BENCH_BASE_NO_INSTANCE_FACES`, the switch for
the pre-#2021 library): per-pair speedup = base_ns / new_ns, the median
with the min/max band. `--suite` runs the draft2020-12 corpus (present
after `scripts/fetch-corpora.sh`).
