// test_toml.cpp — TOML 1.0.0 parse face (#1950). Pins the
// representation ledger in yeptris/toml.h: string kinds/styles and
// escape decoding, multiline trimming/CRLF normalization, canonical
// integer and shortest-round-trip float text, booleans, the four
// date/time kinds' tags, arrays, inline tables, arrays of tables,
// dotted keys, the table/dotted-key redefinition rules, the UTF-8 gate,
// the depth guard, 1-based line:col diagnostics, and the DOM parity
// conventions (keys as double-quoted STR scalars, container tag_id 0).
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdlib.h>

#include <string>
#include <utility>
#include <vector>

#include <yeptris.h>

#include "doc.h"
#include "dom/dom.h"

namespace {

struct Parsed {
    yeptris_document* doc = nullptr; // internal handle for direct DOM walks
    YeptrisStatus st = YEPTRIS_OK;
    uint32_t line = 0, col = 0;
    std::string msg;

    explicit Parsed(const std::string& src, uint32_t opts = 0) {
        doc = (yeptris_document*)yeptris_toml_parse(src.data(), src.size(), opts, &st);
        if (doc == nullptr) {
            const char* m = yeptris_last_error(&line, &col);
            msg = m ? m : "";
        }
    }
    ~Parsed() {
        yeptris_document_free((YeptrisDocument)doc);
    }
    yep_dom* dom() {
        return yep_doc_dom(doc);
    }
    uint32_t root() {
        return dom()->docs[0];
    }
};

// ---- expectation walker ---------------------------------------------

struct E {
    enum K { KEY, STR_DQ, STR_SQ, INT, FLOAT, BOOL, DATE, ARR, MAP } k;
    std::string text;     // scalar value (or key bytes)
    std::string tag;      // date/time tag text
    std::vector<E> items; // array items / map key,value interleaved
};

const E K_(std::string t) {
    return E{E::KEY, std::move(t), "", {}};
}
const E SD_(std::string t) {
    return E{E::STR_DQ, std::move(t), "", {}};
}
const E SS_(std::string t) {
    return E{E::STR_SQ, std::move(t), "", {}};
}
const E I_(std::string t) {
    return E{E::INT, std::move(t), "", {}};
}
const E F_(std::string t) {
    return E{E::FLOAT, std::move(t), "", {}};
}
const E B_(std::string t) {
    return E{E::BOOL, std::move(t), "", {}};
}
const E D_(std::string tag, std::string t) {
    return E{E::DATE, std::move(t), std::move(tag), {}};
}
E A(std::vector<E> xs) {
    E e;
    e.k = E::ARR;
    e.items = std::move(xs);
    return e;
}
E M(std::vector<std::pair<std::string, E>> pairs) {
    E e;
    e.k = E::MAP;
    for (auto& p : pairs) {
        e.items.push_back(K_(p.first));
        e.items.push_back(p.second);
    }
    return e;
}

::testing::AssertionResult walk(const yep_dom* d, uint32_t id, const E& e, int depth = 0) {
    const yep_dnode* n = &d->nodes[id];
    std::string pad(depth * 2, ' ');
    yep_view tg = yep_dom_view(d, n->tag);
    std::string gottag(tg.p ? tg.p : "", tg.len);
    if (e.k == E::MAP || e.k == E::ARR) {
        yep_dom_kind want = e.k == E::MAP ? YEP_DOM_MAPPING : YEP_DOM_SEQUENCE;
        if (n->kind != want) {
            return ::testing::AssertionFailure()
                   << pad << "container kind " << (int)n->kind << " != " << (int)want;
        }
        if (n->tag_id != 0 || gottag != "" || n->style != 0 || n->implicit != 0) {
            return ::testing::AssertionFailure()
                   << pad << "container parity drift: tag_id=" << (unsigned)n->tag_id << " tag='"
                   << gottag << "' style=" << (int)n->style << " implicit=" << (int)n->implicit;
        }
        if (n->count != e.items.size()) {
            return ::testing::AssertionFailure()
                   << pad << "container count " << n->count << " != " << e.items.size();
        }
        uint32_t c = n->first_child;
        for (size_t i = 0; i < e.items.size(); i++) {
            if (c == UINT32_MAX) {
                return ::testing::AssertionFailure() << pad << "child chain short at " << i;
            }
            auto r = walk(d, c, e.items[i], depth + 1);
            if (!r) {
                return r;
            }
            c = d->nodes[c].next_sibling;
        }
        if (c != UINT32_MAX) {
            return ::testing::AssertionFailure() << pad << "child chain long";
        }
        return ::testing::AssertionSuccess();
    }
    if (n->kind != YEP_DOM_SCALAR) {
        return ::testing::AssertionFailure()
               << pad << "expected scalar, got node kind " << (int)n->kind;
    }
    yep_view vv = yep_dom_view(d, n->value);
    std::string got(vv.p ? vv.p : "", vv.len);
    if (got != e.text) {
        return ::testing::AssertionFailure()
               << pad << "value '" << got << "' != '" << e.text << "'";
    }
    uint8_t want_style = YEPTRIS_STYLE_DOUBLE_QUOTED;
    uint8_t want_implicit = 0;
    uint8_t want_tag = YEPTRIS_TAG_STR;
    switch (e.k) {
    case E::KEY:
    case E::STR_DQ:
        want_style = YEPTRIS_STYLE_DOUBLE_QUOTED;
        want_implicit = 0;
        want_tag = YEPTRIS_TAG_STR;
        break;
    case E::STR_SQ:
        want_style = YEPTRIS_STYLE_SINGLE_QUOTED;
        want_implicit = 0;
        want_tag = YEPTRIS_TAG_STR;
        break;
    case E::INT:
        want_style = YEPTRIS_STYLE_PLAIN;
        want_implicit = 1;
        want_tag = YEPTRIS_TAG_INT;
        break;
    case E::FLOAT:
        want_style = YEPTRIS_STYLE_PLAIN;
        want_implicit = 1;
        want_tag = YEPTRIS_TAG_FLOAT;
        break;
    case E::BOOL:
        want_style = YEPTRIS_STYLE_PLAIN;
        want_implicit = 1;
        want_tag = YEPTRIS_TAG_BOOL;
        break;
    case E::DATE:
        want_style = YEPTRIS_STYLE_PLAIN;
        want_implicit = 1;
        want_tag = YEPTRIS_TAG_TIMESTAMP;
        break;
    default:
        break;
    }
    if (n->tag_id != want_tag) {
        return ::testing::AssertionFailure()
               << pad << "tag_id " << (unsigned)n->tag_id << " != " << (unsigned)want_tag;
    }
    if (n->style != want_style) {
        return ::testing::AssertionFailure()
               << pad << "style " << (int)n->style << " != " << (int)want_style;
    }
    if (n->implicit != want_implicit) {
        return ::testing::AssertionFailure()
               << pad << "implicit " << (int)n->implicit << " != " << (int)want_implicit;
    }
    if (e.k == E::DATE) {
        if (gottag != e.tag) {
            return ::testing::AssertionFailure()
                   << pad << "tag text '" << gottag << "' != '" << e.tag << "'";
        }
    } else if (gottag != "") {
        return ::testing::AssertionFailure() << pad << "unexpected tag text '" << gottag << "'";
    }
    return ::testing::AssertionSuccess();
}

void expect_ok(const std::string& src, const E& root) {
    Parsed p(src);
    ASSERT_EQ(p.st, YEPTRIS_OK) << src;
    ASSERT_NE(p.doc, nullptr) << src;
    ASSERT_EQ(p.dom()->dcount, 1u) << src;
    EXPECT_TRUE(walk(p.dom(), p.root(), root)) << src;
}

void expect_map(const std::string& src, std::vector<std::pair<std::string, E>> pairs) {
    expect_ok(src, M(std::move(pairs)));
}

void expect_kv(const std::string& line, const std::string& key, const E& v) {
    expect_map(line, {{key, v}});
}

void expect_reject(const std::string& src, YeptrisStatus want = YEPTRIS_ERROR_PARSE) {
    Parsed p(src);
    EXPECT_EQ(p.doc, nullptr) << src;
    EXPECT_EQ(p.st, want) << src;
    if (p.doc == nullptr) {
        EXPECT_GE(p.line, 1u) << src;
        EXPECT_GE(p.col, 1u) << src;
        EXPECT_FALSE(p.msg.empty()) << src;
    }
}

const char* kODT = "toml:offset-datetime";
const char* kLDT = "toml:local-datetime";
const char* kLD = "toml:local-date";
const char* kLT = "toml:local-time";

// ---- strings ---------------------------------------------------------

TEST(Toml, StringsBasicAndLiteral) {
    expect_kv("a = \"\"", "a", SD_(""));
    expect_kv("a = \"hello\"", "a", SD_("hello"));
    expect_kv("a = \"tab\there\"", "a", SD_("tab\there"));
    expect_kv("a = \"q\\\" b\\\\ s\\n t\\t r\\r f\\f b\\b\"", "a",
              SD_("q\" b\\ s\n t\t r\r f\f b\b"));
    expect_kv("a = \"\\u0041\\u00E9\\U0001F600\"", "a", SD_("A\xc3\xa9\xf0\x9f\x98\x80"));
    expect_kv("a = \"del ~\"", "a", SD_("del ~"));
    // literal strings take every byte verbatim
    expect_kv("a = ''", "a", SS_(""));
    expect_kv("a = 'C:\\Users\\nodejs\\templates'", "a", SS_("C:\\Users\\nodejs\\templates"));
    expect_kv("a = 'quoted \"x\"'", "a", SS_("quoted \"x\""));
    expect_kv("a = 'tab\there'", "a", SS_("tab\there"));
    // quoted keys decode like values
    expect_map("\"a b\" = 1", {{"a b", I_("1")}});
    expect_map("'x.y' = 2", {{"x.y", I_("2")}});
    expect_map("\"a\\u0042\" = 3", {{"aB", I_("3")}});
    expect_map("'' = 4", {{"", I_("4")}});
    expect_kv("bare-key_1 = 5", "bare-key_1", I_("5"));
}

TEST(Toml, StringsMultiline) {
    expect_kv("a = \"\"\"\nhello\"\"\"", "a", SD_("hello"));
    expect_kv("a = \"\"\"\r\nhello\r\nworld\"\"\"", "a", SD_("hello\nworld"));
    expect_kv("a = \"\"\"abc\"\"\"", "a", SD_("abc"));
    expect_kv("a = \"\"\"\nthe \\\n   quick \"\"\"", "a", SD_("the quick "));
    expect_kv("a = \"\"\"\nx \\   \n  y\"\"\"", "a", SD_("x y"));
    expect_kv("a = \"\"\"\n\\t and \\u00E9\"\"\"", "a", SD_("\t and \xc3\xa9"));
    expect_kv("a = \"\"\"\"one quote\"\"\"\"", "a", SD_("\"one quote\""));
    expect_kv("a = \"\"\"two quotes\"\"\"\"\"", "a", SD_("two quotes\"\""));
    expect_kv("a = \"\"\"\"\"\"", "a", SD_(""));
    expect_kv("a = \"\"\"\n\"\"\"", "a", SD_(""));

    expect_kv("a = '''\nline1\nline2'''", "a", SS_("line1\nline2"));
    expect_kv("a = '''\r\nraw\\n\r\nend'''", "a", SS_("raw\\n\nend"));
    expect_kv("a = ''''one quote''''", "a", SS_("'one quote'"));
    expect_kv("a = '''two quotes'''''", "a", SS_("two quotes''"));
    expect_kv("a = ''''''", "a", SS_(""));
    expect_kv("a = '''\n'''", "a", SS_(""));
}

TEST(Toml, StringRejections) {
    expect_reject("a = \"unterminated");
    expect_reject("a = 'unterminated");
    expect_reject("a = \"\"\"unterminated");
    expect_reject("a = '''unterminated");
    expect_reject("a = \"\\x41\"");
    expect_reject("a = \"\\u12\"");
    expect_reject("a = \"\\uZZZZ\"");
    expect_reject("a = \"\\uD800\"");
    expect_reject("a = \"\\U00110000\"");
    expect_reject("a = \"\\U0000DFFF\"");
    expect_reject("a = \"\\\"");
    expect_reject("a = \"raw\x01\"");
    expect_reject("a = \"raw\x7f\"");
    expect_reject("a = \"raw\nnewline\"");
    expect_reject("a = 'raw\x01'");
    expect_reject("a = 'raw\x7f'");
    expect_reject("a = 'raw\nnewline'");
    expect_reject("a = \"\"\"x\ry\"\"\"");
    expect_reject("a = '''x\ry'''");
    expect_reject("a = \"\"\"a\"\"\"\"\"\"b\"\"\"");
    expect_reject("a = \"\"\"tail\\");
    expect_reject("a = \"\"\"x\\ y\"\"\"");
}

// ---- numbers ---------------------------------------------------------

TEST(Toml, Integers) {
    expect_kv("a = 0", "a", I_("0"));
    expect_kv("a = +0", "a", I_("0"));
    expect_kv("a = -0", "a", I_("0"));
    expect_kv("a = 42", "a", I_("42"));
    expect_kv("a = +99", "a", I_("99"));
    expect_kv("a = -17", "a", I_("-17"));
    expect_kv("a = 1_000_000", "a", I_("1000000"));
    expect_kv("a = 9_223_372_036_854_775_807", "a", I_("9223372036854775807"));
    expect_kv("a = -9_223_372_036_854_775_808", "a", I_("-9223372036854775808"));

    expect_kv("a = 0xDEADBEEF", "a", I_("3735928559"));
    expect_kv("a = 0xdead_beef", "a", I_("3735928559"));
    expect_kv("a = 0x0", "a", I_("0"));
    expect_kv("a = 0x7fff_ffff_ffff_ffff", "a", I_("9223372036854775807"));
    expect_kv("a = 0o755", "a", I_("493"));
    expect_kv("a = 0o0", "a", I_("0"));
    expect_kv("a = 0o12_345", "a", I_("5349"));
    expect_kv("a = 0b1101", "a", I_("13"));
    expect_kv("a = 0b1010_1010", "a", I_("170"));

    expect_reject("a = 00");
    expect_reject("a = 01");
    expect_reject("a = +01");
    expect_reject("a = -01");
    expect_reject("a = 0_1");
    expect_reject("a = 1_");
    expect_reject("a = _1");
    expect_reject("a = 1__2");
    expect_reject("a = 12a");
    expect_reject("a = ++1");
    expect_reject("a = --1");
    expect_reject("a = 0x");
    expect_reject("a = 0o");
    expect_reject("a = 0b");
    expect_reject("a = 0xG");
    expect_reject("a = 0o8");
    expect_reject("a = 0b2");
    expect_reject("a = 0x_1");
    expect_reject("a = 0x1_");
    expect_reject("a = 0b1__0");
    expect_reject("a = -0x1");
    expect_reject("a = 9223372036854775808");
    expect_reject("a = -9223372036854775809");
    expect_reject("a = 0x8000000000000000");
    expect_reject("a = 0xFFFFFFFFFFFFFFFF");
    expect_reject("a = 0o1000000000000000000000");
    expect_reject("a = 0b1000000000000000000000000000000000000000000000000000000000000000");
}

TEST(Toml, Floats) {
    expect_kv("a = 1.0", "a", F_("1.0"));
    expect_kv("a = +1.0", "a", F_("1.0"));
    expect_kv("a = -1.0", "a", F_("-1.0"));
    expect_kv("a = 0.0", "a", F_("0.0"));
    expect_kv("a = +0.0", "a", F_("0.0"));
    expect_kv("a = -0.0", "a", F_("-0.0"));
    expect_kv("a = 0e0", "a", F_("0.0"));
    expect_kv("a = -0.0e0", "a", F_("-0.0"));
    expect_kv("a = 3.1415", "a", F_("3.1415"));
    expect_kv("a = 0.1", "a", F_("0.1"));
    expect_kv("a = 2_24.25_7", "a", F_("224.257"));
    expect_kv("a = 1_000.000_1", "a", F_("1000.0001"));
    expect_kv("a = 123_456.789_012", "a", F_("123456.789012"));
    expect_kv("a = 1e6", "a", F_("1000000.0"));
    expect_kv("a = 1E6", "a", F_("1000000.0"));
    expect_kv("a = 1e+06", "a", F_("1000000.0"));
    expect_kv("a = 1e1_0", "a", F_("10000000000.0"));
    expect_kv("a = 1.0e2", "a", F_("100.0"));
    expect_kv("a = -2E-2", "a", F_("-0.02"));
    expect_kv("a = 1e-4", "a", F_("0.0001"));
    expect_kv("a = 1e-5", "a", F_("1.0e-05"));
    expect_kv("a = 1e-6", "a", F_("1.0e-06"));
    expect_kv("a = 1e15", "a", F_("1000000000000000.0"));
    expect_kv("a = 1e16", "a", F_("1.0e+16"));
    expect_kv("a = 1e100", "a", F_("1.0e+100"));
    expect_kv("a = 6.626e-34", "a", F_("6.626e-34"));
    expect_kv("a = 5e-324", "a", F_("5.0e-324"));
    expect_kv("a = 1.7976931348623157e308", "a", F_("1.7976931348623157e+308"));
    // special words and binary64 overflow/underflow
    expect_kv("a = inf", "a", F_("Infinity"));
    expect_kv("a = +inf", "a", F_("Infinity"));
    expect_kv("a = -inf", "a", F_("-Infinity"));
    expect_kv("a = nan", "a", F_("NaN"));
    expect_kv("a = +nan", "a", F_("NaN"));
    expect_kv("a = -nan", "a", F_("NaN"));
    expect_kv("a = 1e309", "a", F_("Infinity"));
    expect_kv("a = 1e400", "a", F_("Infinity"));
    expect_kv("a = -1e400", "a", F_("-Infinity"));
    expect_kv("a = 1e-400", "a", F_("0.0"));

    expect_reject("a = .5");
    expect_reject("a = +.5");
    expect_reject("a = 1.");
    expect_reject("a = 1.e2");
    expect_reject("a = 01.0");
    expect_reject("a = 00.0");
    expect_reject("a = 1._0");
    expect_reject("a = 1_.0");
    expect_reject("a = 1e");
    expect_reject("a = 1e+");
    expect_reject("a = 1e-");
    expect_reject("a = 1e_1");
    expect_reject("a = 1e1_");
    expect_reject("a = 1e+_1");
    expect_reject("a = 1.2.3");
    expect_reject("a = 1e2e3");
    expect_reject("a = 1e2.3");
    expect_reject("a = 1__0.0");
    expect_reject("a = 1_000.000_1_");
    expect_reject("a = Inf");
    expect_reject("a = NaN");
    expect_reject("a = infinity");
    expect_reject("a = nan_");
    expect_reject("a = inf_");
    expect_reject("a = 0x1.2");
}

TEST(Toml, Booleans) {
    expect_kv("a = true", "a", B_("true"));
    expect_kv("a = false", "a", B_("false"));
    expect_reject("a = True");
    expect_reject("a = FALSE");
    expect_reject("a = truex");
    expect_reject("a = yes");
}

// ---- date/time -------------------------------------------------------

TEST(Toml, DateTimes) {
    expect_kv("a = 1979-05-27T07:32:00Z", "a", D_(kODT, "1979-05-27T07:32:00Z"));
    expect_kv("a = 1979-05-27 07:32:00Z", "a", D_(kODT, "1979-05-27 07:32:00Z"));
    expect_kv("a = 1979-05-27t07:32:00z", "a", D_(kODT, "1979-05-27t07:32:00z"));
    expect_kv("a = 1979-05-27T07:32:00.999999-07:00", "a",
              D_(kODT, "1979-05-27T07:32:00.999999-07:00"));
    expect_kv("a = 1979-05-27T07:32:00+00:00", "a", D_(kODT, "1979-05-27T07:32:00+00:00"));
    expect_kv("a = 1979-05-27T07:32:00-00:00", "a", D_(kODT, "1979-05-27T07:32:00-00:00"));
    expect_kv("a = 1979-05-27T07:32:00", "a", D_(kLDT, "1979-05-27T07:32:00"));
    expect_kv("a = 1979-05-27 07:32:00", "a", D_(kLDT, "1979-05-27 07:32:00"));
    expect_kv("a = 1979-05-27T07:32:00.6", "a", D_(kLDT, "1979-05-27T07:32:00.6"));
    expect_kv("a = 1979-05-27", "a", D_(kLD, "1979-05-27"));
    expect_kv("a = 2000-02-29", "a", D_(kLD, "2000-02-29"));
    expect_kv("a = 2020-02-29", "a", D_(kLD, "2020-02-29"));
    expect_kv("a = 0001-01-01", "a", D_(kLD, "0001-01-01"));
    expect_kv("a = 9999-12-31", "a", D_(kLD, "9999-12-31"));
    expect_kv("a = 07:32:00", "a", D_(kLT, "07:32:00"));
    expect_kv("a = 00:32:00.999999", "a", D_(kLT, "00:32:00.999999"));
    expect_kv("a = 23:59:59", "a", D_(kLT, "23:59:59"));
    // every kind in a collection
    expect_kv("a = [1979-05-27, 07:32:00, 1979-05-27T07:32:00]", "a",
              A({D_(kLD, "1979-05-27"), D_(kLT, "07:32:00"), D_(kLDT, "1979-05-27T07:32:00")}));

    expect_reject("a = 1979-13-01");
    expect_reject("a = 1979-00-01");
    expect_reject("a = 1979-01-00");
    expect_reject("a = 1979-01-32");
    expect_reject("a = 1979-02-29");
    expect_reject("a = 1900-02-29");
    expect_reject("a = 2100-02-29");
    expect_reject("a = 24:00:00");
    expect_reject("a = 23:60:00");
    expect_reject("a = 23:59:60");
    expect_reject("a = 07:32");
    expect_reject("a = 07:32:00Z");
    expect_reject("a = 07:32:00+01:00");
    expect_reject("a = 1979-05-27T07:32:00+24:00");
    expect_reject("a = 1979-05-27T07:32:00+01:60");
    expect_reject("a = 1979-05-27T07:32:00+01");
    expect_reject("a = 1979-5-27");
    expect_reject("a = 1979-05-27T7:32:00");
    expect_reject("a = 1979-05-27T07:32:00.");
    expect_reject("a = 1979-05-27T07:32:00Zx");
    expect_reject("a = 10000-01-01");
    expect_reject("a = 1979-05-2707:32:00");
    expect_reject("a = 1979-05-27\r07:32:00");
}

// ---- containers ------------------------------------------------------

TEST(Toml, Arrays) {
    expect_kv("a = []", "a", A({}));
    expect_kv("a = [1, 2, 3]", "a", A({I_("1"), I_("2"), I_("3")}));
    expect_kv("a = [[1, 2], [3]]", "a", A({A({I_("1"), I_("2")}), A({I_("3")})}));
    expect_kv("a = [1, \"two\", true, 3.5, 1979-05-27]", "a",
              A({I_("1"), SD_("two"), B_("true"), F_("3.5"), D_(kLD, "1979-05-27")}));
    expect_kv("a = [1, 2,]", "a", A({I_("1"), I_("2")}));
    expect_kv("a = [\n  1, # one\n  2,\n]", "a", A({I_("1"), I_("2")}));
    expect_kv("a = [\"b,c\", \"q\\\"x\"]", "a", A({SD_("b,c"), SD_("q\"x")}));
    expect_kv("a = [{x = 1}, {x = 2}]", "a", A({M({{"x", I_("1")}}), M({{"x", I_("2")}})}));
    expect_kv("a = [\n]", "a", A({}));

    expect_reject("a = [1 2]");
    expect_reject("a = [,]");
    expect_reject("a = [1,,2]");
    expect_reject("a = [1, 2");
    expect_reject("a = [1]x");
    expect_reject("a = [1,,]");
}

TEST(Toml, InlineTables) {
    expect_kv("a = {}", "a", M({}));
    expect_kv("a = { }", "a", M({}));
    expect_kv("a = { a = 1, b = \"x\" }", "a", M({{"a", I_("1")}, {"b", SD_("x")}}));
    expect_kv("a = {a = {b = {c = 1}}}", "a", M({{"a", M({{"b", M({{"c", I_("1")}})}})}}));
    expect_kv("a = {a.b = 1, a.c = 2}", "a", M({{"a", M({{"b", I_("1")}, {"c", I_("2")}})}}));
    expect_kv("a = { \"x y\" = 1, '' = 2 }", "a", M({{"x y", I_("1")}, {"", I_("2")}}));
    expect_kv("a = {arr = [1, 2], t = 1979-05-27}", "a",
              M({{"arr", A({I_("1"), I_("2")})}, {"t", D_(kLD, "1979-05-27")}}));

    expect_reject("a = {a = 1,}");
    expect_reject("a = {\na = 1}");
    expect_reject("a = {a = 1,\nb = 2}");
    expect_reject("a = {a = 1 # c\n}");
    expect_reject("a = {a = 1, a = 2}");
    expect_reject("a = {a.b = 1, a.b = 2}");
    expect_reject("a = {a = 1, a.b = 2}");
    expect_reject("a = {a = 1");
    expect_reject("a = {a = 1 b = 2}");
    expect_reject("a = {a = 1,,}");
    expect_reject("a = {,}");
    expect_reject("a = {b = 1}\na.c = 2");
    expect_reject("a = {b = 1}\n[a.c]");
    expect_reject("a = {b = {c = 1}}\na.b.d = 2");
    expect_reject("a = {b = 1}\n[a]");
    expect_reject("[a]\nb = {c = 1}\n[a.b]");
}

TEST(Toml, TablesAndDottedKeys) {
    expect_map("[a]\nx = 1", {{"a", M({{"x", I_("1")}})}});
    expect_map("[a.b]\nx = 1", {{"a", M({{"b", M({{"x", I_("1")}})}})}});
    expect_map("[a.b]\nx = 1\n\n[a]\ny = 2",
               {{"a", M({{"b", M({{"x", I_("1")}})}, {"y", I_("2")}})}});
    expect_map("[a]\nx = 1\n[a.b]\ny = 2",
               {{"a", M({{"x", I_("1")}, {"b", M({{"y", I_("2")}})}})}});
    expect_map(
        "[fruit]\napple.color = \"red\"\n[fruit.apple.texture]\nsmooth = true",
        {{"fruit",
          M({{"apple", M({{"color", SD_("red")}, {"texture", M({{"smooth", B_("true")}})}})}})}});
    expect_map("[\"a.b\"]\nx = 1", {{"a.b", M({{"x", I_("1")}})}});
    expect_map("[a.\"b c\"]\nx = 1", {{"a", M({{"b c", M({{"x", I_("1")}})}})}});
    expect_map("[\"\"]\nx = 1", {{"", M({{"x", I_("1")}})}});
    expect_map("[ a . b ] # c\nx = 1", {{"a", M({{"b", M({{"x", I_("1")}})}})}});
    expect_map("a.b.c = 1", {{"a", M({{"b", M({{"c", I_("1")}})}})}});
    expect_map("a.b = 1\na.c = 2", {{"a", M({{"b", I_("1")}, {"c", I_("2")}})}});
    expect_map("a.\"b.c\" = 1", {{"a", M({{"b.c", I_("1")}})}});
    expect_map("a . b = 1", {{"a", M({{"b", I_("1")}})}});
    expect_map("a.\"\" = 1", {{"a", M({{"", I_("1")}})}});
    expect_map("[a]\nx = 1\n[b]\ny = 2", {{"a", M({{"x", I_("1")}})}, {"b", M({{"y", I_("2")}})}});
    expect_map("# leading\n\n[a] # c\nx = 1 # tail\n", {{"a", M({{"x", I_("1")}})}});

    // the table/dotted-key redefinition rules
    expect_reject("[a]\n[a]");
    expect_reject("[a]\n[b]\n[a]");
    expect_reject("a.b = 1\n[a]");
    expect_reject("[a]\nb.c = 1\n[a.b]");
    expect_reject("[a.b]\n[a]\nb.c = 1");
    expect_reject("[a.b.c]\nz = 9\n[a]\nb.c.t = \"x\"");
    expect_reject("a = 1\n[a]");
    expect_reject("a = 1\na.b = 2");
    expect_reject("a.b = 1\na.b.c = 2");
    expect_reject("a.b = 1\na = 2");
    expect_reject("[a]\nb = 1\n[a.b]");
    expect_reject("[a]\nb.c = 1\n[a.b]");
    expect_reject("a = 1\na = 2");
    expect_reject("\"a\" = 1\na = 2");
    expect_reject("'a' = 1\n\"a\" = 2");
    expect_reject("a.b = 1\na.b = 2");
    expect_reject("[a.b]\n[a.b]");
    expect_reject("[a]\nx = 1\n[a]\nx = 2");

    // syntax
    expect_reject("[]");
    expect_reject("[a");
    expect_reject("[a]]");
    expect_reject("[a.]");
    expect_reject("[.a]");
    expect_reject("[a b]");
    expect_reject("a");
    expect_reject("a =");
    expect_reject("= 1");
    expect_reject(".a = 1");
    expect_reject("a..b = 1");
    expect_reject("a. = 1");
    expect_reject("[a]x");
    expect_reject("a = 1 b = 2");
    expect_reject("a = 1\nb = 2 c = 3");
    expect_reject("a = 1\n[a]\n[b");
}

TEST(Toml, ArraysOfTables) {
    expect_map("[[a]]\nx = 1\n[[a]]\nx = 2",
               {{"a", A({M({{"x", I_("1")}}), M({{"x", I_("2")}})})}});
    expect_map("[[a]]\n[[a]]", {{"a", A({M({}), M({})})}});
    expect_map("[[a.b]]\nx = 1", {{"a", M({{"b", A({M({{"x", I_("1")}})})}})}});
    {
        E e1 = M({{"b", A({M({{"y", I_("1")}})})}});
        E e2 = M({{"b", A({M({{"y", I_("2")}})})}});
        expect_map("[[a]]\n[[a.b]]\ny = 1\n[[a]]\n[[a.b]]\ny = 2", {{"a", A({e1, e2})}});
    }
    {
        E e1 = M({{"b", M({{"x", I_("1")}})}});
        E e2 = M({{"b", M({{"x", I_("2")}})}});
        expect_map("[[a]]\n[a.b]\nx = 1\n[[a]]\n[a.b]\nx = 2", {{"a", A({e1, e2})}});
    }
    {
        E apple = M({{"color", SD_("red")}, {"seeds", A({M({{"size", I_("2")}})})}});
        E fruit = M({{"apple", apple}});
        expect_map("[fruit]\napple.color = \"red\"\n[[fruit.apple.seeds]]\nsize = 2",
                   {{"fruit", fruit}});
    }
    {
        E elem = M({{"b", I_("1")}, {"c", M({{"d", I_("2")}})}});
        expect_map("[[a]]\nb = 1\n[a.c]\nd = 2", {{"a", A({elem})}});
    }

    expect_reject("[a]\n[[a]]");
    expect_reject("[[a]]\n[a]");
    expect_reject("a = []\n[[a]]");
    expect_reject("a = 1\n[[a]]");
    expect_reject("[a.b]\n[[a]]");
    expect_reject("[[a]]\n[a.b]\n[[a.b]]");
    expect_reject("[[a]");
    expect_reject("[[a]]x");
}

// ---- document, encoding, diagnostics --------------------------------

TEST(Toml, DocumentAndEncoding) {
    expect_map("", {});
    expect_map("  \t\n\r\n", {});
    expect_map("# comment\n", {});
    expect_map("# h\xc3\xa9llo", {});
    expect_map("a = 1\r\nb = 2\r\n", {{"a", I_("1")}, {"b", I_("2")}});
    expect_map("a = 1", {{"a", I_("1")}});
    expect_map("\n\n[a]\nx = 1\n\n[b]\ny = 2\n",
               {{"a", M({{"x", I_("1")}})}, {"b", M({{"y", I_("2")}})}});
    expect_map("a = \"\"\"\r\nline\"\"\"", {{"a", SD_("line")}});

    // NULL buffer with zero length: an empty TOML document
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument d = yeptris_toml_parse(nullptr, 0, 0, &st);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(yeptris_document_count(d), 1u);
    yeptris_document_free(d);

    // NULL buffer with bytes, and reserved opts: ARG
    st = YEPTRIS_OK;
    d = yeptris_toml_parse(nullptr, 5, 0, &st);
    EXPECT_EQ(d, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    st = YEPTRIS_OK;
    d = yeptris_toml_parse("a = 1", 5, 1, &st);
    EXPECT_EQ(d, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    st = YEPTRIS_OK;
    d = yeptris_toml_parse("a = 1", 5, 0, nullptr);
    ASSERT_NE(d, nullptr);
    yeptris_document_free(d);

    // invalid UTF-8 is the ENCODING status, with the bad byte's line:col
    expect_reject("a = \"\xff\"", YEPTRIS_ERROR_ENCODING);
    expect_reject("a = 1\nb = \"\xc3\x28\"", YEPTRIS_ERROR_ENCODING);
    expect_reject("a = \"\xed\xa0\x80\"", YEPTRIS_ERROR_ENCODING);
    expect_reject("a = \"\xc0\xaf\"", YEPTRIS_ERROR_ENCODING);
    expect_reject("a = \"x", YEPTRIS_ERROR_PARSE);

    // BOM is not TOML content, comments reject control bytes, lone CR rejected
    expect_reject("\xef\xbb\xbf"
                  "a = 1");
    expect_reject("# \x01\na = 1");
    expect_reject("a = 1\rb = 2");
}

TEST(Toml, Diagnostics) {
    Parsed p1("a = 1\nb = @\n");
    ASSERT_EQ(p1.doc, nullptr);
    EXPECT_EQ(p1.st, YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(p1.line, 2u);
    EXPECT_EQ(p1.col, 5u);
    EXPECT_NE(p1.msg.find("line 2, column 5"), std::string::npos) << p1.msg;

    Parsed p2("a = 1\nb = 123x\n");
    ASSERT_EQ(p2.doc, nullptr);
    EXPECT_EQ(p2.line, 2u);
    EXPECT_EQ(p2.col, 5u);

    Parsed p3("a = 1\nb 2\n");
    ASSERT_EQ(p3.doc, nullptr);
    EXPECT_EQ(p3.line, 2u);
    EXPECT_EQ(p3.col, 3u);

    Parsed p4("a = 1\n\n[t]\nx = 1\n[t]\n");
    ASSERT_EQ(p4.doc, nullptr);
    EXPECT_EQ(p4.line, 5u);
    EXPECT_EQ(p4.col, 4u);

    Parsed p5("a = \"\xff\"");
    ASSERT_EQ(p5.doc, nullptr);
    EXPECT_EQ(p5.st, YEPTRIS_ERROR_ENCODING);
    EXPECT_EQ(p5.line, 1u);
    EXPECT_EQ(p5.col, 6u);

    Parsed p6("a = 1\nb = \"\xc3\x28\"");
    ASSERT_EQ(p6.doc, nullptr);
    EXPECT_EQ(p6.st, YEPTRIS_ERROR_ENCODING);
    EXPECT_EQ(p6.line, 2u);
    EXPECT_EQ(p6.col, 7u); /* the offending continuation byte */

    Parsed p7("a = 1\nb = 1979-13-01\n");
    ASSERT_EQ(p7.doc, nullptr);
    EXPECT_EQ(p7.line, 2u);
    EXPECT_EQ(p7.col, 5u);

    Parsed p8("a = 1\nb = ");
    ASSERT_EQ(p8.doc, nullptr);
    EXPECT_EQ(p8.line, 2u);
    EXPECT_EQ(p8.col, 5u);
}

TEST(Toml, DepthGuard) {
    {
        std::string s = "a = ";
        s.append(300, '[');
        s += "1";
        s.append(300, ']');
        Parsed p(s);
        EXPECT_EQ(p.doc, nullptr);
        EXPECT_EQ(p.st, YEPTRIS_ERROR_DEPTH);
        EXPECT_GE(p.line, 1u);
        EXPECT_GE(p.col, 1u);
    }
    {
        std::string s = "a = ";
        for (int i = 0; i < 300; i++) {
            s += "{b = ";
        }
        s += "1";
        for (int i = 0; i < 300; i++) {
            s += "}";
        }
        Parsed p(s);
        EXPECT_EQ(p.doc, nullptr);
        EXPECT_EQ(p.st, YEPTRIS_ERROR_DEPTH);
    }
    {
        std::string s;
        for (int i = 0; i < 1200; i++) {
            s += "a.";
        }
        s += "a = 1";
        Parsed p(s);
        EXPECT_EQ(p.doc, nullptr);
        EXPECT_EQ(p.st, YEPTRIS_ERROR_DEPTH);
    }
    {
        std::string s = "a = ";
        s.append(100, '[');
        s += "1";
        s.append(100, ']');
        Parsed p(s);
        ASSERT_EQ(p.st, YEPTRIS_OK);
        ASSERT_NE(p.doc, nullptr);
        EXPECT_EQ(p.dom()->dcount, 1u);
    }
}

TEST(Toml, PublicApiParity) {
    Parsed p("a = 1979-05-27T07:32:00Z\n[t]\nb = 1\nc = [1, 2]\n");
    ASSERT_EQ(p.st, YEPTRIS_OK);
    ASSERT_NE(p.doc, nullptr);
    YeptrisDocument doc = (YeptrisDocument)p.doc;
    EXPECT_EQ(yeptris_document_count(doc), 1u);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(yeptris_node_map_count(root), 2u);
    YeptrisNode a = yeptris_node_map_get(root, "a", 1);
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(yeptris_node_kind(a), YEPTRIS_NODE_SCALAR);
    EXPECT_EQ(yeptris_node_style(a), YEPTRIS_STYLE_PLAIN);
    size_t tlen = 0;
    const char* tag = yeptris_node_tag(a, &tlen);
    EXPECT_EQ(std::string(tag ? tag : "", tlen), kODT);
    size_t vlen = 0;
    const char* val = yeptris_node_value(a, &vlen);
    EXPECT_EQ(std::string(val ? val : "", vlen), "1979-05-27T07:32:00Z");
    YeptrisNode t = yeptris_node_map_get(root, "t", 1);
    ASSERT_NE(t, nullptr);
    EXPECT_EQ(yeptris_node_kind(t), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(yeptris_node_map_count(t), 2u);
    YeptrisNode c = yeptris_node_map_get(t, "c", 1);
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(yeptris_node_kind(c), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(c), 2u);
}

} // namespace
