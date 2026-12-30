// test_json5.cpp — JSON5 1.0 parse face (#2000). Pins the grammar ledger
// and representation ledger in yeptris/json5.h: comments, trailing
// commas, single/double-quoted strings and every ES5.1 escape plus the
// \u{H...} extension, line continuations, ECMAScript 5.1 IdentifierName
// keys, decimal/hex/non-finite numbers, the JSON5 whitespace set, the
// DOM shapes (keys as double-quoted STR scalars, source-styled string
// values, normalized numbers, .inf/-.inf/.nan non-finite words,
// containers with flow=1), the JSON/YAML emit spellings, node-for-node
// differential parity with yeptris_parse_json on plain JSON, the
// official json5-tests vectors, and the diagnostics/depth/UTF-8 gates.
#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <yeptris.h>
#include <yeptris/json.h>

#include "doc.h"
#include "dom/dom.h"

namespace {

struct Parsed {
    std::string owned; // the source bytes: the document borrows them
    yeptris_document* doc = nullptr;
    YeptrisStatus st = YEPTRIS_OK;
    uint32_t line = 0, col = 0;
    std::string msg;

    explicit Parsed(const std::string& src) : owned(src) {
        doc = (yeptris_document*)yeptris_json5_parse(owned.data(), owned.size(), &st);
        if (doc == nullptr) {
            const char* m = yeptris_last_error(&line, &col);
            msg = m ? m : "";
        }
    }
    Parsed(const std::string& src, const yeptris_json5_options& opts) : owned(src) {
        doc = (yeptris_document*)yeptris_json5_parse_ex(owned.data(), owned.size(), &opts, &st);
        if (doc == nullptr) {
            const char* m = yeptris_last_error(&line, &col);
            msg = m ? m : "";
        }
    }
    ~Parsed() {
        yeptris_document_free((YeptrisDocument)doc);
    }
    Parsed(const Parsed&) = delete;
    Parsed& operator=(const Parsed&) = delete;

    bool ok() const {
        return doc != nullptr && st == YEPTRIS_OK;
    }
    yep_dom* dom() {
        return yep_doc_dom(doc);
    }
    uint32_t root() {
        return dom()->docs[0];
    }
    const yep_dnode* n(uint32_t id) {
        return &dom()->nodes[id];
    }
    std::string value(uint32_t id) {
        yep_view v = yep_dom_view(dom(), dom()->nodes[id].value);
        return std::string(v.p ? v.p : "", v.len);
    }
    const yep_dnode* rootn() {
        return n(root());
    }
    YeptrisDocument handle() {
        return (YeptrisDocument)doc;
    }
};

std::string val_of(const yep_dom* d, uint32_t id) {
    yep_view v = yep_dom_view(d, d->nodes[id].value);
    return std::string(v.p ? v.p : "", v.len);
}

uint32_t map_get(const yep_dom* d, uint32_t map, const std::string& key) {
    if (map >= d->ncount || d->nodes[map].kind != YEP_DOM_MAPPING) {
        return UINT32_MAX;
    }
    uint32_t c = d->nodes[map].first_child;
    while (c != UINT32_MAX) {
        uint32_t v = d->nodes[c].next_sibling;
        if (val_of(d, c) == key) {
            return v;
        }
        if (v == UINT32_MAX) {
            break;
        }
        c = d->nodes[v].next_sibling;
    }
    return UINT32_MAX;
}

uint32_t seq_at(const yep_dom* d, uint32_t seq, size_t index) {
    if (seq >= d->ncount || d->nodes[seq].kind != YEP_DOM_SEQUENCE) {
        return UINT32_MAX;
    }
    uint32_t c = d->nodes[seq].first_child;
    for (size_t k = 0; k < index && c != UINT32_MAX; k++) {
        c = d->nodes[c].next_sibling;
    }
    return c;
}

::testing::AssertionResult parses(const std::string& src) {
    Parsed p(src);
    if (p.ok()) {
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure() << "rejected JSON5 [" << src << "]: " << p.msg;
}

::testing::AssertionResult rejects(const std::string& src) {
    Parsed p(src);
    if (p.doc == nullptr && p.st == YEPTRIS_ERROR_PARSE) {
        return ::testing::AssertionSuccess();
    }
    if (p.doc != nullptr) {
        return ::testing::AssertionFailure() << "accepted invalid JSON5 [" << src << "]";
    }
    return ::testing::AssertionFailure()
           << "expected PARSE for [" << src << "], got status " << (int)p.st << ": " << p.msg;
}

// A root scalar node: tag, normalized text, plain/implicit/clean facts.
void expect_scalar(const std::string& src, uint8_t tag, const std::string& text) {
    Parsed p(src);
    ASSERT_TRUE(p.ok()) << "[" << src << "]: " << p.msg;
    ASSERT_EQ(p.rootn()->kind, YEP_DOM_SCALAR) << "[" << src << "]";
    EXPECT_EQ(p.rootn()->tag_id, tag) << "[" << src << "]";
    EXPECT_EQ(p.value(p.root()), text) << "[" << src << "]";
    EXPECT_EQ(p.rootn()->style, YEP_STYLE_PLAIN) << "[" << src << "]";
    EXPECT_EQ(p.rootn()->implicit, 1) << "[" << src << "]";
    EXPECT_EQ(p.rootn()->json_clean, 1) << "[" << src << "]";
}

// A string literal as the value under key "k": decoded bytes and style.
void expect_str(const std::string& lit, const std::string& expected, uint8_t style) {
    Parsed p("{\"k\": " + lit + "}");
    ASSERT_TRUE(p.ok()) << "[" << lit << "]: " << p.msg;
    uint32_t v = map_get(p.dom(), p.root(), "k");
    ASSERT_NE(v, UINT32_MAX) << "[" << lit << "]";
    EXPECT_EQ(p.n(v)->kind, YEP_DOM_SCALAR) << "[" << lit << "]";
    EXPECT_EQ(p.n(v)->tag_id, (uint8_t)YEPTRIS_TAG_STR) << "[" << lit << "]";
    EXPECT_EQ(p.n(v)->style, style) << "[" << lit << "]";
    EXPECT_EQ(p.value(v), expected) << "[" << lit << "]";
}

void expect_str_reject(const std::string& lit) {
    EXPECT_TRUE(rejects("{\"k\": " + lit + "}")) << "as a value: " << lit;
}

// A member written with an unquoted identifier name: decoded key present.
void expect_key(const std::string& member, const std::string& decoded) {
    Parsed p("{" + member + ": 1}");
    ASSERT_TRUE(p.ok()) << "[" << member << "]: " << p.msg;
    uint32_t v = map_get(p.dom(), p.root(), decoded);
    ASSERT_NE(v, UINT32_MAX) << "[" << member << "] -> key '" << decoded << "'";
    EXPECT_EQ(p.value(v), "1") << "[" << member << "]";
    // every mapping key is a double-quoted tag-STR scalar
    uint32_t k = p.n(p.root())->first_child;
    ASSERT_NE(k, UINT32_MAX);
    EXPECT_EQ(p.n(k)->kind, YEP_DOM_SCALAR);
    EXPECT_EQ(p.n(k)->tag_id, (uint8_t)YEPTRIS_TAG_STR);
    EXPECT_EQ(p.n(k)->style, YEP_STYLE_DOUBLE_QUOTED);
    EXPECT_EQ(p.value(k), decoded);
}

void expect_key_reject(const std::string& member) {
    EXPECT_TRUE(rejects("{" + member + ": 1}")) << "member: " << member;
}

// Serializes the document to strict JSON and proves yeptris_parse_json
// accepts the bytes (every accepted JSON5 input emits valid JSON).
void expect_json_roundtrip(const std::string& src, const std::string& key, const std::string& val,
                           const std::string& compact = "") {
    Parsed p(src);
    ASSERT_TRUE(p.ok()) << "[" << src << "]: " << p.msg;
    size_t len = 0;
    char* out = yeptris_serialize_json_ex(p.handle(), &len, 1);
    ASSERT_NE(out, nullptr) << "[" << src << "]";
    std::string json(out, len);
    free(out);
    if (!compact.empty()) {
        EXPECT_EQ(json, compact) << "[" << src << "]";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument jd = yeptris_parse_json(json.data(), json.size(), &st);
    ASSERT_NE(jd, nullptr) << "[" << src << "] emits invalid JSON [" << json
                           << "]: " << yeptris_last_error(nullptr, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(jd, 0);
    ASSERT_NE(root, nullptr);
    YeptrisNode v = yeptris_node_map_get(root, key.data(), key.size());
    ASSERT_NE(v, nullptr) << "[" << src << "] key " << key;
    size_t vl = 0;
    const char* vt = yeptris_node_value(v, &vl);
    EXPECT_EQ(std::string(vt ? vt : "", vl), val) << "[" << src << "]";
    yeptris_document_free(jd);
}

// Node-for-node DOM equality between yeptris_json5_parse and
// yeptris_parse_json for a strict-JSON source.
void expect_same_dom(const std::string& src) {
    Parsed j5(src);
    ASSERT_TRUE(j5.ok()) << "[" << src << "]: " << j5.msg;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument jd = yeptris_parse_json(src.data(), src.size(), &st);
    ASSERT_NE(jd, nullptr) << "[" << src
                           << "]: parse_json: " << yeptris_last_error(nullptr, nullptr);
    ASSERT_EQ(st, YEPTRIS_OK);
    yep_dom* dj = yep_doc_dom((yeptris_document*)jd);
    yep_dom* d5 = j5.dom();
    ASSERT_EQ(dj->dcount, d5->dcount) << "[" << src << "]";
    ASSERT_EQ(dj->dcount, 1u) << "[" << src << "]";
    ASSERT_EQ(dj->ncount, d5->ncount) << "[" << src << "]";
    EXPECT_EQ(dj->docs[0], d5->docs[0]) << "[" << src << "]";
    for (uint32_t id = 0; id < dj->ncount; id++) {
        const yep_dnode* a = &dj->nodes[id];
        const yep_dnode* b = &d5->nodes[id];
        EXPECT_EQ(a->kind, b->kind) << "[" << src << "] node " << id;
        EXPECT_EQ(a->style, b->style) << "[" << src << "] node " << id;
        EXPECT_EQ(a->flow, b->flow) << "[" << src << "] node " << id;
        EXPECT_EQ(a->implicit, b->implicit) << "[" << src << "] node " << id;
        EXPECT_EQ(a->tag_id, b->tag_id) << "[" << src << "] node " << id;
        EXPECT_EQ(a->count, b->count) << "[" << src << "] node " << id;
        // json_clean is the parse-time string fact: the strict JSON tape
        // route leaves it 0 on numbers/literals (its emit never reads it
        // there), so the parity check pins it on string nodes only
        if (a->tag_id == (uint8_t)YEPTRIS_TAG_STR) {
            EXPECT_EQ(a->json_clean, b->json_clean) << "[" << src << "] node " << id;
        }
        yep_view av = yep_dom_view(dj, a->value);
        yep_view bv = yep_dom_view(d5, b->value);
        EXPECT_EQ(std::string(av.p ? av.p : "", av.len), std::string(bv.p ? bv.p : "", bv.len))
            << "[" << src << "] node " << id;
        yep_view at = yep_dom_view(dj, a->tag);
        yep_view bt = yep_dom_view(d5, b->tag);
        EXPECT_EQ(std::string(at.p ? at.p : "", at.len), std::string(bt.p ? bt.p : "", bt.len))
            << "[" << src << "] node " << id;
        yep_view aa = yep_dom_view(dj, a->anchor);
        yep_view ba = yep_dom_view(d5, b->anchor);
        EXPECT_EQ(std::string(aa.p ? aa.p : "", aa.len), std::string(ba.p ? ba.p : "", ba.len))
            << "[" << src << "] node " << id;
        uint32_t ca = a->first_child;
        uint32_t cb = b->first_child;
        while (ca != UINT32_MAX || cb != UINT32_MAX) {
            ASSERT_NE(ca, UINT32_MAX) << "[" << src << "] node " << id << " child chain";
            ASSERT_NE(cb, UINT32_MAX) << "[" << src << "] node " << id << " child chain";
            EXPECT_EQ(ca, cb) << "[" << src << "] node " << id << " child";
            ca = dj->nodes[ca].next_sibling;
            cb = d5->nodes[cb].next_sibling;
        }
    }
    size_t la = 0, lb = 0;
    char* ja = yeptris_serialize_json(jd, &la);
    char* jb = yeptris_serialize_json(j5.handle(), &lb);
    ASSERT_NE(ja, nullptr) << "[" << src << "]";
    ASSERT_NE(jb, nullptr) << "[" << src << "]";
    EXPECT_EQ(std::string(ja, la), std::string(jb, lb)) << "[" << src << "]";
    free(ja);
    free(jb);
    char* ca = yeptris_serialize_json_ex(jd, &la, 1);
    char* cb2 = yeptris_serialize_json_ex(j5.handle(), &lb, 1);
    ASSERT_NE(ca, nullptr) << "[" << src << "]";
    ASSERT_NE(cb2, nullptr) << "[" << src << "]";
    EXPECT_EQ(std::string(ca, la), std::string(cb2, lb)) << "[" << src << "] compact";
    free(ca);
    free(cb2);
    yeptris_document_free(jd);
}

// ---- spec examples ---------------------------------------------------

TEST(Json5, SpecShortExample) {
    const std::string src = R"j5({
  // comments
  unquoted: 'and you can quote me on that',
  singleQuotes: 'I can use "double quotes" here',
  lineBreaks: "Look, Mom! \
No \\n's!",
  hexadecimal: 0xdecaf,
  leadingDecimalPoint: .8675309, andTrailing: 8675309.,
  positiveSign: +1,
  trailingComma: 'in objects', andIn: ['arrays',],
  "backwardsCompatible": "with JSON",
})j5";
    Parsed p(src);
    ASSERT_TRUE(p.ok()) << p.msg;
    yep_dom* d = p.dom();
    uint32_t r = p.root();
    ASSERT_EQ(p.n(r)->kind, YEP_DOM_MAPPING);
    EXPECT_EQ(p.n(r)->flow, 1);
    EXPECT_EQ(p.n(r)->count, 20u);

    auto v = [&](const char* k) { return map_get(d, r, k); };
    ASSERT_NE(v("unquoted"), UINT32_MAX);
    EXPECT_EQ(p.value(v("unquoted")), "and you can quote me on that");
    EXPECT_EQ(p.n(v("unquoted"))->style, YEP_STYLE_SINGLE_QUOTED);
    ASSERT_NE(v("singleQuotes"), UINT32_MAX);
    EXPECT_EQ(p.value(v("singleQuotes")), "I can use \"double quotes\" here");
    EXPECT_EQ(p.n(v("singleQuotes"))->style, YEP_STYLE_SINGLE_QUOTED);
    ASSERT_NE(v("lineBreaks"), UINT32_MAX);
    EXPECT_EQ(p.value(v("lineBreaks")), "Look, Mom! No \\n's!");
    EXPECT_EQ(p.n(v("lineBreaks"))->style, YEP_STYLE_DOUBLE_QUOTED);
    ASSERT_NE(v("hexadecimal"), UINT32_MAX);
    EXPECT_EQ(p.value(v("hexadecimal")), "912559");
    EXPECT_EQ(p.n(v("hexadecimal"))->tag_id, (uint8_t)YEPTRIS_TAG_INT);
    ASSERT_NE(v("leadingDecimalPoint"), UINT32_MAX);
    EXPECT_EQ(p.value(v("leadingDecimalPoint")), "0.8675309");
    EXPECT_EQ(p.n(v("leadingDecimalPoint"))->tag_id, (uint8_t)YEPTRIS_TAG_FLOAT);
    ASSERT_NE(v("andTrailing"), UINT32_MAX);
    EXPECT_EQ(p.value(v("andTrailing")), "8675309.0");
    EXPECT_EQ(p.n(v("andTrailing"))->tag_id, (uint8_t)YEPTRIS_TAG_FLOAT);
    ASSERT_NE(v("positiveSign"), UINT32_MAX);
    EXPECT_EQ(p.value(v("positiveSign")), "1");
    EXPECT_EQ(p.n(v("positiveSign"))->tag_id, (uint8_t)YEPTRIS_TAG_INT);
    ASSERT_NE(v("trailingComma"), UINT32_MAX);
    EXPECT_EQ(p.value(v("trailingComma")), "in objects");
    uint32_t arr = v("andIn");
    ASSERT_NE(arr, UINT32_MAX);
    EXPECT_EQ(p.n(arr)->kind, YEP_DOM_SEQUENCE);
    EXPECT_EQ(p.n(arr)->count, 1u);
    EXPECT_EQ(p.value(seq_at(d, arr, 0)), "arrays");
    ASSERT_NE(v("backwardsCompatible"), UINT32_MAX);
    EXPECT_EQ(p.value(v("backwardsCompatible")), "with JSON");
    EXPECT_EQ(p.n(v("backwardsCompatible"))->style, YEP_STYLE_DOUBLE_QUOTED);
}

TEST(Json5, SpecObjectAndArrayExamples) {
    EXPECT_TRUE(parses("{}"));
    EXPECT_TRUE(parses("[]"));
    EXPECT_TRUE(parses("{\n    width: 1920,\n    height: 1080,\n}"));
    EXPECT_TRUE(parses("{\n    image: {\n        width: 1920,\n        height: 1080,\n"
                       "        'aspect-ratio': '16:9',\n    }\n}"));
    EXPECT_TRUE(parses("[\n    { name: 'Joe', age: 27 },\n    { name: 'Jane', age: 32 },\n]"));
    EXPECT_TRUE(parses("[\n    [1, true, 'three'],\n    [4, \"five\", 0x6],\n]"));

    Parsed p("{ image: { 'aspect-ratio': '16:9' } }");
    ASSERT_TRUE(p.ok()) << p.msg;
    uint32_t img = map_get(p.dom(), p.root(), "image");
    ASSERT_NE(img, UINT32_MAX);
    uint32_t ar = map_get(p.dom(), img, "aspect-ratio");
    ASSERT_NE(ar, UINT32_MAX);
    EXPECT_EQ(p.value(ar), "16:9");
    // a single-quoted key normalizes to the double-quoted key style
    uint32_t k = p.n(img)->first_child;
    EXPECT_EQ(p.n(k)->style, YEP_STYLE_DOUBLE_QUOTED);
    EXPECT_EQ(p.value(k), "aspect-ratio");
}

TEST(Json5, SpecNumberExamples) {
    EXPECT_TRUE(parses("{ integer: 123, withFractionPart: 123.456, onlyFractionPart: .456, "
                       "withExponent: 123e-456, }"));
    EXPECT_TRUE(parses("{ positiveHex: 0xdecaf, negativeHex: -0xC0FFEE, }"));
    EXPECT_TRUE(parses("{ positiveInfinity: Infinity, negativeInfinity: -Infinity, "
                       "notANumber: NaN, }"));

    Parsed p("{ integer: 123, withFractionPart: 123.456, onlyFractionPart: .456, "
             "withExponent: 123e-456 }");
    ASSERT_TRUE(p.ok()) << p.msg;
    EXPECT_EQ(p.value(map_get(p.dom(), p.root(), "integer")), "123");
    EXPECT_EQ(p.n(map_get(p.dom(), p.root(), "integer"))->tag_id, (uint8_t)YEPTRIS_TAG_INT);
    EXPECT_EQ(p.value(map_get(p.dom(), p.root(), "withFractionPart")), "123.456");
    EXPECT_EQ(p.value(map_get(p.dom(), p.root(), "onlyFractionPart")), "0.456");
    EXPECT_EQ(p.value(map_get(p.dom(), p.root(), "withExponent")), "123e-456");
    EXPECT_EQ(p.n(map_get(p.dom(), p.root(), "withExponent"))->tag_id, (uint8_t)YEPTRIS_TAG_FLOAT);
}

TEST(Json5, SpecStringExamples) {
    const uint8_t sq = YEP_STYLE_SINGLE_QUOTED;
    // §5.1 escapes: '\x5C' and '\u005C' are the same character as '\\'
    expect_str(R"j5('\x5C')j5", "\\", sq);
    expect_str(R"j5('\u005C')j5", "\\", sq);
    expect_str(R"j5('\\')j5", "\\", sq);
    // 🎼 U+1F3BC as a UTF-16 surrogate pair and as the braced extension
    expect_str(R"j5('\uD83C\uDFBC')j5", "\xF0\x9F\x8E\xBC", sq);
    expect_str(R"j5('\u{1F3BC}')j5", "\xF0\x9F\x8E\xBC", sq);
    // line continuation (Example 4)
    expect_str(R"j5('Lorem ipsum dolor sit amet, \
consectetur adipiscing elit.')j5",
               "Lorem ipsum dolor sit amet, consectetur adipiscing elit.", sq);
    // other characters after a backslash are themselves (Example 5)
    expect_str(R"j5('\A\C\/\D\C')j5", "AC/DC", sq);
}

// ---- comments --------------------------------------------------------

TEST(Json5, Comments) {
    EXPECT_TRUE(parses("// leading line comment\n1"));
    EXPECT_TRUE(parses("1 // trailing line comment"));
    EXPECT_TRUE(parses("1 // trailing without newline"));
    EXPECT_TRUE(parses("/* block */ 1 /* after */"));
    EXPECT_TRUE(parses("/**\n * JavaDoc-like\n * with asterisks\n * Like this:\n **/\ntrue"));
    EXPECT_TRUE(parses("true\n/*/* not nested; closes at the first */\n"));
    EXPECT_TRUE(parses("/* \"quotes\" } ] \\ ' in a comment */ [1]"));
    EXPECT_TRUE(parses("{/*a*/x/*b*/:/*c*/1/*d*/,/*e*/y/*f*/:/*g*/2/*h*/}"));
    EXPECT_TRUE(parses("true\n/* end of file comment without newline */"));
    EXPECT_TRUE(parses("// comment terminated by LS\xE2\x80\xA8[1]"));
    EXPECT_TRUE(parses("// comment terminated by PS\xE2\x80\xA9[1]"));
    // a single line comment does not end at NEL (U+0085 is not a
    // LineTerminator in ES5.1) — so the NEL sits inside the comment
    EXPECT_TRUE(parses("// NEL \xC2\x85 stays in the comment\n1"));
    // CR, CRLF, LF comment terminators
    EXPECT_TRUE(parses("{\r    // comment\r}\r"));
    EXPECT_TRUE(parses("{\r\n    // comment\r\n}\r\n"));
    EXPECT_TRUE(parses("{\n    // comment\n}\n"));

    // comments alone are not a value
    EXPECT_TRUE(rejects(""));
    EXPECT_TRUE(rejects("// only a comment"));
    EXPECT_TRUE(rejects("/* only a comment */"));
    // unterminated block comment, before and after the root value
    EXPECT_TRUE(rejects("/* unterminated"));
    EXPECT_TRUE(rejects("true\n/* unterminated"));
    EXPECT_TRUE(rejects("[1, /* unterminated"));
    // a comment may not split a token
    EXPECT_TRUE(rejects("1/*c*/2"));
    EXPECT_TRUE(rejects("[-/*c*/1]"));
    EXPECT_TRUE(rejects("[+/*c*/Infinity]"));
    EXPECT_TRUE(rejects("{\"a\"/*c*/1}"));

    // comments do not affect the value tree
    Parsed p("/*lead*/ // line\n{ // m\n a: 1, /* mid */ b: [2, /* e */ 3] // t\n} // after");
    ASSERT_TRUE(p.ok()) << p.msg;
    EXPECT_EQ(p.value(map_get(p.dom(), p.root(), "a")), "1");
    uint32_t b = map_get(p.dom(), p.root(), "b");
    ASSERT_NE(b, UINT32_MAX);
    EXPECT_EQ(p.n(b)->count, 2u);
    EXPECT_EQ(p.value(seq_at(p.dom(), b, 1)), "3");
}

// ---- trailing commas -------------------------------------------------

TEST(Json5, TrailingCommas) {
    EXPECT_TRUE(parses("{\"foo\": \"bar\",}"));
    EXPECT_TRUE(parses("[\n    null,\n]"));
    EXPECT_TRUE(parses("{a: 1,}"));
    EXPECT_TRUE(parses("[1,]"));
    EXPECT_TRUE(parses("[1, 2, ]"));
    EXPECT_TRUE(parses("{}"));
    EXPECT_TRUE(parses("[]"));

    EXPECT_TRUE(rejects("{,}"));
    EXPECT_TRUE(rejects("[,]"));
    EXPECT_TRUE(rejects("[\n    ,\n]"));
    EXPECT_TRUE(rejects("[\n    ,null\n]"));
    EXPECT_TRUE(rejects("{,\"foo\": \"bar\"}"));
    EXPECT_TRUE(rejects("[1,,]"));
    EXPECT_TRUE(rejects("[1,,2]"));
    EXPECT_TRUE(rejects("{a: 1,,}"));
    EXPECT_TRUE(rejects("{a: 1,,b: 2}"));
    EXPECT_TRUE(rejects("[1,2,,]"));

    // the comma still separates members; no-comma forms reject
    EXPECT_TRUE(rejects("[\n    true\n    false\n]"));
    EXPECT_TRUE(rejects("{\n    \"foo\": \"bar\"\n    \"hello\": \"world\"\n}"));
    EXPECT_TRUE(rejects("{a: 1 b: 2}"));

    Parsed p("[1, 2,]");
    ASSERT_TRUE(p.ok()) << p.msg;
    EXPECT_EQ(p.n(p.root())->count, 2u);
    EXPECT_EQ(p.value(seq_at(p.dom(), p.root(), 1)), "2");
}

// ---- strings and escapes --------------------------------------------

TEST(Json5, StringQuotes) {
    expect_str(R"j5('single')j5", "single", YEP_STYLE_SINGLE_QUOTED);
    expect_str(R"j5("double")j5", "double", YEP_STYLE_DOUBLE_QUOTED);
    expect_str(R"j5('')j5", "", YEP_STYLE_SINGLE_QUOTED);
    expect_str(R"j5("")j5", "", YEP_STYLE_DOUBLE_QUOTED);
    expect_str(R"j5('I can\'t wait')j5", "I can't wait", YEP_STYLE_SINGLE_QUOTED);
    expect_str(R"j5('say "hi"')j5", "say \"hi\"", YEP_STYLE_SINGLE_QUOTED);
    expect_str(R"j5("it's")j5", "it's", YEP_STYLE_DOUBLE_QUOTED);
    expect_str(R"j5('\'')j5", "'", YEP_STYLE_SINGLE_QUOTED);
    expect_str(R"j5("\'")j5", "'", YEP_STYLE_DOUBLE_QUOTED);
    expect_str(R"j5("'")j5", "'", YEP_STYLE_DOUBLE_QUOTED);
    expect_str(R"j5("\"")j5", "\"", YEP_STYLE_DOUBLE_QUOTED);
    expect_str(R"j5("This /* block comment */ isn't really a block comment.")j5",
               "This /* block comment */ isn't really a block comment.", YEP_STYLE_DOUBLE_QUOTED);
    expect_str(R"j5("This inline comment // isn't really an inline comment.")j5",
               "This inline comment // isn't really an inline comment.", YEP_STYLE_DOUBLE_QUOTED);

    // unterminated and raw line terminators
    expect_str_reject("\"unterminated");
    expect_str_reject("'unterminated");
    expect_str_reject("\"foo\nbar\"\n");
    expect_str_reject("'foo\nbar'");
    expect_str_reject("\"foo\rbar\"");
    expect_str_reject("'foo\rbar'");
    // a quote of the other kind does not terminate the string
    expect_str_reject("\"abc'");
    expect_str_reject("'abc\"");
}

TEST(Json5, StringEscapes) {
    const uint8_t sq = YEP_STYLE_SINGLE_QUOTED;
    // the ES5.1 single-character escapes (Table 4)
    expect_str(R"j5('\'')j5", "'", sq);
    expect_str(R"j5('\"')j5", "\"", sq);
    expect_str(R"j5('\\')j5", "\\", sq);
    expect_str(R"j5('\b')j5", std::string("\b"), sq);
    expect_str(R"j5('\f')j5", std::string("\f"), sq);
    expect_str(R"j5('\n')j5", std::string("\n"), sq);
    expect_str(R"j5('\r')j5", std::string("\r"), sq);
    expect_str(R"j5('\t')j5", std::string("\t"), sq);
    expect_str(R"j5('\v')j5", std::string("\v"), sq);
    // \0 is NUL, but not before a decimal digit
    expect_str(R"j5('\0')j5", std::string("\0", 1), sq);
    expect_str(R"j5('\0a')j5", std::string("\0a", 2), sq);
    expect_str(R"j5('\0.')j5", std::string("\0.", 2), sq);
    // \xHH
    expect_str(R"j5('\x41')j5", "A", sq);
    expect_str(R"j5('\x5c')j5", "\\", sq);
    expect_str(R"j5('\x00')j5", std::string("\0", 1), sq);
    expect_str(R"j5('\xe9')j5", "\xC3\xA9", sq);
    expect_str(R"j5('\xFF')j5", "\xC3\xBF", sq);
    // \uXXXX
    expect_str(R"j5('\u0041')j5", "A", sq);
    expect_str(R"j5('\u00e9')j5", "\xC3\xA9", sq);
    expect_str(R"j5('\u03A3')j5", "\xCE\xA3", sq);
    expect_str(R"j5('\u0000')j5", std::string("\0", 1), sq);
    expect_str(R"j5('\uD83C\uDFBC')j5", "\xF0\x9F\x8E\xBC", sq);
    // the documented \u{H...} extension (ECMAScript 2015 code-point escape)
    expect_str(R"j5('\u{41}')j5", "A", sq);
    expect_str(R"j5('\u{1F3BC}')j5", "\xF0\x9F\x8E\xBC", sq);
    expect_str(R"j5('\u{00000041}')j5", "A", sq);
    expect_str(R"j5('\u{10FFFF}')j5", "\xF4\x8F\xBF\xBF", sq);
    expect_str(R"j5('\u{0}')j5", std::string("\0", 1), sq);
    // NonEscapeCharacter: an escaped ordinary character is itself
    expect_str(R"j5('\A\C\/\D\C')j5", "AC/DC", sq);
    expect_str(R"j5('\/')j5", "/", sq);
    expect_str(R"j5('\z')j5", "z", sq);
    expect_str(R"j5('\ ')j5", " ", sq);
    expect_str(R"j5('\é')j5", "\xC3\xA9", sq);

    // rejects: octal escapes, malformed \x / \u, lone surrogates
    expect_str_reject(R"j5('\1')j5");
    expect_str_reject(R"j5('\9')j5");
    expect_str_reject(R"j5('\01')j5");
    expect_str_reject(R"j5('\08')j5");
    expect_str_reject(R"j5('\012')j5");
    expect_str_reject(R"j5('\x')j5");
    expect_str_reject(R"j5('\x4')j5");
    expect_str_reject(R"j5('\xGG')j5");
    expect_str_reject(R"j5('\x4G')j5");
    expect_str_reject(R"j5('\u')j5");
    expect_str_reject(R"j5('\u00')j5");
    expect_str_reject(R"j5('\u00G0')j5");
    expect_str_reject(R"j5('\uD800')j5");
    expect_str_reject(R"j5('\uDFFF')j5");
    expect_str_reject(R"j5('\uD83C')j5");
    expect_str_reject(R"j5('\uD83C\u0041')j5");
    expect_str_reject(R"j5('\uD83C\uD83C')j5");
    expect_str_reject(R"j5('\uDFBC\uD83C')j5");
    expect_str_reject(R"j5('abc\)j5");
    expect_str_reject(R"j5('\u{}')j5");
    expect_str_reject(R"j5('\u{G}')j5");
    expect_str_reject(R"j5('\u{110000}')j5");
    expect_str_reject(R"j5('\u{10FFFFF}')j5");
    expect_str_reject(R"j5('\u{D800}')j5");
    expect_str_reject(R"j5('\u{DFFF}')j5");
    expect_str_reject(R"j5('\u{41')j5");
    expect_str_reject(R"j5('\u41}')j5");
}

TEST(Json5, StringLineContinuations) {
    const uint8_t sq = YEP_STYLE_SINGLE_QUOTED;
    // \ + LF, CR, CRLF, LS, PS all vanish
    expect_str("'line 1 \\\nline 2'", "line 1 line 2", sq);
    expect_str("'line 1 \\\rline 2'", "line 1 line 2", sq);
    expect_str("'line 1 \\\r\nline 2'", "line 1 line 2", sq);
    expect_str("'line 1 \\\xE2\x80\xA8line 2'", "line 1 line 2", sq);
    expect_str("'line 1 \\\xE2\x80\xA9line 2'", "line 1 line 2", sq);
    expect_str("'hello\\\n world'", "hello world", sq);
    // indentation on the continued line is content
    expect_str("'a\\\n  b'", "a  b", sq);
    // a continuation-only string decodes to the empty string
    expect_str("'\\\n'", "", sq);

    // raw LS/PS are allowed in strings (JSON5 §5.2), raw LF/CR are not
    expect_str("'a\xE2\x80\xA8"
               "b'",
               "a\xE2\x80\xA8"
               "b",
               sq);
    expect_str("'a\xE2\x80\xA9"
               "b'",
               "a\xE2\x80\xA9"
               "b",
               sq);
    // raw control characters other than LF/CR are SourceCharacter content
    expect_str("'a\tb'", "a\tb", sq);
    expect_str("'a\x0B"
               "b\x0C"
               "c'",
               "a\x0B"
               "b\x0C"
               "c",
               sq);
    {
        std::string lit("'a");
        lit.push_back('\0');
        lit += "b'";
        Parsed p("{\"k\": " + lit + "}");
        ASSERT_TRUE(p.ok()) << p.msg;
        uint32_t v = map_get(p.dom(), p.root(), "k");
        ASSERT_NE(v, UINT32_MAX);
        EXPECT_EQ(p.value(v), std::string("a\0b", 3));
        EXPECT_EQ(p.n(v)->json_clean, 0) << "raw NUL must not be json_clean";
    }
}

// ---- identifier member names ----------------------------------------

TEST(Json5, IdentifierKeys) {
    // json5-tests objects/unquoted-keys.json5 and reserved words
    EXPECT_TRUE(parses(R"j5({
    hello: "world",
    _: "underscore",
    $: "dollar sign",
    one1: "numerals",
    _$_: "multiple symbols",
    $_$hello123world_$_: "mixed"
})j5"));
    EXPECT_TRUE(parses("{\n    while: true\n}"));
    expect_key("true", "true");
    expect_key("false", "false");
    expect_key("null", "null");
    expect_key("if", "if");
    expect_key("var", "var");
    expect_key("Infinity", "Infinity");
    expect_key("NaN", "NaN");
    expect_key("$", "$");
    expect_key("_", "_");
    expect_key("a0", "a0");
    expect_key("_0$", "_0$");

    // non-ASCII letters (Unicode categories Lu/Ll/Lo), raw UTF-8
    expect_key("\xC3\xBCml\xC3\xA5\xC3\xBBt", "\xC3\xBCml\xC3\xA5\xC3\xBBt");
    expect_key("\xCE\xA3", "\xCE\xA3");
    expect_key("\xE4\xB8\xAD", "\xE4\xB8\xAD");
    // U+1D49C MATHEMATICAL FRAKTUR CAPITAL A (Lu, astral)
    expect_key("\xF0\x9D\x92\x9C", "\xF0\x9D\x92\x9C");
    // combining mark (Mn), ZWNJ/ZWJ, connector punctuation (Pc) parts
    expect_key("e\xCC\x81", "e\xCC\x81");
    expect_key("a\xE2\x80\x8C"
               "b",
               "a\xE2\x80\x8C"
               "b");
    expect_key("a\xE2\x80\x8D"
               "b",
               "a\xE2\x80\x8D"
               "b");
    expect_key("a\xE2\x80\xBF"
               "b",
               "a\xE2\x80\xBF"
               "b");

    // \uXXXX escapes decode in identifier names
    expect_key(R"j5(\u0061)j5", "a");
    expect_key(R"j5(sig\u03A3ma)j5", "sig\xCE\xA3ma");
    expect_key(R"j5(\u0024\u005F)j5", "$_");
    expect_key(R"j5(a\u0030)j5", "a0");
    // \u{H...} extension in identifier names
    expect_key(R"j5(\u{61}\u{62}c)j5", "abc");

    // rejects: non-IdentifierName spellings
    expect_key_reject("10twenty");
    expect_key_reject("multi-word");
    expect_key_reject("1");
    expect_key_reject("1abc");
    expect_key_reject(".a");
    expect_key_reject("-a");
    expect_key_reject("+a");
    expect_key_reject("a.b");
    expect_key_reject("a!");
    expect_key_reject("a b");
    expect_key_reject("\xC2\xA7x");        // § (Po)
    expect_key_reject("\xF0\x9F\x99\x88"); // emoji (So)
    expect_key_reject("\xCC\x81"
                      "a");                // a combining mark cannot start
    expect_key_reject(R"j5(\u0031abc)j5"); // escape decodes to a digit
    expect_key_reject(R"j5(a\u002Db)j5");  // escape decodes to '-'
    expect_key_reject(R"j5(a\u0020b)j5");  // escape decodes to a space
    expect_key_reject(R"j5(\uD800)j5");    // surrogate escape
    expect_key_reject(R"j5(a\q)j5");       // a backslash that is not \u
}

TEST(Json5, LiteralsAndRejectedIdentifiers) {
    Parsed p("[true, false, null, Infinity, NaN]");
    ASSERT_TRUE(p.ok()) << p.msg;
    uint32_t r = p.root();
    ASSERT_EQ(p.n(r)->count, 5u);
    EXPECT_EQ(p.value(seq_at(p.dom(), r, 0)), "true");
    EXPECT_EQ(p.n(seq_at(p.dom(), r, 0))->tag_id, (uint8_t)YEPTRIS_TAG_BOOL);
    EXPECT_EQ(p.value(seq_at(p.dom(), r, 1)), "false");
    EXPECT_EQ(p.n(seq_at(p.dom(), r, 1))->tag_id, (uint8_t)YEPTRIS_TAG_BOOL);
    EXPECT_EQ(p.value(seq_at(p.dom(), r, 2)), "null");
    EXPECT_EQ(p.n(seq_at(p.dom(), r, 2))->tag_id, (uint8_t)YEPTRIS_TAG_NULL);
    EXPECT_EQ(p.value(seq_at(p.dom(), r, 3)), ".inf");
    EXPECT_EQ(p.n(seq_at(p.dom(), r, 3))->tag_id, (uint8_t)YEPTRIS_TAG_FLOAT);
    EXPECT_EQ(p.value(seq_at(p.dom(), r, 4)), ".nan");
    EXPECT_EQ(p.n(seq_at(p.dom(), r, 4))->tag_id, (uint8_t)YEPTRIS_TAG_FLOAT);

    EXPECT_TRUE(rejects("True"));
    EXPECT_TRUE(rejects("False"));
    EXPECT_TRUE(rejects("NULL"));
    EXPECT_TRUE(rejects("undefined"));
    EXPECT_TRUE(rejects("nil"));
    EXPECT_TRUE(rejects("infinity"));
    EXPECT_TRUE(rejects("inf"));
    EXPECT_TRUE(rejects("nan"));
    EXPECT_TRUE(rejects("Infinityx"));
    EXPECT_TRUE(rejects("NaN1"));
    EXPECT_TRUE(rejects("truex"));
    EXPECT_TRUE(rejects("falsey"));
    EXPECT_TRUE(rejects("nullish"));
    EXPECT_TRUE(rejects("[true false]"));
    EXPECT_TRUE(rejects("[foo]"));
    EXPECT_TRUE(rejects("{\"a\": undefined}"));
    // value literals are spelled by their characters: escapes reject
    EXPECT_TRUE(rejects(R"j5(\u0074rue)j5"));
    EXPECT_TRUE(rejects(R"j5([\u0049nfinity])j5"));
    EXPECT_TRUE(rejects(R"j5([\u004e\u0061\u004e])j5"));
}

// ---- numbers ---------------------------------------------------------

TEST(Json5, DecimalNumbers) {
    const uint8_t I = YEPTRIS_TAG_INT;
    const uint8_t F = YEPTRIS_TAG_FLOAT;
    expect_scalar("0", I, "0");
    expect_scalar("-0", I, "-0");
    expect_scalar("+0", I, "0");
    expect_scalar("15", I, "15");
    expect_scalar("-15", I, "-15");
    expect_scalar("+15", I, "15");
    expect_scalar("1.2", F, "1.2");
    expect_scalar("-1.2", F, "-1.2");
    expect_scalar("+1.2", F, "1.2");
    expect_scalar("0.5", F, "0.5");
    expect_scalar("-0.5", F, "-0.5");
    expect_scalar("+0.5", F, "0.5");
    expect_scalar("0.0", F, "0.0");
    expect_scalar("-0.0", F, "-0.0");
    expect_scalar("+0.0", F, "0.0");
    // leading decimal point
    expect_scalar(".5", F, "0.5");
    expect_scalar("-.5", F, "-0.5");
    expect_scalar("+.5", F, "0.5");
    expect_scalar(".0", F, "0.0");
    expect_scalar("-.0", F, "-0.0");
    expect_scalar("+.0", F, "0.0");
    // trailing decimal point
    expect_scalar("5.", F, "5.0");
    expect_scalar("-5.", F, "-5.0");
    expect_scalar("+5.", F, "5.0");
    expect_scalar("0.", F, "0.0");
    expect_scalar("-0.", F, "-0.0");
    expect_scalar("+0.", F, "0.0");
    expect_scalar("5.e4", F, "5.0e4");
    expect_scalar("5.E+2", F, "5.0E+2");
    // exponents
    expect_scalar("2e23", F, "2e23");
    expect_scalar("2e-23", F, "2e-23");
    expect_scalar("1e+2", F, "1e+2");
    expect_scalar("1E2", F, "1E2");
    expect_scalar("5e0", F, "5e0");
    expect_scalar("5e-0", F, "5e-0");
    expect_scalar("5e+0", F, "5e+0");
    expect_scalar("0e23", F, "0e23");
    expect_scalar("123e-456", F, "123e-456");
    expect_scalar(".5e2", F, "0.5e2");
    expect_scalar("5.e2", F, "5.0e2");

    // the boundary rule: the next character must not be an IdentifierStart
    // or a DecimalDigit; leading zeros and malformed spellings reject
    EXPECT_TRUE(rejects("01"));
    EXPECT_TRUE(rejects("00"));
    EXPECT_TRUE(rejects("010"));
    EXPECT_TRUE(rejects("0780"));
    EXPECT_TRUE(rejects("080"));
    EXPECT_TRUE(rejects("098"));
    EXPECT_TRUE(rejects("+098"));
    EXPECT_TRUE(rejects("-098"));
    EXPECT_TRUE(rejects("-0123"));
    EXPECT_TRUE(rejects("-00"));
    EXPECT_TRUE(rejects("+00"));
    EXPECT_TRUE(rejects("1e"));
    EXPECT_TRUE(rejects("1e+"));
    EXPECT_TRUE(rejects("1e-"));
    EXPECT_TRUE(rejects("1e2.3"));
    EXPECT_TRUE(rejects("1e-2.3"));
    EXPECT_TRUE(rejects("1e+2.3"));
    EXPECT_TRUE(rejects("1e0x4"));
    EXPECT_TRUE(rejects("1e-0x4"));
    EXPECT_TRUE(rejects("."));
    EXPECT_TRUE(rejects("+"));
    EXPECT_TRUE(rejects("-"));
    EXPECT_TRUE(rejects("+."));
    EXPECT_TRUE(rejects("-.e1"));
    EXPECT_TRUE(rejects(".e1"));
    EXPECT_TRUE(rejects("1.2.3"));
    EXPECT_TRUE(rejects("1.e"));
    EXPECT_TRUE(rejects("1_000"));
    EXPECT_TRUE(rejects("1x"));
    EXPECT_TRUE(rejects("1a"));
    EXPECT_TRUE(rejects("1\xC3\xA9"));
    EXPECT_TRUE(rejects("--1"));
    EXPECT_TRUE(rejects("++1"));
    EXPECT_TRUE(rejects("+-1"));
    EXPECT_TRUE(rejects("+ 1"));
    EXPECT_TRUE(rejects("- 1"));
    EXPECT_TRUE(rejects("+1.2.3"));
}

TEST(Json5, HexadecimalNumbers) {
    const uint8_t I = YEPTRIS_TAG_INT;
    expect_scalar("0xC8", I, "200");
    expect_scalar("0xc8", I, "200");
    expect_scalar("0XC8", I, "200");
    expect_scalar("+0xC8", I, "200");
    expect_scalar("-0xC8", I, "-200");
    expect_scalar("0xdecaf", I, "912559");
    expect_scalar("0xDEADbeef", I, "3735928559");
    expect_scalar("-0xC0FFEE", I, "-12648430");
    expect_scalar("0x0", I, "0");
    expect_scalar("-0x0", I, "-0");
    expect_scalar("+0x0", I, "0");
    expect_scalar("0x0000ff", I, "255");
    expect_scalar("0X1A", I, "26");
    expect_scalar("0xc8e4", I, "51428");
    // the binary64 integer boundary and exact text past int64
    expect_scalar("0x7FFFFFFFFFFFFFFF", I, "9223372036854775807");
    expect_scalar("0xFFFFFFFFFFFFFFFF", I, "18446744073709551615");
    expect_scalar("0x123456789abcdef0123456789", I, "90144042682896311822508713865");

    EXPECT_TRUE(rejects("0x"));
    EXPECT_TRUE(rejects("0X"));
    EXPECT_TRUE(rejects("0xg"));
    EXPECT_TRUE(rejects("0x1g"));
    EXPECT_TRUE(rejects("0x1p2"));
    EXPECT_TRUE(rejects("0x1.2"));
    EXPECT_TRUE(rejects("0x 1"));
    EXPECT_TRUE(rejects("0x-1"));
    EXPECT_TRUE(rejects("-0x"));
    EXPECT_TRUE(rejects("+0x"));
}

TEST(Json5, NonFiniteNumbers) {
    const uint8_t F = YEPTRIS_TAG_FLOAT;
    expect_scalar("Infinity", F, ".inf");
    expect_scalar("+Infinity", F, ".inf");
    expect_scalar("-Infinity", F, "-.inf");
    expect_scalar("NaN", F, ".nan");
    expect_scalar("+NaN", F, ".nan");
    expect_scalar("-NaN", F, ".nan");

    Parsed p("[Infinity, +Infinity, -Infinity, NaN, +NaN, -NaN]");
    ASSERT_TRUE(p.ok()) << p.msg;
    YeptrisNode root = yeptris_document_root(p.handle(), 0);
    ASSERT_NE(root, nullptr);
    ASSERT_EQ(yeptris_node_seq_count(root), 6u);
    double d = 0;
    EXPECT_EQ(yeptris_node_float(yeptris_node_seq_at(root, 0), &d), YEPTRIS_OK);
    EXPECT_TRUE(std::isinf(d) && d > 0);
    EXPECT_EQ(yeptris_node_float(yeptris_node_seq_at(root, 1), &d), YEPTRIS_OK);
    EXPECT_TRUE(std::isinf(d) && d > 0);
    EXPECT_EQ(yeptris_node_float(yeptris_node_seq_at(root, 2), &d), YEPTRIS_OK);
    EXPECT_TRUE(std::isinf(d) && d < 0);
    EXPECT_EQ(yeptris_node_float(yeptris_node_seq_at(root, 3), &d), YEPTRIS_OK);
    EXPECT_TRUE(std::isnan(d));
    EXPECT_EQ(yeptris_node_float(yeptris_node_seq_at(root, 4), &d), YEPTRIS_OK);
    EXPECT_TRUE(std::isnan(d));
    EXPECT_EQ(yeptris_node_float(yeptris_node_seq_at(root, 5), &d), YEPTRIS_OK);
    EXPECT_TRUE(std::isnan(d));
}

// ---- whitespace ------------------------------------------------------

TEST(Json5, Whitespace) {
    // JSON5 Table 3: TAB LF VT FF CR SP NBSP LS PS BOM + any Zs
    const std::vector<std::string> ws = {
        "\x09",         "\x0A", "\x0B", "\x0C", "\x0D", "\x20", "\xC2\xA0",
        "\xE1\x9A\x80", // U+1680 OGHAM SPACE MARK
        "\xE2\x80\x80", // U+2000 EN QUAD
        "\xE2\x80\x8A", // U+200A HAIR SPACE
        "\xE2\x80\xA8", // U+2028 LINE SEPARATOR
        "\xE2\x80\xA9", // U+2029 PARAGRAPH SEPARATOR
        "\xE2\x80\xAF", // U+202F NARROW NO-BREAK SPACE
        "\xE2\x81\x9F", // U+205F MEDIUM MATHEMATICAL SPACE
        "\xE3\x80\x80", // U+3000 IDEOGRAPHIC SPACE
        "\xEF\xBB\xBF", // U+FEFF BOM
    };
    for (const std::string& w : ws) {
        EXPECT_TRUE(parses(w + "[1" + w + "," + w + "2]" + w)) << "white space bytes " << w.size();
        EXPECT_TRUE(parses("{" + w + "a" + w + ":" + w + "1" + w + "}" + w));
        EXPECT_TRUE(parses(w + "1" + w));
    }
    // a form feed before a comment (json5-tests misc/valid-whitespace.json5)
    EXPECT_TRUE(
        parses("{\n \x0C   // form feed before this comment\n    // keep\n  \"a\": true\n}\n"));
    // BOM inside a string is content
    expect_str("\"\xEF\xBB\xBF\"", "\xEF\xBB\xBF", YEP_STYLE_DOUBLE_QUOTED);

    // not white space: U+200B (Cf), U+0085 NEL (Cc, not a LineTerminator),
    // U+0001, U+00AD SOFT HYPHEN (Cf)
    EXPECT_TRUE(rejects("[1,\xE2\x80\x8B"
                        "2]"));
    EXPECT_TRUE(rejects("[1,\xC2\x85"
                        "2]"));
    EXPECT_TRUE(rejects("[1,\x01"
                        "2]"));
    EXPECT_TRUE(rejects("[1,\xC2\xAD"
                        "2]"));
}

// ---- DOM ledger ------------------------------------------------------

TEST(Json5, DomLedger) {
    Parsed p("{\n  'sk': 'sv',\n  dk: \"dv\",\n  n: 0x10,\n  f: .5,\n  b: true,\n  z: null,\n"
             "  arr: [1,],\n}");
    ASSERT_TRUE(p.ok()) << p.msg;
    yep_dom* d = p.dom();
    uint32_t r = p.root();
    // container facts: the yeptris_parse_json shapes
    EXPECT_EQ(p.n(r)->kind, YEP_DOM_MAPPING);
    EXPECT_EQ(p.n(r)->tag_id, 0);
    EXPECT_EQ(p.n(r)->style, 0);
    EXPECT_EQ(p.n(r)->implicit, 0);
    EXPECT_EQ(p.n(r)->flow, 1);
    EXPECT_EQ(p.n(r)->tag.len, 0);
    // key facts: double-quoted STR scalars, decoded names
    uint32_t k = p.n(r)->first_child;
    ASSERT_NE(k, UINT32_MAX);
    EXPECT_EQ(p.value(k), "sk");
    EXPECT_EQ(p.n(k)->tag_id, (uint8_t)YEPTRIS_TAG_STR);
    EXPECT_EQ(p.n(k)->style, YEP_STYLE_DOUBLE_QUOTED);
    EXPECT_EQ(p.n(k)->implicit, 0);
    // string values keep the source quote style
    EXPECT_EQ(p.n(map_get(d, r, "sk"))->style, YEP_STYLE_SINGLE_QUOTED);
    EXPECT_EQ(p.n(map_get(d, r, "dk"))->style, YEP_STYLE_DOUBLE_QUOTED);
    // the borrowed/arena split: unescaped values are input views,
    // normalized numbers and escaped strings live in the arena
    const yep_dnode* dk = p.n(map_get(d, r, "dk"));
    EXPECT_EQ(dk->value.off & YEP_SV_INPUT, 0u) << "unescaped string borrows the input";
    const yep_dnode* nn = p.n(map_get(d, r, "n"));
    EXPECT_NE(nn->value.off & YEP_SV_INPUT, 0u) << "0x10 normalizes into the arena";
    EXPECT_EQ(p.value(map_get(d, r, "n")), "16");
    // number / literal facts
    EXPECT_EQ(nn->tag_id, (uint8_t)YEPTRIS_TAG_INT);
    EXPECT_EQ(nn->style, YEP_STYLE_PLAIN);
    EXPECT_EQ(nn->implicit, 1);
    EXPECT_EQ(nn->json_clean, 1);
    const yep_dnode* ff = p.n(map_get(d, r, "f"));
    EXPECT_EQ(p.value(map_get(d, r, "f")), "0.5");
    EXPECT_EQ(ff->tag_id, (uint8_t)YEPTRIS_TAG_FLOAT);
    EXPECT_EQ(ff->implicit, 1);
    EXPECT_EQ(p.n(map_get(d, r, "b"))->tag_id, (uint8_t)YEPTRIS_TAG_BOOL);
    EXPECT_EQ(p.n(map_get(d, r, "b"))->implicit, 1);
    EXPECT_EQ(p.value(map_get(d, r, "b")), "true");
    EXPECT_EQ(p.n(map_get(d, r, "b"))->value.off & YEP_SV_INPUT, 0u);
    EXPECT_EQ(p.n(map_get(d, r, "z"))->tag_id, (uint8_t)YEPTRIS_TAG_NULL);
    EXPECT_EQ(p.value(map_get(d, r, "z")), "null");
    uint32_t arr = map_get(d, r, "arr");
    ASSERT_NE(arr, UINT32_MAX);
    EXPECT_EQ(p.n(arr)->kind, YEP_DOM_SEQUENCE);
    EXPECT_EQ(p.n(arr)->flow, 1);
    EXPECT_EQ(p.n(arr)->tag_id, 0);
    EXPECT_EQ(p.n(arr)->count, 1u);

    // json_clean: 1 for clean content, 0 when a JSON writer must escape
    Parsed q("[\"plain\", \"a\\\"b\", \"\\u0000\", 'tab\there']");
    ASSERT_TRUE(q.ok()) << q.msg;
    uint32_t qr = q.root();
    EXPECT_EQ(q.n(seq_at(q.dom(), qr, 0))->json_clean, 1);
    EXPECT_EQ(q.n(seq_at(q.dom(), qr, 1))->json_clean, 0); // decoded quote
    EXPECT_EQ(q.n(seq_at(q.dom(), qr, 2))->json_clean, 0); // decoded NUL
    EXPECT_EQ(q.n(seq_at(q.dom(), qr, 3))->json_clean, 0); // raw tab
    EXPECT_NE(q.n(seq_at(q.dom(), qr, 1))->value.off & YEP_SV_INPUT, 0u)
        << "an escaped string decodes into the arena";
}

// ---- emit ------------------------------------------------------------

TEST(Json5, JsonEmit) {
    expect_json_roundtrip("{a: .5, 'b': [1,], c: 0x10, e: 'it\\'s',}", "a", "0.5",
                          R"j5({"a":0.5,"b":[1],"c":16,"e":"it's"}
)j5");
    expect_json_roundtrip("{a: .5, 'b': [1,], c: 0x10, e: 'it\\'s',}", "c", "16");
    // numbers respell to JSON tokens; non-finite words ride as strings
    {
        Parsed p("[+1, 5., 0x10, Infinity, -Infinity, NaN]");
        ASSERT_TRUE(p.ok()) << p.msg;
        size_t len = 0;
        char* out = yeptris_serialize_json_ex(p.handle(), &len, 1);
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(std::string(out, len), "[1,5.0,16,\".inf\",\"-.inf\",\".nan\"]\n");
        free(out);
    }
    {
        // a decoded quote/control is escaped by the JSON writer
        Parsed p("[ 'a\"b', \"\\u0000\" ]");
        ASSERT_TRUE(p.ok()) << p.msg;
        size_t len = 0;
        char* out = yeptris_serialize_json_ex(p.handle(), &len, 1);
        ASSERT_NE(out, nullptr);
        std::string json(out, len);
        free(out);
        EXPECT_EQ(json, "[\"a\\\"b\",\"\\u0000\"]\n");
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument jd = yeptris_parse_json(json.data(), json.size(), &st);
        EXPECT_NE(jd, nullptr) << json;
        yeptris_document_free(jd);
    }
    // a JSON5 document serializes to the same JSON as its strict-JSON twin
    Parsed a("{a: .5, b: [1, true, null], c: 'x',}");
    Parsed b("{\"a\": 0.5, \"b\": [1, true, null], \"c\": \"x\"}");
    ASSERT_TRUE(a.ok()) << a.msg;
    ASSERT_TRUE(b.ok()) << b.msg;
    size_t la = 0, lb = 0;
    char* ja = yeptris_serialize_json(a.handle(), &la);
    char* jb = yeptris_serialize_json(b.handle(), &lb);
    ASSERT_NE(ja, nullptr);
    ASSERT_NE(jb, nullptr);
    EXPECT_EQ(std::string(ja, la), std::string(jb, lb));
    free(ja);
    free(jb);
    // YAML emit prints the non-finite words as the YAML core words
    {
        Parsed p("[Infinity, -Infinity, NaN]");
        ASSERT_TRUE(p.ok()) << p.msg;
        yeptris_emit_options eo;
        memset(&eo, 0, sizeof(eo));
        eo.size = (uint32_t)sizeof(eo);
        size_t yl = 0;
        char* y = yeptris_serialize_ex(p.handle(), &eo, &yl);
        ASSERT_NE(y, nullptr);
        EXPECT_EQ(std::string(y, yl), "[.inf, -.inf, .nan]\n");
        free(y);
    }
}

// ---- differential against yeptris_parse_json -------------------------

TEST(Json5, DifferentialPlainJson) {
    const std::vector<std::string> docs = {
        "{}",
        "[]",
        "{\"a\":1}",
        "[1,2,3]",
        "{\"a\":1,\"b\":[true,false,null],\"c\":\"x\"}",
        " \t\r\n{ \"a\" : 1 , \"b\" : [ 1 , 2 ] }\n",
        "{\"k\\n\":\"v\\u00e9\\ud83c\\udfbc\\\\\\/\\\"\"}",
        "[0,-0,1,-1,1.5,-1.5,1e3,1E+3,1e-3,123456789012345678901234567890]",
        "{\"\\u00e9\":\"\xC3\xA9 \xE4\xB8\xAD\",\"\\u0000\":\"\\u0009\\u0000\"}",
        "[[[[{\"a\":[]}]]]]",
        "{\"\":\"\"}",
        "[\"\\u0000\\u0009\"]",
        "\"plain root string\"",
        "12345",
        "1.5e-10",
        "true",
        "false",
        "null",
        "{\"a\":{\"b\":{\"c\":[1,[2,[3]]]}}}",
        "[\"a\\u2028b\",\"c\\u2029d\"]",
    };
    for (const std::string& src : docs) {
        expect_same_dom(src);
    }
    // strict-JSON inputs JSON5 extends are rejected by parse_json
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument jd = yeptris_parse_json("[1,]", 4, &st);
    EXPECT_EQ(jd, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    // and inputs both reject: both agree on failure
    for (const char* bad : {"[1 2]", "{\"a\" 1}", "tru", "[1,,2]", "{\"a\":1 \"b\":2}",
                            "\"unterminated", "{\"a\":}", "[1,2", "[1,,]"}) {
        Parsed p(bad);
        EXPECT_FALSE(p.ok()) << bad;
        EXPECT_EQ(p.st, YEPTRIS_ERROR_PARSE) << bad;
        YeptrisStatus jst = YEPTRIS_OK;
        YeptrisDocument bad_jd = yeptris_parse_json(bad, strlen(bad), &jst);
        EXPECT_EQ(bad_jd, nullptr) << bad;
        EXPECT_EQ(jst, YEPTRIS_ERROR_PARSE) << bad;
        yeptris_document_free(bad_jd);
    }
    // the one trailing-comma form strict JSON rejects, JSON5 accepts
    {
        Parsed p("{\"a\":1,}");
        ASSERT_TRUE(p.ok()) << p.msg;
        YeptrisStatus jst = YEPTRIS_OK;
        YeptrisDocument bad_jd = yeptris_parse_json("{\"a\":1,}", 8, &jst);
        EXPECT_EQ(bad_jd, nullptr);
        EXPECT_EQ(jst, YEPTRIS_ERROR_PARSE);
        yeptris_document_free(bad_jd);
    }
}

// ---- the official json5-tests vectors --------------------------------

TEST(Json5, Json5TestsVectors) {
    struct Vec {
        const char* name;
        std::string src;
        bool valid;
    };
    const std::vector<Vec> vecs = {
        // arrays
        {"empty-array", "[]", true},
        {"regular-array", "[\n    true,\n    false,\n    null\n]", true},
        {"trailing-comma-array", "[\n    null,\n]", true},
        {"no-comma-array", "[\n    true\n    false\n]", false},
        {"leading-comma-array", "[\n    ,null\n]", false},
        {"lone-trailing-comma-array", "[\n    ,\n]", false},
        // objects
        {"empty-object", "{}", true},
        {"duplicate-keys", "{\n    \"a\": true,\n    \"a\": false\n}\n", true},
        {"trailing-comma-object", "{\n    \"foo\": \"bar\",\n}", true},
        {"no-comma-object", "{\n    \"foo\": \"bar\"\n    \"hello\": \"world\"\n}", false},
        {"leading-comma-object", "{\n    ,\"foo\": \"bar\"\n}", false},
        {"lone-trailing-comma-object", "{\n    ,\n}", false},
        {"illegal-unquoted-key-number", "{\n    10twenty: \"ten twenty\"\n}", false},
        {"illegal-unquoted-key-symbol", "{\n    multi-word: \"multi-word\"\n}", false},
        {"reserved-unquoted-key", "{\n    while: true\n}", true},
        {"single-quoted-key", "{\n    'hello': \"world\"\n}", true},
        {"unquoted-keys",
         "{\n    hello: \"world\",\n    _: \"underscore\",\n    $: \"dollar sign\",\n"
         "    one1: \"numerals\",\n    _$_: \"multiple symbols\",\n"
         "    $_$hello123world_$_: \"mixed\"\n}",
         true},
        // comments
        {"block-comment-following-array-element", "[\n    false\n    /*\n        true\n    */\n]",
         true},
        {"block-comment-following-top-level-value",
         "null\n/*\n    Some non-comment top-level value is needed;\n    we use null above.\n*/",
         true},
        {"block-comment-in-string", "\"This /* block comment */ isn't really a block comment.\"",
         true},
        {"block-comment-preceding-top-level-value", "/*\n    comment\n*/\nnull", true},
        {"block-comment-with-asterisks",
         "/**\n * This is a JavaDoc-like block comment.\n * It contains asterisks inside of it.\n"
         " * It might also be closed with multiple asterisks.\n * Like this:\n **/\ntrue",
         true},
        {"inline-comment-following-array-element", "[\n    false   // true\n]", true},
        {"inline-comment-following-top-level-value", "null // trailing comment", true},
        {"inline-comment-in-string", "\"This inline comment // isn't really an inline comment.\"",
         true},
        {"inline-comment-preceding-top-level-value", "// leading\nnull", true},
        {"irregular-block-comment",
         "true\n/*/* This message is inside comment; it is not a nested comment. /*/\n", true},
        {"top-level-block-comment", "/* comment only */", false},
        {"top-level-inline-comment", "// comment only", false},
        {"unterminated-block-comment", "true\n/*\n    this block never closes.\n", false},
        // misc
        {"empty", "", false},
        {"valid-whitespace",
         "{\n \x0C   // An invalid form feed character (\\x0c) has been entered before this "
         "comment.\n"
         "    // Be careful not to delete it.\n  \"a\": true\n}\n",
         true},
        {"readme-example",
         "{\n    foo: 'bar',\n    while: true,\n\n    this: 'is a \\\nmulti-line string',\n\n"
         "    // this is an inline comment\n    here: 'is another', // inline comment\n\n"
         "    /* this is a block comment\n       that continues on another line */\n\n"
         "    hex: 0xDEADbeef,\n    half: .5,\n    delta: +10,\n    to: Infinity,   // and "
         "beyond!\n\n"
         "    finally: 'a trailing comma',\n    oh: [\n        \"we shouldn't forget\",\n"
         "        'arrays can have',\n        'trailing commas too',\n    ],\n}\n",
         true},
        // new-lines
        {"comment-cr", "{\r    // This comment is terminated with `\\r`.\r}\r", true},
        {"comment-crlf", "{\r\n    // This comment is terminated with `\\r\\n`.\r\n}\r\n", true},
        {"comment-lf", "{\n    // This comment is terminated with `\\n`.\n}\n", true},
        {"escaped-cr",
         "{\r    // the following string contains an escaped `\\r`\r"
         "    a: 'line 1 \\\rline 2'\r}\r",
         true},
        {"escaped-crlf",
         "{\r\n    // the following string contains an escaped `\\r\\n`\r\n"
         "    a: 'line 1 \\\r\nline 2'\r\n}\r\n",
         true},
        {"escaped-lf",
         "{\n    // the following string contains an escaped `\\n`\n"
         "    a: 'line 1 \\\nline 2'\n}\n",
         true},
        // numbers
        {"integer", "15\n", true},
        {"negative-integer", "-15\n", true},
        {"zero-integer", "0\n", true},
        {"negative-zero-integer", "-0\n", true},
        {"positive-integer", "+15\n", true},
        {"positive-zero-integer", "+0\n", true},
        {"float", "1.2\n", true},
        {"negative-float", "-1.2\n", true},
        {"zero-float", "0.0\n", true},
        {"negative-zero-float", "-0.0\n", true},
        {"positive-float", "+1.2\n", true},
        {"positive-zero-float", "+0.0\n", true},
        {"float-leading-decimal-point", ".5\n", true},
        {"negative-float-leading-decimal-point", "-.5\n", true},
        {"zero-float-leading-decimal-point", ".0\n", true},
        {"negative-zero-float-leading-decimal-point", "-.0\n", true},
        {"positive-float-leading-decimal-point", "+.5\n", true},
        {"positive-zero-float-leading-decimal-point", "+.0\n", true},
        {"float-trailing-decimal-point", "5.\n", true},
        {"negative-float-trailing-decimal-point", "-5.\n", true},
        {"zero-float-trailing-decimal-point", "0.\n", true},
        {"negative-zero-float-trailing-decimal-point", "-0.\n", true},
        {"positive-float-trailing-decimal-point", "+5.\n", true},
        {"positive-zero-float-trailing-decimal-point", "+0.\n", true},
        {"float-leading-zero", "0.5\n", true},
        {"negative-float-leading-zero", "-0.5\n", true},
        {"positive-float-leading-zero", "+0.5\n", true},
        {"float-with-integer-exponent", "1.2e3\n", true},
        {"float-trailing-decimal-point-with-integer-exponent", "5.e4\n", true},
        {"integer-with-integer-exponent", "2e23\n", true},
        {"integer-with-negative-integer-exponent", "2e-23\n", true},
        {"integer-with-positive-integer-exponent", "1e+2\n", true},
        {"integer-with-zero-integer-exponent", "5e0\n", true},
        {"integer-with-negative-zero-integer-exponent", "5e-0\n", true},
        {"integer-with-positive-zero-integer-exponent", "5e+0\n", true},
        {"zero-integer-with-integer-exponent", "0e23\n", true},
        {"hexadecimal", "0xC8\n", true},
        {"hexadecimal-lowercase-letter", "0xc8\n", true},
        {"hexadecimal-uppercase-x", "0XC8\n", true},
        {"hexadecimal-with-integer-exponent", "0xc8e4\n", true},
        {"negative-hexadecimal", "-0xC8\n", true},
        {"positive-hexadecimal", "+0xC8\n", true},
        {"zero-hexadecimal", "0x0\n", true},
        {"negative-zero-hexadecimal", "-0x0\n", true},
        {"positive-zero-hexadecimal", "+0x0\n", true},
        {"infinity", "Infinity\n", true},
        {"negative-infinity", "-Infinity\n", true},
        {"positive-infinity", "+Infinity\n", true},
        {"nan", "NaN\n", true},
        {"hexadecimal-empty", "0x\n", false},
        {"lone-decimal-point", ".\n", false},
        {"integer-with-float-exponent", "1e2.3\n", false},
        {"integer-with-negative-float-exponent", "1e-2.3\n", false},
        {"integer-with-positive-float-exponent", "1e+2.3\n", false},
        {"integer-with-hexadecimal-exponent", "1e0x4\n", false},
        {"integer-with-negative-hexadecimal-exponent", "1e-0x4\n", false},
        {"integer-with-positive-hexadecimal-exponent", "1e+0x4\n", false},
        {"noctal", "080\n", false},
        {"noctal-with-leading-octal-digit", "0780\n", false},
        {"negative-noctal", "-098\n", false},
        {"positive-noctal", "+098\n", false},
        {"octal", "010\n", false},
        {"negative-octal", "-0123\n", false},
        {"positive-octal", "+0123\n", false},
        {"zero-octal", "00\n", false},
        {"negative-zero-octal", "-00\n", false},
        {"positive-zero-octal", "+00\n", false},
        // strings
        {"single-quoted-string", "'hello world'", true},
        {"escaped-single-quoted-string", "'I can\\'t wait'", true},
        {"multi-line-string", "'hello\\\n world'", true},
        {"unescaped-multi-line-string", "\"foo\nbar\"\n", false},
        // todo/ (valid JSON5, pending upstream promotion)
        {"unicode-escaped-unquoted-key", "{\n    sig\\u03A3ma: \"the sum of all things\"\n}", true},
    };
    for (const Vec& v : vecs) {
        Parsed p(v.src);
        if (v.valid) {
            EXPECT_TRUE(p.ok()) << v.name << ": " << p.msg;
            if (!p.ok()) {
                continue;
            }
            // every accepted JSON5 input emits strict JSON parse_json accepts
            size_t len = 0;
            char* out = yeptris_serialize_json(p.handle(), &len);
            ASSERT_NE(out, nullptr) << v.name;
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument jd = yeptris_parse_json(out, len, &st);
            EXPECT_NE(jd, nullptr)
                << v.name << " emits invalid JSON: " << yeptris_last_error(nullptr, nullptr);
            yeptris_document_free(jd);
            free(out);
            // a plain .json vector also agrees node-for-node with parse_json
        } else {
            EXPECT_FALSE(p.ok()) << v.name << " should be rejected";
            if (p.doc == nullptr) {
                EXPECT_EQ(p.st, YEPTRIS_ERROR_PARSE) << v.name;
                EXPECT_GT(p.msg.size(), 0u) << v.name << " carries a diagnostic";
            }
        }
    }
    // unicode-unquoted-key (non-ASCII UTF-8 key, from todo/)
    {
        Parsed p("{\n    \xC3\xBCml\xC3\xA5\xC3\xBBt: \"that's not really an "
                 "\xC3\xBCmla\xC3\xBCt, but this is\"\n}");
        ASSERT_TRUE(p.ok()) << p.msg;
        uint32_t v = map_get(p.dom(), p.root(), "\xC3\xBCml\xC3\xA5\xC3\xBBt");
        ASSERT_NE(v, UINT32_MAX);
        EXPECT_EQ(p.value(v), "that's not really an \xC3\xBCmla\xC3\xBCt, but this is");
    }
    // the new-lines vectors decode the continued string identically
    for (const char* src :
         {"{\r    a: 'line 1 \\\rline 2'\r}", "{\r\n    a: 'line 1 \\\r\nline 2'\r\n}",
          "{\n    a: 'line 1 \\\nline 2'\n}"}) {
        Parsed p(src);
        ASSERT_TRUE(p.ok()) << p.msg;
        EXPECT_EQ(p.value(map_get(p.dom(), p.root(), "a")), "line 1 line 2");
    }
    // the readme example's values
    {
        const char* src = "{\n    foo: 'bar',\n    while: true,\n\n"
                          "    this: 'is a \\\nmulti-line string',\n\n"
                          "    here: 'is another', // inline comment\n\n"
                          "    hex: 0xDEADbeef,\n    half: .5,\n    delta: +10,\n"
                          "    to: Infinity,\n    finally: 'a trailing comma',\n"
                          "    oh: [\n        \"we shouldn't forget\",\n"
                          "        'arrays can have',\n        'trailing commas too',\n    ],\n}\n";
        Parsed p(src);
        ASSERT_TRUE(p.ok()) << p.msg;
        yep_dom* d = p.dom();
        EXPECT_EQ(p.value(map_get(d, p.root(), "foo")), "bar");
        EXPECT_EQ(p.value(map_get(d, p.root(), "this")), "is a multi-line string");
        EXPECT_EQ(p.value(map_get(d, p.root(), "hex")), "3735928559");
        EXPECT_EQ(p.value(map_get(d, p.root(), "half")), "0.5");
        EXPECT_EQ(p.value(map_get(d, p.root(), "delta")), "10");
        EXPECT_EQ(p.value(map_get(d, p.root(), "to")), ".inf");
        uint32_t oh = map_get(d, p.root(), "oh");
        ASSERT_NE(oh, UINT32_MAX);
        EXPECT_EQ(p.n(oh)->count, 3u);
        EXPECT_EQ(p.value(seq_at(d, oh, 0)), "we shouldn't forget");
    }
}

// ---- public API on a JSON5 document ----------------------------------

TEST(Json5, PublicApi) {
    Parsed p("{name: 'demo', n: 0x10, f: .5, ok: true, nothing: null, list: [1, 2,],}");
    ASSERT_TRUE(p.ok()) << p.msg;
    YeptrisDocument h = p.handle();
    EXPECT_EQ(yeptris_document_count(h), 1u);
    YeptrisNode root = yeptris_document_root(h, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(yeptris_node_tag_id(root), YEPTRIS_TAG_MAP);
    EXPECT_EQ(yeptris_node_map_count(root), 6u);

    YeptrisNode n = yeptris_node_map_get(root, "n", 1);
    ASSERT_NE(n, nullptr);
    EXPECT_EQ(yeptris_node_tag_id(n), YEPTRIS_TAG_INT);
    int64_t iv = 0;
    EXPECT_EQ(yeptris_node_int(n, &iv), YEPTRIS_OK);
    EXPECT_EQ(iv, 16);

    YeptrisNode f = yeptris_node_map_get(root, "f", 1);
    ASSERT_NE(f, nullptr);
    EXPECT_EQ(yeptris_node_tag_id(f), YEPTRIS_TAG_FLOAT);
    double dv = 0;
    EXPECT_EQ(yeptris_node_float(f, &dv), YEPTRIS_OK);
    EXPECT_DOUBLE_EQ(dv, 0.5);

    YeptrisNode ok = yeptris_node_map_get(root, "ok", 2);
    ASSERT_NE(ok, nullptr);
    EXPECT_EQ(yeptris_node_tag_id(ok), YEPTRIS_TAG_BOOL);
    int bv = 0;
    EXPECT_EQ(yeptris_node_bool(ok, &bv), YEPTRIS_OK);
    EXPECT_EQ(bv, 1);

    YeptrisNode nothing = yeptris_node_map_get(root, "nothing", 7);
    ASSERT_NE(nothing, nullptr);
    EXPECT_EQ(yeptris_node_tag_id(nothing), YEPTRIS_TAG_NULL);

    YeptrisNode list = yeptris_node_map_get(root, "list", 4);
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(yeptris_node_kind(list), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(list), 2u);

    // decoded identifier keys resolve through the public getter
    Parsed q(R"j5({sig\u03A3ma: 1, a\u0062c: 2})j5");
    ASSERT_TRUE(q.ok()) << q.msg;
    YeptrisNode qr = yeptris_document_root(q.handle(), 0);
    ASSERT_NE(qr, nullptr);
    YeptrisNode sig = yeptris_node_map_get(qr, "sig\xCE\xA3ma", 7);
    ASSERT_NE(sig, nullptr);
    EXPECT_EQ(yeptris_node_int(sig, &iv), YEPTRIS_OK);
    EXPECT_EQ(iv, 1);
    YeptrisNode abc = yeptris_node_map_get(qr, "abc", 3);
    ASSERT_NE(abc, nullptr);
    EXPECT_EQ(yeptris_node_int(abc, &iv), YEPTRIS_OK);
    EXPECT_EQ(iv, 2);

    // duplicate keys stay in document order, like the JSON face
    Parsed d("{\"a\": true, \"a\": false}");
    ASSERT_TRUE(d.ok()) << d.msg;
    YeptrisNode dr = yeptris_document_root(d.handle(), 0);
    ASSERT_NE(dr, nullptr);
    EXPECT_EQ(yeptris_node_map_count(dr), 2u);
    YeptrisNode k1 = nullptr, v1 = nullptr;
    ASSERT_EQ(yeptris_node_map_at(dr, 0, &k1, &v1), 0);
    EXPECT_EQ(yeptris_node_bool(v1, &bv), YEPTRIS_OK);
    EXPECT_EQ(bv, 1);
    YeptrisNode k2 = nullptr, v2 = nullptr;
    ASSERT_EQ(yeptris_node_map_at(dr, 1, &k2, &v2), 0);
    EXPECT_EQ(yeptris_node_bool(v2, &bv), YEPTRIS_OK);
    EXPECT_EQ(bv, 0);
}

// ---- diagnostics, encoding, depth, options ---------------------------

TEST(Json5, Diagnostics) {
    {
        Parsed p("{\n  a: 1,\n  b: @\n}");
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(p.line, 3u);
        EXPECT_EQ(p.col, 6u);
        EXPECT_NE(p.msg.find("line 3, column 6"), std::string::npos) << p.msg;
    }
    {
        // a scalar token's diagnostic points at the token's first byte
        Parsed p("[\n  \"abc]");
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(p.line, 2u);
        EXPECT_EQ(p.col, 3u);
        EXPECT_NE(p.msg.find("unterminated string"), std::string::npos) << p.msg;
    }
    {
        Parsed p("{\n  a: 01\n}");
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.line, 2u);
        EXPECT_EQ(p.col, 6u);
        EXPECT_NE(p.msg.find("invalid number"), std::string::npos) << p.msg;
    }
    {
        Parsed p("[1] 2");
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(p.line, 1u);
        EXPECT_EQ(p.col, 5u);
        EXPECT_NE(p.msg.find("trailing"), std::string::npos) << p.msg;
    }
    {
        Parsed p("not json");
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(p.line, 1u);
        EXPECT_EQ(p.col, 1u);
    }
    {
        // CR and LS count as line breaks for diagnostics
        Parsed p("{\r  a: @\r}");
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.line, 2u);
        EXPECT_EQ(p.col, 6u);
    }
    {
        Parsed p("{\xE2\x80\xA8  a: @\xE2\x80\xA9}");
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.line, 2u);
        EXPECT_EQ(p.col, 6u);
    }
    {
        // a block comment's line breaks advance the diagnostic position
        Parsed p("/*\n line\n line\n*/\n@");
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.line, 5u);
        EXPECT_EQ(p.col, 1u);
    }
    {
        // invalid UTF-8 is an ENCODING failure
        std::string bad("[");
        bad.push_back((char)0xFF);
        bad += "]";
        Parsed p(bad);
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.st, YEPTRIS_ERROR_ENCODING);
        EXPECT_NE(p.msg.find("invalid UTF-8"), std::string::npos) << p.msg;
    }
    {
        // overlong encoding, invalid UTF-8
        Parsed p("[\"\xC0\xAF\"]");
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.st, YEPTRIS_ERROR_ENCODING);
    }
    {
        // encoded surrogate, invalid UTF-8
        Parsed p("[\"\xED\xA0\x80\"]");
        ASSERT_FALSE(p.ok());
        EXPECT_EQ(p.st, YEPTRIS_ERROR_ENCODING);
    }
}

TEST(Json5, Args) {
    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_json5_parse(nullptr, 5, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_json5_parse(nullptr, 0, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_json5_parse("", 0, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    // status may be NULL
    EXPECT_EQ(yeptris_json5_parse(nullptr, 5, nullptr), nullptr);
    EXPECT_EQ(yeptris_json5_parse("", 0, nullptr), nullptr);
    // a NULL status still returns the document on success
    YeptrisDocument d = yeptris_json5_parse("[1]", 3, nullptr);
    EXPECT_NE(d, nullptr);
    yeptris_document_free(d);
    st = YEPTRIS_OK;
    d = yeptris_json5_parse_ex("[1]", 3, nullptr, &st);
    EXPECT_NE(d, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    yeptris_document_free(d);
}

TEST(Json5, DepthAndOptions) {
    {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_json5_options o;
        memset(&o, 0, sizeof(o));
        o.size = (uint32_t)sizeof(o);
        o.max_depth = 3;
        YeptrisDocument d = yeptris_json5_parse_ex("{\"a\":[[[]]]}", 12, &o, &st);
        EXPECT_EQ(d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
        yeptris_document_free(d);
        st = YEPTRIS_OK;
        o.max_depth = 4;
        d = yeptris_json5_parse_ex("{\"a\":[[[]]]}", 12, &o, &st);
        EXPECT_NE(d, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(d);
    }
    {
        // a short struct (an older caller's shape) keeps the default
        yeptris_json5_options o;
        memset(&o, 0, sizeof(o));
        o.size = (uint32_t)offsetof(yeptris_json5_options, max_depth);
        o.max_depth = 1; // outside the declared size: never read
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_json5_parse_ex("[[[[]]]]", 8, &o, &st);
        EXPECT_NE(d, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(d);
        // zero size: all defaults
        memset(&o, 0, sizeof(o));
        d = yeptris_json5_parse_ex("[[[[]]]]", 8, &o, &st);
        EXPECT_NE(d, nullptr);
        yeptris_document_free(d);
    }
    {
        // the default depth cap is the DOM's 1000 (containers opened at
        // depth 0..999)
        std::string ok(1000, '[');
        ok += std::string(1000, ']');
        Parsed p(ok);
        EXPECT_TRUE(p.ok()) << p.msg;
        std::string deep(1001, '[');
        deep += std::string(1001, ']');
        Parsed q(deep);
        EXPECT_FALSE(q.ok());
        EXPECT_EQ(q.st, YEPTRIS_ERROR_DEPTH);
        // an option past the DOM's stack clamps to the DOM's limit
        yeptris_json5_options o;
        memset(&o, 0, sizeof(o));
        o.size = (uint32_t)sizeof(o);
        o.max_depth = 5000;
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_json5_parse_ex(deep.data(), deep.size(), &o, &st);
        EXPECT_EQ(d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
        yeptris_document_free(d);
    }
    {
        // deep objects hit the same guard
        std::string obj;
        for (int i = 0; i < 5; i++) {
            obj += "{\"a\":";
        }
        obj += "1";
        for (int i = 0; i < 5; i++) {
            obj += "}";
        }
        yeptris_json5_options o;
        memset(&o, 0, sizeof(o));
        o.size = (uint32_t)sizeof(o);
        o.max_depth = 5;
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_json5_parse_ex(obj.data(), obj.size(), &o, &st);
        EXPECT_NE(d, nullptr) << "5 nested objects fit a cap of 5";
        yeptris_document_free(d);
        o.max_depth = 4;
        st = YEPTRIS_OK;
        d = yeptris_json5_parse_ex(obj.data(), obj.size(), &o, &st);
        EXPECT_EQ(d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
        yeptris_document_free(d);
    }
}

} // namespace
