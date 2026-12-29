#!/usr/bin/env python3
"""gc-law-gate.py — the binding GC-law CI gate (yeptris issue #1955).

The #279 law (yeptris-ruby): a GC-managed handle (Ruby VALUE, CPython
PyObject*, a JS-side value cache) must never live in unscanned
malloc'd memory the collector cannot see unless that holder is
explicitly annotated as a scanned holder.

Grep-level by design: the gate finds heap allocations that place a
GC-managed handle in plain malloc/calloc/realloc storage and requires
the literal annotation `scanned-holder` in the statement's comment
block (or on the allocation line). Safe mechanisms that already carry
their own collector visibility are not flagged: Ruby TypedData
holders (`TypedData_Make_Struct` with a mark function), stack arrays,
and Ruby objects/hashes/arrays.

Language analogues:
  ruby — VALUE arrays/structs in malloc/calloc/realloc/ALLOC_N.
  py   — PyObject* arrays/structs in malloc/calloc/realloc/PyMem_*.
  ts   — JS handle types in the WASM glue's heap allocations, and
         module-scope JS Map/WeakMap value caches (JS-side analogue).

Usage:
  gc-law-gate.py [--baseline FILE] ROOT...
  gc-law-gate.py --selftest

ROOT is a binding checkout (yeptris-ruby / yeptris-py / yeptris-ts);
the language is auto-detected. Exit 0 when clean (or every finding is
in the baseline), 1 on a new violation, 2 on usage errors.
"""

import os
import re
import sys
import tempfile

ANNOTATION = "scanned-holder"

ALLOC_RE = re.compile(
    r"\b(malloc|calloc|realloc|ruby_xmalloc|ruby_xcalloc|ruby_xrealloc"
    r"|ALLOC_N|ALLOC|PyMem_Malloc|PyMem_Calloc|PyMem_Realloc|PyObject_Malloc)\b"
)
RUBY_VALUE_STRUCT_RE = re.compile(
    r"typedef\s+struct(?:\s+\w+)?\s*\{(.*?)\}\s*(\w+)\s*;", re.DOTALL
)
RUBY_VALUE_MEMBER_RE = re.compile(r"\bVALUE\b\s+\w+")
PY_STRUCT_RE = RUBY_VALUE_STRUCT_RE
PY_MEMBER_RE = re.compile(r"\bPyObject\s*\*+\s*\w+")
TS_HANDLE_RE = re.compile(r"\b(napi_value|JSValue|emscripten::val|v8::\w+|JS::Value)\b")
TS_HANDLE_MEMBER_RE = re.compile(
    r"\b(napi_value|JSValue|emscripten::val|v8::\w+|JS::Value)\b\s*\*?\s*\w+"
)
JS_MAP_RE = re.compile(r"\b(?:const|let|var)\s+\w+\s*=\s*new\s+(?:Weak)?Map\s*\(")


def strip_comments(text):
    """Remove C/C++ comments, preserving line count."""
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.DOTALL)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def annotation_near(lines, idx, window=4):
    """True when the annotation sits on the line or its preceding block."""
    lo = max(0, idx - window)
    hi = min(len(lines), idx + window + 1)
    return any(ANNOTATION in lines[i] for i in range(lo, hi))


def logical_statement(lines, idx, max_lines=6):
    """Join the statement starting at idx (up to the terminating ';')."""
    out = []
    depth = 0
    for j in range(idx, min(len(lines), idx + max_lines)):
        piece = lines[j]
        out.append(piece)
        depth += piece.count("(") - piece.count(")")
        if ";" in piece and depth <= 0:
            break
    return " ".join(out)


def collect_handle_types(text, member_re):
    types = set()
    for m in RUBY_VALUE_STRUCT_RE.finditer(text):
        if member_re.search(m.group(1)):
            types.add(m.group(2))
    return types


def scan_c_file(path, rel, repo, handle_member_re, handle_token_re, findings):
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        raw = f.read()
    if handle_token_re is None and "VALUE" not in raw and "PyObject" not in raw and not any(
        t in raw for t in ("napi_value", "JSValue", "emscripten::val", "v8::", "JS::Value")
    ):
        return
    lines = raw.splitlines()
    stripped_lines = strip_comments(raw).splitlines()
    if handle_token_re is None:
        handle_token_re = re.compile(r"\bVALUE\b")
    handle_types = collect_handle_types(strip_comments(raw), handle_member_re)
    type_alt = "|".join(sorted(re.escape(t) for t in handle_types))
    cast_re = None
    if type_alt:
        cast_re = re.compile(r"\(\s*(?:const\s+)?(?:" + type_alt + r")\s*\*\s*\)")
    sizeof_re = None
    if type_alt:
        sizeof_re = re.compile(r"sizeof\s*\(\s*(?:" + type_alt + r")\s*\)")

    for i, sline in enumerate(stripped_lines):
        if not ALLOC_RE.search(sline):
            continue
        stmt = strip_comments(logical_statement(lines, i, max_lines=8))
        if not ALLOC_RE.search(stmt):
            continue
        dangerous = bool(handle_token_re.search(stmt))
        if not dangerous and cast_re is not None and cast_re.search(stmt):
            dangerous = True
        if not dangerous and sizeof_re is not None and sizeof_re.search(stmt):
            dangerous = True
        if not dangerous and handle_types:
            # a heap allocation assigned into a handle-typed variable
            decl = re.search(r"\b([A-Za-z_]\w*)\s*\*\s*\w+\s*=", stmt)
            if decl and decl.group(1) in handle_types:
                dangerous = True
        if not dangerous:
            continue
        if annotation_near(lines, i):
            continue
        findings.append(
            (repo, rel, i + 1, " ".join(lines[i].strip().split())[:160])
        )


def scan_js_file(path, rel, repo, findings):
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines()
    for i, line in enumerate(lines):
        if not JS_MAP_RE.search(line):
            continue
        if annotation_near(lines, i, window=3):
            continue
        findings.append((repo, rel, i + 1, " ".join(line.strip().split())[:160]))


def detect_lang(root):
    if os.path.isdir(os.path.join(root, "ext", "yeptris_native")):
        return "ruby"
    if os.path.isfile(os.path.join(root, "ext", "yeptris_native.c")):
        return "py"
    if os.path.isfile(os.path.join(root, "src", "yeptris_wasm.c")) or os.path.isfile(
        os.path.join(root, "src", "index.js")
    ):
        return "ts"
    # fall back on source inspection
    for dirpath, _, names in os.walk(root):
        for n in names:
            if n.endswith(".c") or n.endswith(".h"):
                p = os.path.join(dirpath, n)
                try:
                    t = open(p, "r", encoding="utf-8", errors="replace").read()
                except OSError:
                    continue
                if "ruby.h" in t:
                    return "ruby"
                if "Python.h" in t:
                    return "py"
    return None


def scan_root(root, lang=None):
    repo = os.path.basename(os.path.normpath(root))
    findings = []
    lang = lang or detect_lang(root)
    if lang is None:
        raise SystemExit("gc-law-gate: cannot detect the language of %s" % root)
    if lang == "ruby":
        base = os.path.join(root, "ext")
        value_re = re.compile(r"\bVALUE\b")
        for dirpath, _, names in os.walk(base):
            for n in sorted(names):
                if not (n.endswith(".c") or n.endswith(".h")):
                    continue
                p = os.path.join(dirpath, n)
                rel = os.path.relpath(p, root).replace(os.sep, "/")
                scan_c_file(p, rel, repo, RUBY_VALUE_MEMBER_RE, value_re, findings)
    elif lang == "py":
        base = os.path.join(root, "ext")
        if not os.path.isdir(base):
            base = root
        py_re = re.compile(r"\bPyObject\b")
        for dirpath, _, names in os.walk(base):
            for n in sorted(names):
                if not (n.endswith(".c") or n.endswith(".h")):
                    continue
                p = os.path.join(dirpath, n)
                rel = os.path.relpath(p, root).replace(os.sep, "/")
                scan_c_file(p, rel, repo, PY_MEMBER_RE, py_re, findings)
    elif lang == "ts":
        base = os.path.join(root, "src")
        for dirpath, _, names in os.walk(base):
            for n in sorted(names):
                p = os.path.join(dirpath, n)
                rel = os.path.relpath(p, root).replace(os.sep, "/")
                if n.endswith(".c") or n.endswith(".h"):
                    scan_c_file(p, rel, repo, TS_HANDLE_MEMBER_RE, TS_HANDLE_RE, findings)
                elif n.endswith((".js", ".mjs", ".ts")) and not n.endswith(".d.ts"):
                    scan_js_file(p, rel, repo, findings)
    else:
        raise SystemExit("gc-law-gate: unknown language %s" % lang)
    return lang, findings


def key_of(repo, rel, norm):
    return "%s|%s|%s" % (repo, rel, norm)


def read_baseline(path):
    entries = set()
    if not path:
        return entries
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            entries.add(line)
    return entries


def run_roots(roots, baseline_path=None, print_summary=True):
    baseline = read_baseline(baseline_path)
    used = set()
    total_new = 0
    total_known = 0
    for root in roots:
        lang, findings = scan_root(root)
        if print_summary:
            print("gc-law-gate: %s (%s): %d candidate site(s)" % (root, lang, len(findings)))
        for repo, rel, lineno, norm in findings:
            k = key_of(repo, rel, norm)
            if k in baseline:
                used.add(k)
                total_known += 1
                if print_summary:
                    print("  ok (baselined): %s:%d %s" % (os.path.join(root, rel), lineno, norm))
            else:
                total_new += 1
                print(
                    "gc-law-gate: VIOLATION %s:%d (unannotated heap GC handle; add `%s`): %s"
                    % (os.path.join(root, rel), lineno, ANNOTATION, norm),
                    file=sys.stderr,
                )
    if baseline:
        stale = sorted(baseline - used)
        for s in stale:
            print("gc-law-gate: note: stale baseline entry: %s" % s, file=sys.stderr)
    if print_summary:
        print(
            "gc-law-gate: %d new violation(s), %d baselined site(s)"
            % (total_new, total_known)
        )
    return total_new


def selftest():
    tmp = tempfile.mkdtemp(prefix="gc-law-selftest-")
    ok = True

    def make_root(name, files):
        root = os.path.join(tmp, name)
        for rel, body in files.items():
            p = os.path.join(root, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "w", encoding="utf-8") as f:
                f.write(body)
        return root

    ruby_bad = make_root(
        "ruby-bad",
        {
            "ext/yeptris_native/bad.c": (
                "#include <ruby.h>\n"
                "typedef struct {\n  VALUE val;\n} holder;\n"
                "static holder* make(void) { return (holder*)malloc(sizeof(holder)); }\n"
                "static VALUE* arr(long n) { return (VALUE*)calloc((size_t)n, sizeof(VALUE)); }\n"
            )
        },
    )
    ruby_good = make_root(
        "ruby-good",
        {
            "ext/yeptris_native/good.c": (
                "#include <ruby.h>\n"
                "typedef struct {\n  VALUE val;\n} holder;\n"
                "/* GC: scanned-holder — pinned by the mark function */\n"
                "static holder* make(void) { return (holder*)malloc(sizeof(holder)); }\n"
                "static VALUE* arr(long n) {\n"
                "  /* GC: scanned-holder */\n"
                "  return ALLOC_N(VALUE, (size_t)n);\n"
                "}\n"
            )
        },
    )
    py_bad = make_root(
        "py-bad",
        {
            "ext/yeptris_native.c": (
                "#include <Python.h>\n"
                "typedef struct {\n  PyObject* key;\n} kcent;\n"
                "static kcent* mk(void) { return (kcent*)calloc(1, sizeof(kcent)); }\n"
                "static PyObject** arr(long n) { return (PyObject**)malloc(n * sizeof(PyObject*)); }\n"
            )
        },
    )
    py_good = make_root(
        "py-good",
        {
            "ext/yeptris_native.c": (
                "#include <Python.h>\n"
                "typedef struct {\n  PyObject* key;\n} kcent;\n"
                "/* GC: scanned-holder — the kcent is INCREF'd by the cache */\n"
                "static kcent* mk(void) { return (kcent*)calloc(1, sizeof(kcent)); }\n"
            )
        },
    )
    ts_bad = make_root(
        "ts-bad",
        {
            "src/yeptris_wasm.c": "int wasm_glue(void) { return 0; }\n",
            "src/index.js": "const cache = new Map();\n",
        },
    )
    ts_good = make_root(
        "ts-good",
        {
            "src/yeptris_wasm.c": "int wasm_glue(void) { return 0; }\n",
            "src/index.js": "// GC: scanned-holder — WeakMap lets entries die with the key\nconst cache = new WeakMap();\n",
        },
    )

    checks = [
        ("ruby seeded violation fails", ruby_bad, 2),
        ("ruby annotated holder passes", ruby_good, 0),
        ("py seeded violation fails", py_bad, 2),
        ("py annotated holder passes", py_good, 0),
        ("ts seeded violation fails", ts_bad, 1),
        ("ts annotated holder passes", ts_good, 0),
    ]
    for label, root, want in checks:
        lang, findings = scan_root(root)
        got = len(findings)
        status = "ok" if got == want else "FAIL"
        print("selftest: %s: %s (%d finding(s), want %d)" % (label, status, got, want))
        if got != want:
            ok = False
            for f in findings:
                print("    %s:%d %s" % (f[1], f[2], f[3]))
    if not ok:
        print("gc-law-gate selftest: FAILED", file=sys.stderr)
        return 1
    print("gc-law-gate selftest: OK")
    return 0


def main(argv):
    if "--selftest" in argv:
        return selftest()
    baseline = None
    roots = []
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--baseline":
            i += 1
            if i >= len(argv):
                print("gc-law-gate: --baseline needs a file", file=sys.stderr)
                return 2
            baseline = argv[i]
        elif a.startswith("-"):
            print("gc-law-gate: unknown option %s" % a, file=sys.stderr)
            return 2
        else:
            roots.append(a)
        i += 1
    if not roots:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    return 1 if run_roots(roots, baseline) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
