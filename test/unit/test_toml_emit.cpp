// test_toml_emit.cpp — TOML 1.0.0 emit face (#1997). Pins the emit ledger
// in yeptris/toml.h: the table layout ([table], [[array-of-tables]],
// inline tables inside arrays), key spelling (bare, quoted, dotted header
// paths), every scalar spelling class (strings with escaping/literal/
// multiline choices, integers incl. hex/octal/binary DOM text, floats
// incl. inf/nan, booleans, the four date/time kinds), insertion order,
// the error statuses (UNSUPPORTED for null, aliases, non-scalar keys,
// duplicate keys, invalid UTF-8, out-of-range integers, malformed toml
// date-times; ARG for NULL arguments), the round-trip law
// parse(emit(parse(x))) deep-equals parse(x), and the emit idempotence
// law emit(parse(emit(parse(x)))) == emit(parse(x)).
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/toml.h>

#include "doc.h"
#include "dom/dom.h"

namespace {

struct Emitted {
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    std::string text;
    bool clean = false; // failure: *out NULL, *out_len 0; success: NUL-terminated
};

Emitted emit_doc(YeptrisDocument doc) {
    static char sentinel = 'x';
    Emitted e;
    char* out = &sentinel;
    size_t len = 7;
    e.st = yeptris_toml_emit(doc, &out, &len);
    if (e.st == YEPTRIS_OK) {
        e.clean = out != nullptr && out[len] == '\0';
        if (out != nullptr && out != &sentinel) {
            e.text.assign(out, len);
        }
    } else {
        e.clean = out == nullptr && len == 0;
    }
    if (out != nullptr && out != &sentinel) {
        free(out);
    }
    return e;
}

// TOML source -> parse -> emit text; fails the test on either error.
std::string toml_to_toml(const std::string& src) {
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument doc = yeptris_toml_parse(src.data(), src.size(), 0, &st);
    EXPECT_EQ(st, YEPTRIS_OK) << src;
    if (doc == nullptr) {
        return "<parse failed>";
    }
    Emitted e = emit_doc(doc);
    yeptris_document_free(doc);
    EXPECT_EQ(e.st, YEPTRIS_OK) << src;
    EXPECT_TRUE(e.clean);
    return e.text;
}

std::string yaml_to_toml(const std::string& src, YeptrisSchema schema) {
    YeptrisParseOptions opts = {};
    opts.schema = schema;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_ex(src.data(), src.size(), &opts, &st);
    EXPECT_EQ(st, YEPTRIS_OK) << src;
    if (doc == nullptr) {
        return "<parse failed>";
    }
    Emitted e = emit_doc(doc);
    yeptris_document_free(doc);
    EXPECT_EQ(e.st, YEPTRIS_OK) << src << " -> " << e.text;
    EXPECT_TRUE(e.clean);
    return e.text;
}

std::string yaml_to_toml(const std::string& src) {
    return yaml_to_toml(src, YEPTRIS_SCHEMA_12_CORE);
}

void expect_yaml_unsupported(const std::string& src, YeptrisSchema schema) {
    YeptrisParseOptions opts = {};
    opts.schema = schema;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_ex(src.data(), src.size(), &opts, &st);
    ASSERT_EQ(st, YEPTRIS_OK) << src;
    ASSERT_NE(doc, nullptr) << src;
    Emitted e = emit_doc(doc);
    yeptris_document_free(doc);
    EXPECT_EQ(e.st, YEPTRIS_ERROR_UNSUPPORTED) << src << " -> " << e.text;
    EXPECT_TRUE(e.clean) << src;
}

// Emits, re-parses the emitted text, and returns the re-parsed value of
// key "a" (a scalar) — proves the spelling survives the round trip.
std::string roundtrip_value(const std::string& src) {
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument doc = yeptris_toml_parse(src.data(), src.size(), 0, &st);
    EXPECT_EQ(st, YEPTRIS_OK) << src;
    if (doc == nullptr) {
        return "";
    }
    Emitted e = emit_doc(doc);
    yeptris_document_free(doc);
    EXPECT_EQ(e.st, YEPTRIS_OK) << src;
    EXPECT_TRUE(e.clean);
    YeptrisStatus st2 = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument doc2 = yeptris_toml_parse(e.text.data(), e.text.size(), 0, &st2);
    EXPECT_EQ(st2, YEPTRIS_OK) << src << " emitted: " << e.text;
    std::string v;
    if (doc2 != nullptr) {
        YeptrisNode root = yeptris_document_root(doc2, 0);
        YeptrisNode a = yeptris_node_map_get(root, "a", 1);
        if (a != nullptr) {
            size_t len = 0;
            const char* p = yeptris_node_value(a, &len);
            v.assign(p != nullptr ? p : "", len);
        }
    }
    yeptris_document_free(doc2);
    return v;
}

// parse(emit(parse(x))) must parse cleanly and emit byte-identically.
void expect_roundtrip(const std::string& src) {
    std::string e1 = toml_to_toml(src);
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument doc = yeptris_toml_parse(e1.data(), e1.size(), 0, &st);
    EXPECT_EQ(st, YEPTRIS_OK) << src << " emitted: " << e1;
    if (doc != nullptr) {
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_OK) << src;
        EXPECT_EQ(e.text, e1) << "emit idempotence: " << src;
        yeptris_document_free(doc);
    }
}

// Internal-DOM handles for the safeguards no public builder can produce.
yep_dom* dom_of(YeptrisDocument doc) {
    return yep_doc_dom((yeptris_document*)doc);
}

uint32_t first_key_id(YeptrisDocument doc) {
    yep_dom* d = dom_of(doc);
    return d->nodes[d->docs[0]].first_child;
}

uint32_t first_val_id(YeptrisDocument doc) {
    yep_dom* d = dom_of(doc);
    uint32_t k = first_key_id(doc);
    return d->nodes[k].next_sibling;
}

// ---- layout ----------------------------------------------------------

TEST(TomlEmit, LayoutKeyValuesAndTables) {
    EXPECT_EQ(toml_to_toml("a = 1\nb = 2\n"), "a = 1\nb = 2\n");
    // insertion order: the DOM order is kept, never sorted
    EXPECT_EQ(toml_to_toml("b = 1\na = 2\n"), "b = 1\na = 2\n");
    EXPECT_EQ(toml_to_toml("[t]\nb = 2\na = 1\n"), "[t]\nb = 2\na = 1\n");
    // a table header follows the parent's key/value lines, blank-line separated
    EXPECT_EQ(toml_to_toml("z = 0\n[t]\nx = 1\n"), "z = 0\n\n[t]\nx = 1\n");
    EXPECT_EQ(toml_to_toml("[a]\nx = 1\n[a.b]\ny = 2\n"), "[a]\nx = 1\n\n[a.b]\ny = 2\n");
    // nested tables emit their own header even when empty
    EXPECT_EQ(toml_to_toml("a = { b = 1 }\n"), "[a]\nb = 1\n");
    EXPECT_EQ(toml_to_toml("a = { b = { c = 1 }, d = 2 }\n"), "[a]\nd = 2\n\n[a.b]\nc = 1\n");
    EXPECT_EQ(toml_to_toml("[a]\n"), "[a]\n");
    EXPECT_EQ(toml_to_toml("[a.b]\nx = 1\n"), "[a]\n\n[a.b]\nx = 1\n");
    // an empty document emits zero bytes
    EXPECT_EQ(toml_to_toml(""), "");
    EXPECT_EQ(toml_to_toml("# only a comment\n"), "");
    expect_roundtrip("");
    expect_roundtrip("[a.b]\n\n[c]\nd = [1, 2]\n");
}

TEST(TomlEmit, LayoutArraysAndArraysOfTables) {
    EXPECT_EQ(toml_to_toml("a = []\n"), "a = []\n");
    EXPECT_EQ(toml_to_toml("a = [1, 2, 3]\n"), "a = [1, 2, 3]\n");
    EXPECT_EQ(toml_to_toml("a = [[1, 2], [3]]\n"), "a = [[1, 2], [3]]\n");
    EXPECT_EQ(toml_to_toml("a = [\"x, y\", true, 1979-05-27]\n"),
              "a = [\"x, y\", true, 1979-05-27]\n");
    // a non-empty sequence of mappings becomes [[array-of-tables]]
    EXPECT_EQ(toml_to_toml("a = [{ x = 1 }, { y = 2 }]\n"), "[[a]]\nx = 1\n\n[[a]]\ny = 2\n");
    EXPECT_EQ(toml_to_toml("[[p]]\nx = 1\n[[p]]\nx = 2\n"), "[[p]]\nx = 1\n\n[[p]]\nx = 2\n");
    EXPECT_EQ(toml_to_toml("a = [{}]\n"), "[[a]]\n");
    // nested arrays of tables keep their absolute paths
    EXPECT_EQ(toml_to_toml("[[a]]\n[[a.b]]\nx = 1\n"), "[[a]]\n\n[[a.b]]\nx = 1\n");
    EXPECT_EQ(toml_to_toml("[[albums]]\nname = \"x\"\n[[albums.songs]]\nname = \"y\"\n"),
              "[[albums]]\nname = \"x\"\n\n[[albums.songs]]\nname = \"y\"\n");
    // a mixed array stays inline, mappings inside it are inline tables
    EXPECT_EQ(toml_to_toml("a = [{ x = 1 }, \"b\", 2]\n"), "a = [{ x = 1 }, \"b\", 2]\n");
    EXPECT_EQ(toml_to_toml("a = [{ b = { c = 1 } }, 2]\n"), "a = [{ b = { c = 1 } }, 2]\n");
    expect_roundtrip("a = [{ x = 1 }, { y = 2 }]\n");
    expect_roundtrip("[[a]]\n[[a.b]]\n[[a.b.c]]\nd = \"v\"\n[[a.b]]\nd = \"w\"\n[[a]]\n");
    expect_roundtrip("arr = [ { a.b = [{ c.d = 1 }] } ]\n");
    expect_roundtrip("t = { arr_tbl = [ { one = 1 } ], tbl = { one = 1 } }\n");
}

// ---- keys ------------------------------------------------------------

TEST(TomlEmit, Keys) {
    EXPECT_EQ(toml_to_toml("bare-key_1 = 1\n"), "bare-key_1 = 1\n");
    EXPECT_EQ(toml_to_toml("\"a b\" = 1\n'x.y' = 2\n"), "\"a b\" = 1\n\"x.y\" = 2\n");
    EXPECT_EQ(toml_to_toml("\"\" = 3\n"), "\"\" = 3\n");
    EXPECT_EQ(toml_to_toml("[a.\"b.c\".d]\nx = 1\n"),
              "[a]\n\n[a.\"b.c\"]\n\n[a.\"b.c\".d]\nx = 1\n");
    EXPECT_EQ(toml_to_toml("[j.\"ʞ\".'l']\nx = 1\n"), "[j]\n\n[j.\"ʞ\"]\n\n[j.\"ʞ\".l]\nx = 1\n");
    EXPECT_EQ(toml_to_toml("[\"\"]\nx = 1\n"), "[\"\"]\nx = 1\n");
    // dotted keys in the source become a subtable header
    EXPECT_EQ(toml_to_toml("a.b.c = 1\n"), "[a]\n\n[a.b]\nc = 1\n");
    // a key holding a newline is spelled with the escape
    EXPECT_EQ(yaml_to_toml("\"a\\nb\": 1\n"), "\"a\\nb\" = 1\n");
    expect_roundtrip("[fruit]\napple.color = \"red\"\n[[fruit.apple.seeds]]\nsize = 2\n");
    expect_roundtrip("[\"a.b\".'d.e']\nkey = 1\n");
}

// ---- strings ---------------------------------------------------------

TEST(TomlEmit, StringsBasicAndEscapes) {
    EXPECT_EQ(toml_to_toml("a = \"hello\"\n"), "a = \"hello\"\n");
    EXPECT_EQ(toml_to_toml("a = \"he said \\\"hi\\\"\"\n"), "a = \"he said \\\"hi\\\"\"\n");
    EXPECT_EQ(toml_to_toml("a = \"tab\\there\"\n"), "a = \"tab\\there\"\n");
    EXPECT_EQ(toml_to_toml("a = \"q\\\" b\\\\ t\\t r\\r f\\f b\\b\"\n"),
              "a = \"q\\\" b\\\\ t\\t r\\r f\\f b\\b\"\n");
    // a decoded newline with a backslash chooses the multiline literal form
    EXPECT_EQ(toml_to_toml("a = \"q\\\" b\\\\ s\\n t\"\n"), "a = '''\nq\" b\\ s\n t'''\n");
    EXPECT_EQ(roundtrip_value("a = \"q\\\" b\\\\ s\\n t\"\n"), "q\" b\\ s\n t");
    // a decoded newline without a backslash chooses the multiline basic form
    EXPECT_EQ(toml_to_toml("a = \"q\\\" s\\n t\"\n"), "a = \"\"\"\nq\" s\n t\"\"\"\n");
    EXPECT_EQ(toml_to_toml("a = \"\\u0000 \\u0001 \\u007F\"\n"),
              "a = \"\\u0000 \\u0001 \\u007F\"\n");
    EXPECT_EQ(toml_to_toml("a = \"h\xc3\xa9llo \xe6\x97\xa5\xe6\x9c\xac\"\n"),
              "a = \"h\xc3\xa9llo \xe6\x97\xa5\xe6\x9c\xac\"\n");
    EXPECT_EQ(toml_to_toml("a = \"\"\n"), "a = \"\"\n");

    // the literal form is chosen when it avoids escaping a backslash
    EXPECT_EQ(toml_to_toml("a = \"C:\\\\Users\\\\x\"\n"), "a = 'C:\\Users\\x'\n");
    EXPECT_EQ(roundtrip_value("a = 'C:\\Users\\nodejs\\templates'\n"),
              "C:\\Users\\nodejs\\templates");
    // a single quote in the text forces the basic form
    EXPECT_EQ(toml_to_toml("a = \"it's a \\\\ path\"\n"), "a = \"it's a \\\\ path\"\n");
    // a lone backslash at the end
    EXPECT_EQ(toml_to_toml("a = \"end\\\\\"\n"), "a = 'end\\'\n");
    EXPECT_EQ(roundtrip_value("a = \"end\\\\\"\n"), "end\\");
    expect_roundtrip("a = \"q\\\" b\\\\ s\\n t\\t r\\r f\\f b\\b\"\n");
}

TEST(TomlEmit, StringsMultiline) {
    // a newline chooses the multiline basic form
    EXPECT_EQ(toml_to_toml("a = \"line1\\nline2\"\n"), "a = \"\"\"\nline1\nline2\"\"\"\n");
    EXPECT_EQ(toml_to_toml("a = \"\"\"\nline1\nline2\"\"\"\n"), "a = \"\"\"\nline1\nline2\"\"\"\n");
    // a leading newline survives the opening fence
    EXPECT_EQ(roundtrip_value("a = \"\"\"\n\nline\"\"\"\n"), "\nline");
    // a backslash + newline chooses the multiline literal form
    EXPECT_EQ(toml_to_toml("a = \"\"\"\nline1\nC:\\\\x\"\"\"\n"), "a = '''\nline1\nC:\\x'''\n");
    EXPECT_EQ(roundtrip_value("a = '''\nC:\\Users\nline2'''\n"), "C:\\Users\nline2");
    // a run of three quotes inside is escaped; one or two pass through
    EXPECT_EQ(toml_to_toml("a = \"\"\"\nx\\\"\\\"\\\"y\n\"\"\"\n"),
              "a = \"\"\"\nx\\\"\\\"\\\"y\n\"\"\"\n");
    EXPECT_EQ(roundtrip_value("a = \"\"\"\nx\\\"\\\"\\\"y\n\"\"\"\n"), "x\"\"\"y\n");
    EXPECT_EQ(toml_to_toml("a = \"\"\"\nend\n\"\"\"\"\"\n"), "a = \"\"\"\nend\n\"\"\"\"\"\n");
    EXPECT_EQ(roundtrip_value("a = \"\"\"\nend\n\"\"\"\"\"\n"), "end\n\"\"");
    // quotes inside a string without a newline stay single-line
    EXPECT_EQ(toml_to_toml("a = \"x\\\"\\\"\\\"y\"\n"), "a = \"x\\\"\\\"\\\"y\"\n");
    // a CR is escaped in the multiline form
    EXPECT_EQ(roundtrip_value("a = \"x\\ry\"\n"), "x\ry");
    EXPECT_EQ(roundtrip_value("a = \"\"\"\nx\\ry\n\"\"\"\n"), "x\ry\n");
    expect_roundtrip("a = \"\"\"\nline1\nline2\"\"\"\n");
    expect_roundtrip("a = \"\"\"\n\"\"\"\n");
}

// ---- integers --------------------------------------------------------

TEST(TomlEmit, Integers) {
    EXPECT_EQ(toml_to_toml("a = 42\n"), "a = 42\n");
    EXPECT_EQ(toml_to_toml("a = +17\n"), "a = 17\n");
    EXPECT_EQ(toml_to_toml("a = -0\n"), "a = 0\n");
    EXPECT_EQ(toml_to_toml("a = -17\n"), "a = -17\n");
    EXPECT_EQ(toml_to_toml("a = 9_223_372_036_854_775_807\n"), "a = 9223372036854775807\n");
    EXPECT_EQ(toml_to_toml("a = -9_223_372_036_854_775_808\n"), "a = -9223372036854775808\n");
    // the parse face normalizes hex/octal/binary to canonical decimal
    EXPECT_EQ(toml_to_toml("a = 0xDEADBEEF\n"), "a = 3735928559\n");
    EXPECT_EQ(toml_to_toml("a = 0xdead_beef\n"), "a = 3735928559\n");
    EXPECT_EQ(toml_to_toml("a = 0o755\n"), "a = 493\n");
    EXPECT_EQ(toml_to_toml("a = 0b1101\n"), "a = 13\n");
    // a YAML-origin hex/octal/binary text (already a TOML literal) stays
    EXPECT_EQ(yaml_to_toml("a: 0x1F\n"), "a = 0x1F\n");
    EXPECT_EQ(yaml_to_toml("a: 0o755\n"), "a = 0o755\n");
    EXPECT_EQ(yaml_to_toml("a: 0b101\n", YEPTRIS_SCHEMA_11_COMPAT), "a = 0b101\n");
    // non-canonical decimal text is re-spelled in decimal
    EXPECT_EQ(yaml_to_toml("a: 007\n"), "a = 7\n");
    // 1_000 is already a valid TOML integer literal: written verbatim
    EXPECT_EQ(yaml_to_toml("a: 1_000\n", YEPTRIS_SCHEMA_11_COMPAT), "a = 1_000\n");
    // out of TOML's 64-bit signed range: UNSUPPORTED
    expect_yaml_unsupported("a: 9223372036854775808\n", YEPTRIS_SCHEMA_12_CORE);
    expect_yaml_unsupported("a: -9223372036854775809\n", YEPTRIS_SCHEMA_12_CORE);
    expect_yaml_unsupported("a: 99999999999999999999\n", YEPTRIS_SCHEMA_12_CORE);
    // compat-family forms: underscores (a valid TOML literal: verbatim),
    // leading-0 octal and sexagesimal (re-spelled decimal)
    EXPECT_EQ(yaml_to_toml("a: -9_223_372_036_854_775_808\n", YEPTRIS_SCHEMA_11_COMPAT),
              "a = -9_223_372_036_854_775_808\n");
    EXPECT_EQ(yaml_to_toml("a: 0755\n", YEPTRIS_SCHEMA_11_COMPAT), "a = 493\n");
    EXPECT_EQ(yaml_to_toml("a: 190:20:30\n", YEPTRIS_SCHEMA_11_COMPAT), "a = 685230\n");
    expect_yaml_unsupported("a: 9_223_372_036_854_775_808\n", YEPTRIS_SCHEMA_11_COMPAT);
    expect_yaml_unsupported("a: -9_223_372_036_854_775_809\n", YEPTRIS_SCHEMA_11_COMPAT);
    expect_roundtrip("a = 0xDEADBEEF\nb = 0o755\nc = 0b1101\nd = -9223372036854775808\n");
}

// ---- floats ----------------------------------------------------------

TEST(TomlEmit, Floats) {
    EXPECT_EQ(toml_to_toml("a = 1.0\n"), "a = 1.0\n");
    EXPECT_EQ(toml_to_toml("a = -0.0\n"), "a = -0.0\n");
    EXPECT_EQ(toml_to_toml("a = 0.1\n"), "a = 0.1\n");
    EXPECT_EQ(toml_to_toml("a = 1e6\n"), "a = 1000000.0\n");
    EXPECT_EQ(toml_to_toml("a = 1e-5\n"), "a = 1.0e-05\n");
    EXPECT_EQ(toml_to_toml("a = 1e16\n"), "a = 1.0e+16\n");
    EXPECT_EQ(toml_to_toml("a = 6.626e-34\n"), "a = 6.626e-34\n");
    EXPECT_EQ(toml_to_toml("a = 5e-324\n"), "a = 5.0e-324\n");
    EXPECT_EQ(toml_to_toml("a = 1.7976931348623157e308\n"), "a = 1.7976931348623157e+308\n");
    // the special words: the DOM carries Infinity/-Infinity/NaN, TOML spells inf/nan
    EXPECT_EQ(toml_to_toml("a = inf\n"), "a = inf\n");
    EXPECT_EQ(toml_to_toml("a = +inf\n"), "a = inf\n");
    EXPECT_EQ(toml_to_toml("a = -inf\n"), "a = -inf\n");
    EXPECT_EQ(toml_to_toml("a = nan\n"), "a = nan\n");
    EXPECT_EQ(toml_to_toml("a = +nan\n"), "a = nan\n");
    EXPECT_EQ(toml_to_toml("a = -nan\n"), "a = nan\n");
    // YAML's .inf/.nan words spell the same
    EXPECT_EQ(yaml_to_toml("a: .inf\nb: -.inf\nc: .nan\n"), "a = inf\nb = -inf\nc = nan\n");
    // a YAML float text outside the TOML float grammar re-spells shortest
    EXPECT_EQ(yaml_to_toml("a: .5\n"), "a = 0.5\n");
    EXPECT_EQ(yaml_to_toml("a: 1.\n"), "a = 1.0\n");
    EXPECT_EQ(yaml_to_toml("a: 01.0\n"), "a = 1.0\n");
    expect_roundtrip("a = 1.0\nb = -0.0\nc = 1.0e-05\nd = inf\ne = -inf\nf = nan\n");
    expect_roundtrip("a = [1.0, -2.5e3, inf, nan]\n");
}

// ---- booleans --------------------------------------------------------

TEST(TomlEmit, Booleans) {
    EXPECT_EQ(toml_to_toml("a = true\nb = false\n"), "a = true\nb = false\n");
    EXPECT_EQ(toml_to_toml("a = [true, false]\n"), "a = [true, false]\n");
    // YAML 1.1 bool words normalize to TOML's lowercase words
    EXPECT_EQ(yaml_to_toml("a: yes\nb: off\n", YEPTRIS_SCHEMA_11_COMPAT), "a = true\nb = false\n");
    EXPECT_EQ(yaml_to_toml("a: True\nb: False\n"), "a = true\nb = false\n");
    expect_roundtrip("a = true\nb = false\n");
}

// ---- date-times ------------------------------------------------------

TEST(TomlEmit, DateTimes) {
    // the four kinds keep their source text verbatim
    EXPECT_EQ(toml_to_toml("a = 1979-05-27T07:32:00Z\n"), "a = 1979-05-27T07:32:00Z\n");
    EXPECT_EQ(toml_to_toml("a = 1979-05-27 07:32:00Z\n"), "a = 1979-05-27 07:32:00Z\n");
    EXPECT_EQ(toml_to_toml("a = 1979-05-27t07:32:00z\n"), "a = 1979-05-27t07:32:00z\n");
    EXPECT_EQ(toml_to_toml("a = 1979-05-27T07:32:00.999999-07:00\n"),
              "a = 1979-05-27T07:32:00.999999-07:00\n");
    EXPECT_EQ(toml_to_toml("a = 1979-05-27T07:32:00\n"), "a = 1979-05-27T07:32:00\n");
    EXPECT_EQ(toml_to_toml("a = 1979-05-27\n"), "a = 1979-05-27\n");
    EXPECT_EQ(toml_to_toml("a = 07:32:00\n"), "a = 07:32:00\n");
    EXPECT_EQ(toml_to_toml("a = 00:32:00.999999\n"), "a = 00:32:00.999999\n");
    EXPECT_EQ(toml_to_toml("a = [1979-05-27, 07:32:00, 1979-05-27T07:32:00]\n"),
              "a = [1979-05-27, 07:32:00, 1979-05-27T07:32:00]\n");
    // a YAML timestamp (full schema) in one of TOML's four forms is written bare;
    // a timestamp outside them is written as a string
    EXPECT_EQ(yaml_to_toml("a: 2020-01-01\n", YEPTRIS_SCHEMA_12_FULL), "a = 2020-01-01\n");
    EXPECT_EQ(yaml_to_toml("a: 2001-12-14 21:59:43.10 -5\n", YEPTRIS_SCHEMA_12_FULL),
              "a = \"2001-12-14 21:59:43.10 -5\"\n");
    expect_roundtrip("a = 1979-05-27T07:32:00Z\nb = 1979-05-27\nc = 07:32:00\n");
}

// ---- errors ----------------------------------------------------------

TEST(TomlEmit, Rejections) {
    // NULL arguments are ARG; the out params reset
    char* out = reinterpret_cast<char*>(static_cast<uintptr_t>(1));
    size_t len = 9;
    EXPECT_EQ(yeptris_toml_emit(nullptr, &out, &len), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(out, nullptr);
    EXPECT_EQ(len, 0u);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_toml_parse("a = 1\n", strlen("a = 1\n"), 0, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(yeptris_toml_emit(doc, nullptr, &len), YEPTRIS_ERROR_ARG);
    // out_len is optional
    char* out2 = nullptr;
    EXPECT_EQ(yeptris_toml_emit(doc, &out2, nullptr), YEPTRIS_OK);
    ASSERT_NE(out2, nullptr);
    EXPECT_EQ(std::string(out2), "a = 1\n");
    free(out2);
    yeptris_document_free(doc);

    // null has no TOML representation
    expect_yaml_unsupported("a: null\n", YEPTRIS_SCHEMA_12_CORE);
    expect_yaml_unsupported("a: [1, null]\n", YEPTRIS_SCHEMA_12_CORE);
    expect_yaml_unsupported("a: { b: ~ }\n", YEPTRIS_SCHEMA_12_CORE);

    // a non-mapping root is not a TOML document
    expect_yaml_unsupported("- 1\n- 2\n", YEPTRIS_SCHEMA_12_CORE);
    expect_yaml_unsupported("just a string\n", YEPTRIS_SCHEMA_12_CORE);
    st = YEPTRIS_OK;
    YeptrisDocument jdoc = yeptris_parse_json("[1, 2]", strlen("[1, 2]"), &st);
    ASSERT_NE(jdoc, nullptr);
    Emitted je = emit_doc(jdoc);
    EXPECT_EQ(je.st, YEPTRIS_ERROR_UNSUPPORTED);
    EXPECT_TRUE(je.clean);
    yeptris_document_free(jdoc);

    // an alias value has no TOML representation
    st = YEPTRIS_OK;
    YeptrisDocument adoc =
        yeptris_parse("a: &x { b: 1 }\nc: *x\n", strlen("a: &x { b: 1 }\nc: *x\n"), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(adoc, nullptr);
    Emitted ae = emit_doc(adoc);
    EXPECT_EQ(ae.st, YEPTRIS_ERROR_UNSUPPORTED);
    EXPECT_TRUE(ae.clean);
    yeptris_document_free(adoc);
}

TEST(TomlEmit, RejectionsOnSyntheticDom) {
    // invalid UTF-8 in a string value
    {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_toml_parse("a = \"x\"\n", strlen("a = \"x\"\n"), 0, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        yep_dom* d = dom_of(doc);
        d->nodes[first_val_id(doc)].value = yep_dom_str_put(d, "\xff", 1);
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_ERROR_UNSUPPORTED);
        EXPECT_TRUE(e.clean);
        yeptris_document_free(doc);
    }
    // invalid UTF-8 in a quoted key
    {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_toml_parse("a = 1\n", strlen("a = 1\n"), 0, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        yep_dom* d = dom_of(doc);
        d->nodes[first_key_id(doc)].value = yep_dom_str_put(d, "\xff", 1);
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_ERROR_UNSUPPORTED);
        EXPECT_TRUE(e.clean);
        yeptris_document_free(doc);
    }
    // duplicate keys in one table
    {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc =
            yeptris_toml_parse("[a]\nx = 1\ny = 2\n", strlen("[a]\nx = 1\ny = 2\n"), 0, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        yep_dom* d = dom_of(doc);
        uint32_t root = d->docs[0];
        uint32_t t = d->nodes[d->nodes[root].first_child].next_sibling;
        uint32_t xk = d->nodes[t].first_child;
        uint32_t yk = d->nodes[d->nodes[xk].next_sibling].next_sibling;
        d->nodes[yk].value = yep_dom_str_put(d, "x", 1);
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_ERROR_UNSUPPORTED);
        EXPECT_TRUE(e.clean);
        yeptris_document_free(doc);
    }
    // a non-scalar mapping key
    {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_toml_parse("a = 1\n", strlen("a = 1\n"), 0, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        yep_dom* d = dom_of(doc);
        d->nodes[first_key_id(doc)].kind = YEP_DOM_SEQUENCE;
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_ERROR_UNSUPPORTED);
        EXPECT_TRUE(e.clean);
        yeptris_document_free(doc);
    }
    // a malformed toml:* date-time value
    {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc =
            yeptris_toml_parse("a = 1979-05-27\n", strlen("a = 1979-05-27\n"), 0, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        yep_dom* d = dom_of(doc);
        d->nodes[first_val_id(doc)].value = yep_dom_str_put(d, "1979-13-01", 10);
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_ERROR_UNSUPPORTED);
        EXPECT_TRUE(e.clean);
        yeptris_document_free(doc);
    }
    // an unknown toml:* date-time tag name
    {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc =
            yeptris_toml_parse("a = 1979-05-27\n", strlen("a = 1979-05-27\n"), 0, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        yep_dom* d = dom_of(doc);
        d->nodes[first_val_id(doc)].tag = yep_dom_str_put(d, "toml:nonsense", 13);
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_ERROR_UNSUPPORTED);
        EXPECT_TRUE(e.clean);
        yeptris_document_free(doc);
    }
}

// ---- document sources -------------------------------------------------

TEST(TomlEmit, SourcesAndRoundTrip) {
    // the first root of a YAML document set
    {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse("a: 1\n---\nb: 2\n", strlen("a: 1\n---\nb: 2\n"), &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_OK);
        EXPECT_EQ(e.text, "a = 1\n");
        yeptris_document_free(doc);
    }
    // a strict-JSON document (lazy tape materializes before the walk)
    {
        YeptrisStatus st = YEPTRIS_OK;
        const char* src = "{\"a\":1,\"b\":[1,2],\"c\":{\"d\":\"x\"}}";
        YeptrisDocument doc = yeptris_parse_json(src, strlen(src), &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(doc, nullptr);
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_OK);
        EXPECT_EQ(e.text, "a = 1\nb = [1, 2]\n\n[c]\nd = \"x\"\n");
        yeptris_document_free(doc);
    }
    // a built document types its plain scalars through the schema resolver
    {
        YeptrisDocument doc = yeptris_document_new();
        ASSERT_NE(doc, nullptr);
        YeptrisNode root = yeptris_node_new_mapping(doc);
        YeptrisNode v = yeptris_node_new_scalar(doc, "1.5", 3, YEPTRIS_STYLE_PLAIN);
        ASSERT_NE(root, nullptr);
        ASSERT_NE(v, nullptr);
        ASSERT_EQ(yeptris_node_map_add(root, "x", 1, v), YEPTRIS_OK);
        ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_OK);
        EXPECT_EQ(e.text, "x = 1.5\n");
        yeptris_document_free(doc);
    }
    // a quoted-style scalar is a string, even when the text looks numeric
    {
        YeptrisDocument doc = yeptris_document_new();
        ASSERT_NE(doc, nullptr);
        YeptrisNode root = yeptris_node_new_mapping(doc);
        YeptrisNode v = yeptris_node_new_scalar(doc, "42", 2, YEPTRIS_STYLE_DOUBLE_QUOTED);
        ASSERT_NE(root, nullptr);
        ASSERT_NE(v, nullptr);
        ASSERT_EQ(yeptris_node_map_add(root, "x", 1, v), YEPTRIS_OK);
        ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
        Emitted e = emit_doc(doc);
        EXPECT_EQ(e.st, YEPTRIS_OK);
        EXPECT_EQ(e.text, "x = \"42\"\n");
        yeptris_document_free(doc);
    }
    // representative TOML documents: parse -> emit -> parse -> emit is stable
    const char* docs[] = {
        "title = \"TOML Example\"\n\n[owner]\nname = \"Tom\"\ndob = 1979-05-27T07:32:00-08:00\n\n"
        "[database]\nports = [8000, 8001, 8002]\nenabled = true\n",
        "[[products]]\nname = \"Hammer\"\nsku = 738594937\n\n[[products]]\n\n[[products]]\n"
        "name = \"Nail\"\nsku = 284758393\ncolor = \"gray\"\n",
        "points = [ { x = 1, y = 2, z = 3 }, { x = 7, y = 8, z = 9 } ]\n",
        "[fruit]\napple.color = \"red\"\napple.taste.sweet = true\n\n[fruit.apple.texture]\n"
        "smooth = true\n",
        "\"unicode\" = \"\\u00e9\\U0001F600\"\nbare-key = \"value\"\n\"quoted key\" = \"value\"\n",
    };
    for (const char* d : docs) {
        expect_roundtrip(d);
    }
}

TEST(TomlEmit, CorpusSpotChecks) {
    // a handful of the toml-test valid shapes the full corpus sweep covers
    expect_roundtrip("best-day-ever = 1987-07-05T17:45:00Z\n\n[numtheory]\nboring = false\n"
                     "perfection = [6, 28, 496]\n");
    expect_roundtrip("[[a]]\n    [[a.b]]\n        [a.b.c]\n            d = \"val0\"\n"
                     "    [[a.b]]\n        [a.b.c]\n            d = \"val1\"\n");
    expect_roundtrip("[[parent-table.arr]]\n[[parent-table.arr]]\n[parent-table]\nnot-arr = 1\n");
    expect_roundtrip("arr = [\n\t{a.b = [{c.d = 1}]}\n]\n");
    expect_roundtrip("lit_one = ''''one quote''''\n"
                     "one = \"\"\"\"one quote\"\"\"\"\n"
                     "lit_multiline_end = '''There is no escape\\'''\n");
    expect_roundtrip("end_esc = \"String does not end here\\\" but ends here\\\\\"\n"
                     "multiline_unicode = \"\"\"\n\\u00a0\"\"\"\n");
    expect_roundtrip("nan = nan\nnan_neg = -nan\ninfinity = inf\ninfinity_neg = -inf\n");
    expect_roundtrip("3.14159 = \"pi\"\n");
    expect_roundtrip("[ j . \"ʞ\" . 'l' ]\nk = 1\n");
}

} // namespace
