# Security Policy

yeptris is a parser, emitter and streamer for YAML (with strict-JSON,
JSON5, TOML, CBOR and MessagePack faces): it reads untrusted documents.
Memory safety, linear-time behavior and bounded resource use on hostile
input are part of the product, not an afterthought. The documented limits,
the bounds and their measured evidence live in
[docs/security.md](docs/security.md).

## Supported versions

Security fixes land on the latest release of the current `0.6.x` line and
are shipped in the next patch release. The engine follows the lockstep
runtime rule — binding versions are `{engine-semver}.{binding-patch}` — so
a fix is considered delivered only when the corresponding binding release
carries the fixed engine.

| Version | Supported |
|---|---|
| latest `0.6.x` release | yes |
| any earlier release/tag | no (upgrade to the latest patch) |

## Reporting a vulnerability

**Do not open a public issue for a security report.**

Use GitHub's private vulnerability reporting on this repository:
**Security → Advisories → Report a vulnerability** (direct link:
<https://github.com/leptris/yeptris/security/advisories/new>).

Please include, when available:

- the engine version (or binding version and its pinned engine),
- the input document that triggers the problem,
- the build configuration (sanitizer output, platform, compiler),
- the observed impact (crash, out-of-bounds access, infinite loop,
  excessive memory, code execution, information disclosure).

If you report a bug that affects a binding, include both the binding
version and the engine version it pins; the engine is the shared
implementation and the fix belongs there first.

## What to expect

- **Acknowledgment** within 5 business days.
- **Triage and reproduction** in the private advisory thread. We may
  ask for the exact input and a minimized reproducer.
- **Fix and coordinated disclosure.** The fix lands on a private or
  public branch as circumstances require, is released through the
  normal release workflow, and the advisory is published with credit
  (unless you prefer to remain anonymous).
- **CVE assignment** is requested through the GitHub advisory when the
  issue warrants one.

Please give us a reasonable window to ship a patch before public
disclosure. We will keep you informed of the timeline in the advisory
thread.

## In scope

- The C engine: YAML 1.2 parsing, the strict-JSON / JSON5 / TOML / CBOR /
  MessagePack faces, emission, the event models (push, pull, recorder,
  iterparse, stream iterator), validation and JSON Schema, encoding
  conversion, and the value / Marshal drains.
- The shipped CLI (`yeptris`) and public C API surface.
- The FFI layer and descriptor surface consumed by the language
  bindings (yeptris-ruby, yeptris-py, yeptris-rs, yeptris-ts).
- Resource exhaustion on untrusted input (unbounded recursion,
  allocation amplification, non-linear time, unbounded alias/merge
  expansion, stack overflow) when it is reachable without a
  misconfiguration.
- Charset defects: ill-formed UTF-8 or UTF-16/32, raw NUL or control
  characters, or other non-printable bytes reaching a sink, an emitter
  or a host-language string.

## Out of scope

- Vulnerabilities in third-party dependencies of the language
  bindings, unless the engine's handling of their output is unsafe.
- Builds with sanitizers or assertions disabled by the reporter.
- Reports that require a modified engine binary.
- Denial of service by simply feeding a very large document (the
  engine's memory and time are linear in the input; the caller owns the
  input-size cap — see the recommended limits in docs/security.md), or
  by disabling the documented guards (for example by raising the input
  size past the host's budget).
- Host-language object materialization memory (the Ruby/Python/JS/Rust
  object graph a binding builds from the engine's DOM or value stream)
  beyond the engine's own bounded allocation.

## Hardening in the repository

- **Zero required runtime dependencies**; pure C11, opaque handles,
  stable C ABI.
- **A non-recursive parser state machine** with an explicit indentation
  stack, a depth guard (default 1000, `YEPTRIS_ERROR_DEPTH`) and a
  bounded-parse allocation cap (`YEPTRIS_ERROR_MEMORY`).
- **Anchors and aliases are referenced, never expanded** — O(input)
  nodes and bytes for a billion-laughs document on every face.
- **A strict input charset**: UTF-8 native, UTF-16/32 transcoded from
  their BOM, malformed encodings and non-printable bytes rejected with
  `YEPTRIS_ERROR_ENCODING` on every text face.
- **Sanitizers in CI**: AddressSanitizer with leak detection on Linux
  (`asan.yml`), ThreadSanitizer and UBSan lanes, an MSan nightly, plus
  the macOS `leaks` lane.
- **Fuzzing**: nightly libFuzzer runs over the parser, roundtrip,
  chunked feed, transcode, differential (libyaml), CBOR, MessagePack,
  Marshal, schema-compile and validation harnesses
  (`fuzz-nightly.yml`), with the adversarial resource-bound seeds under
  `test/fuzz/corpus/parse/adv-*.bin`; crash corpora are triaged into
  regression pins.
- **The adversarial suite**: `test/unit/test_adversarial.cpp`,
  `test/security_probe.c` (RSS + linear-time evidence gate) and the
  CLI rows in `scripts/cli-smoke.sh` pin the limits on every ctest run.
- **Conformance suites** (yaml-test-suite, JSON, JSON Schema, TOML)
  run on every change, so hardening fixes cannot regress silently.

## Recognition

We are happy to credit reporters in the published advisory and in the
release notes. Thank you for helping keep document parsing safe.
