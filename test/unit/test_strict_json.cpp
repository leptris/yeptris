/* test_strict_json.cpp — the strict-JSON options face (#2032): options ABI,
 * duplicate-key rejection with structured detail (spans, path, line/col),
 * raw tokens, non-finite literals, BOM policy, limits, the JSON pull
 * extension, and legacy parse_json detail clearing. */

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <yeptris.h>
#include <yeptris/events.h>
#include <yeptris/json.h>
#include <yeptris/json_events.h>

namespace {

YeptrisJsonParseOptions opts_with(uint32_t flags) {
    YeptrisJsonParseOptions o;
    memset(&o, 0, sizeof(o));
    o.size = (uint32_t)sizeof(o);
    o.flags = flags;
    return o;
}

std::string node_str(YeptrisNode n) {
    size_t len = 0;
    const char* p = yeptris_node_value(n, &len);
    return p == nullptr ? std::string() : std::string(p, len);
}

std::string raw_str(YeptrisNode n) {
    size_t len = 0;
    const char* p = yeptris_node_raw(n, &len);
    return p == nullptr ? std::string() : std::string(p, len);
}

/* Builds UTF-16/32 bytes (with BOM) of an ASCII/UTF-8 string; returns empty
 * for invalid input lengths (tests only feed well-formed text). */
std::string encode_utf(const std::string& s, int width, bool big_endian) {
    std::string out;
    const unsigned char bom16le[2] = {0xFF, 0xFE};
    const unsigned char bom16be[2] = {0xFE, 0xFF};
    const unsigned char bom32le[4] = {0xFF, 0xFE, 0x00, 0x00};
    const unsigned char bom32be[4] = {0x00, 0x00, 0xFE, 0xFF};
    if (width == 2) {
        out.append((const char*)(big_endian ? bom16be : bom16le), 2);
    } else {
        out.append((const char*)(big_endian ? bom32be : bom32le), 4);
    }
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp;
        size_t adv;
        if (c < 0x80) {
            cp = c;
            adv = 1;
        } else if (c < 0xE0 && i + 1 < s.size()) {
            cp = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)((unsigned char)s[i + 1] & 0x3F);
            adv = 2;
        } else if (c < 0xF0 && i + 2 < s.size()) {
            cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)((unsigned char)s[i + 1] & 0x3F) << 6) |
                 (uint32_t)((unsigned char)s[i + 2] & 0x3F);
            adv = 3;
        } else {
            cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)((unsigned char)s[i + 1] & 0x3F) << 12) |
                 ((uint32_t)((unsigned char)s[i + 2] & 0x3F) << 6) |
                 (uint32_t)((unsigned char)s[i + 3] & 0x3F);
            adv = 4;
        }
        i += adv;
        if (width == 2) {
            uint32_t hi = cp, lo = 0;
            if (cp >= 0x10000) {
                hi = 0xD800 + ((cp - 0x10000) >> 10);
                lo = 0xDC00 + ((cp - 0x10000) & 0x3FF);
            }
            for (int k = 0; k < (lo ? 2 : 1); k++) {
                uint32_t u = k == 0 ? hi : lo;
                unsigned char b[2] = {(unsigned char)(u & 0xFF), (unsigned char)(u >> 8)};
                if (big_endian) {
                    std::swap(b[0], b[1]);
                }
                out.append((const char*)b, 2);
            }
        } else {
            unsigned char b[4] = {(unsigned char)(cp & 0xFF), (unsigned char)((cp >> 8) & 0xFF),
                                  (unsigned char)((cp >> 16) & 0xFF),
                                  (unsigned char)((cp >> 24) & 0xFF)};
            if (big_endian) {
                std::swap(b[0], b[3]);
                std::swap(b[1], b[2]);
            }
            out.append((const char*)b, 4);
        }
    }
    return out;
}

struct Doc {
    YeptrisDocument d = nullptr;
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisJsonError err;
    bool has_err = false;
};

Doc parse_ex(const std::string& in, const YeptrisJsonParseOptions* o) {
    Doc r;
    r.d = yeptris_parse_json_ex(in.data(), in.size(), o, &r.st);
    r.has_err = yeptris_json_last_error(&r.err) == YEPTRIS_OK;
    return r;
}

void free_doc(Doc& r) {
    if (r.d != nullptr) {
        yeptris_document_free(r.d);
        r.d = nullptr;
    }
}

} // namespace

/* ---------------- duplicate keys ---------------- */

TEST(StrictJson, DuplicateKeyTopLevelDetail) {
    const std::string in = "{\"a\": 1, \"a\": 2}";
    Doc r = parse_ex(in, nullptr);
    ASSERT_EQ(r.d, nullptr);
    EXPECT_EQ(r.st, YEPTRIS_ERROR_PARSE);
    ASSERT_TRUE(r.has_err);
    EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
    EXPECT_EQ(r.err.offset, r.err.dup_off);
    EXPECT_EQ(r.err.line, 1u);
    EXPECT_EQ(r.err.col, 10u); /* the second key's opening quote */
    EXPECT_EQ(std::string(in, r.err.first_off, r.err.first_len), "\"a\"");
    EXPECT_EQ(std::string(in, r.err.dup_off, r.err.dup_len), "\"a\"");
    EXPECT_STREQ(r.err.path, "");
    /* legacy parse_json keeps the legacy duplicate behaviour */
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument d = yeptris_parse_json(in.data(), in.size(), &st);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(d, 0);
    EXPECT_EQ(yeptris_node_map_count(root), 2u);
    int64_t iv = 0;
    ASSERT_EQ(yeptris_node_int(yeptris_node_map_get(root, "a", 1), &iv), YEPTRIS_OK);
    EXPECT_EQ(iv, 1); /* first wins */
    yeptris_document_free(d);
}

TEST(StrictJson, DuplicateKeyNestedAndArrayPaths) {
    {
        const std::string in = "{\"a\":{\"b\":1,\"b\":2}}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
        EXPECT_STREQ(r.err.path, "/a");
        EXPECT_EQ(r.err.offset, 12u);
        EXPECT_EQ(r.err.col, 13u);
        EXPECT_EQ(std::string(in, r.err.first_off, r.err.first_len), "\"b\"");
        EXPECT_EQ(std::string(in, r.err.dup_off, r.err.dup_len), "\"b\"");
    }
    {
        const std::string in = "{\"x\":[{\"k\":1,\"k\":2}]}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
        EXPECT_STREQ(r.err.path, "/x/0");
        EXPECT_EQ(std::string(in, r.err.first_off, r.err.first_len), "\"k\"");
        EXPECT_EQ(std::string(in, r.err.dup_off, r.err.dup_len), "\"k\"");
    }
    {
        /* first duplicate in document order wins */
        const std::string in = "{\"a\":1,\"b\":2,\"a\":3,\"b\":4}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(r.err.offset, 13u);
        EXPECT_EQ(r.err.first_off, 1u);
    }
}

TEST(StrictJson, DuplicateKeysDecodedEqualityAndEscapes) {
    {
        const std::string in = "{\"a\":1,\"\\u0061\":2}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
        EXPECT_EQ(std::string(in, r.err.first_off, r.err.first_len), "\"a\"");
        EXPECT_EQ(std::string(in, r.err.dup_off, r.err.dup_len), "\"\\u0061\"");
        EXPECT_EQ(r.err.offset, 7u);
    }
    {
        const std::string in = "{\"\\u0061\":1,\"a\":2}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(std::string(in, r.err.first_off, r.err.first_len), "\"\\u0061\"");
        EXPECT_EQ(std::string(in, r.err.dup_off, r.err.dup_len), "\"a\"");
        EXPECT_STREQ(r.err.path, "");
    }
    {
        /* escapes on both sides still compare by decoded content */
        const std::string in = "{\"a\\nb\":1,\"a\\u000ab\":2}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
    }
    {
        /* distinct escaped spellings of distinct keys stay distinct */
        const std::string in = "{\"\\u0061\":1,\"\\u0062\":2}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_NE(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_OK);
        free_doc(r);
    }
}

TEST(StrictJson, DuplicateKeyPathEscapingAndTruncation) {
    {
        const std::string in = "{\"a/b\":{\"c~d\":1,\"c~d\":2}}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        EXPECT_STREQ(r.err.path, "/a~1b");
    }
    {
        const std::string in = "{\"c~d\":{\"x\":1,\"x\":2}}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        EXPECT_STREQ(r.err.path, "/c~0d");
    }
    {
        /* escaped key decoded into the pointer */
        const std::string in = "{\"\\u0061\":{\"z\":1,\"z\":2}}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        EXPECT_STREQ(r.err.path, "/a");
    }
    {
        /* a component that does not fit is dropped whole (boundary truncation) */
        std::string k1(100, 'a');
        std::string k2(200, 'b');
        std::string in = "{\"" + k1 + "\":{\"" + k2 + "\":{\"q\":1,\"q\":2}}}";
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        std::string want = "/" + k1; /* k2's component is dropped whole */
        EXPECT_STREQ(r.err.path, want.c_str());
        EXPECT_EQ(strlen(r.err.path), 101u);
    }
}

TEST(StrictJson, AllowDuplicateKeysKeepsPairsInOrder) {
    const std::string in = "{\"a\":1,\"b\":2,\"a\":3}";
    YeptrisJsonParseOptions o = opts_with(YEPTRIS_JSON_F_ALLOW_DUPLICATE_KEYS);
    Doc r = parse_ex(in, &o);
    ASSERT_NE(r.d, nullptr);
    EXPECT_EQ(r.st, YEPTRIS_OK);
    EXPECT_FALSE(r.has_err);
    YeptrisNode root = yeptris_document_root(r.d, 0);
    EXPECT_EQ(yeptris_node_map_count(root), 3u);
    const char* keys[3] = {"a", "b", "a"};
    int64_t vals[3] = {1, 2, 3};
    for (size_t i = 0; i < 3; i++) {
        YeptrisNode k = nullptr, v = nullptr;
        ASSERT_EQ(yeptris_node_map_at(root, i, &k, &v), 0);
        EXPECT_EQ(node_str(k), keys[i]);
        int64_t iv = 0;
        ASSERT_EQ(yeptris_node_int(v, &iv), YEPTRIS_OK);
        EXPECT_EQ(iv, vals[i]);
    }
    /* map_get first wins */
    int64_t first = 0;
    ASSERT_EQ(yeptris_node_int(yeptris_node_map_get(root, "a", 1), &first), YEPTRIS_OK);
    EXPECT_EQ(first, 1);
    free_doc(r);
}

TEST(StrictJson, SuccessfulParseClearsDetail) {
    const std::string dup = "{\"a\":1,\"a\":2}";
    Doc bad = parse_ex(dup, nullptr);
    ASSERT_EQ(bad.d, nullptr);
    ASSERT_TRUE(bad.has_err);
    /* the next successful strict-JSON face call clears the pending detail */
    Doc ok = parse_ex("{\"a\":1}", nullptr);
    ASSERT_NE(ok.d, nullptr);
    YeptrisJsonError keep;
    memset(&keep, 0x5A, sizeof(keep));
    EXPECT_EQ(yeptris_json_last_error(&keep), YEPTRIS_ERROR_NOT_FOUND);
    EXPECT_EQ(keep.code, 0x5A5A5A5Au); /* out untouched */
    free_doc(ok);
    /* legacy yeptris_parse_json is part of the same detail channel */
    bad = parse_ex(dup, nullptr);
    ASSERT_TRUE(bad.has_err);
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument d = yeptris_parse_json("{\"a\":1}", 7, &st);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(yeptris_json_last_error(&keep), YEPTRIS_ERROR_NOT_FOUND);
    yeptris_document_free(d);
    /* and its failures record a detail too */
    d = yeptris_parse_json("{\"a\":}", 6, &st);
    EXPECT_EQ(d, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    ASSERT_EQ(yeptris_json_last_error(&keep), YEPTRIS_OK);
    EXPECT_EQ(keep.code, (uint32_t)YEPTRIS_JSON_ERR_SYNTAX);
    EXPECT_EQ(keep.offset, 5u);
    /* NULL out -> ERROR_ARG */
    EXPECT_EQ(yeptris_json_last_error(nullptr), YEPTRIS_ERROR_ARG);
}

/* ---------------- raw tokens ---------------- */

TEST(StrictJson, RawTokensExactLexemes) {
    const std::string in =
        "{\"n\": 1.50, \"e\": 1e2, \"z\": -0, \"big\": 123456789012345678901234567890, "
        "\"s\": \"a\\nb\", \"b\": true, \"u\": null, \"arr\": [10, 20]}";
    YeptrisJsonParseOptions o = opts_with(YEPTRIS_JSON_F_RAW_TOKENS);
    Doc r = parse_ex(in, &o);
    ASSERT_NE(r.d, nullptr);
    YeptrisNode root = yeptris_document_root(r.d, 0);
    struct {
        const char* key;
        const char* raw;
    } cases[] = {
        {"n", "1.50"},      {"e", "1e2"},  {"z", "-0"},   {"big", "123456789012345678901234567890"},
        {"s", "\"a\\nb\""}, {"b", "true"}, {"u", "null"},
    };
    for (const auto& c : cases) {
        YeptrisNode v = yeptris_node_map_get(root, c.key, strlen(c.key));
        ASSERT_NE(v, nullptr) << c.key;
        EXPECT_EQ(raw_str(v), c.raw) << c.key;
        /* the raw bytes are a slice of the source buffer */
        size_t rl = 0;
        const char* rp = yeptris_node_raw(v, &rl);
        ASSERT_NE(rp, nullptr) << c.key;
        EXPECT_GE(rp, in.data());
        EXPECT_LE(rp + rl, in.data() + in.size());
    }
    /* a decoded string's raw keeps the escapes; its value is decoded */
    YeptrisNode s = yeptris_node_map_get(root, "s", 1);
    EXPECT_EQ(node_str(s), "a\nb");
    /* collections have no raw token */
    size_t rl = 99;
    YeptrisNode arr = yeptris_node_map_get(root, "arr", 3);
    ASSERT_NE(arr, nullptr);
    EXPECT_EQ(yeptris_node_raw(arr, &rl), nullptr);
    EXPECT_EQ(rl, 0u);
    /* keys are scalars too: their raw token includes the quotes */
    YeptrisNode k = nullptr, v = nullptr;
    ASSERT_EQ(yeptris_node_map_at(root, 0, &k, &v), 0);
    EXPECT_EQ(raw_str(k), "\"n\"");
    free_doc(r);
}

TEST(StrictJson, RawTokensOffByDefault) {
    const std::string in = "{\"n\": 1.50}";
    Doc r = parse_ex(in, nullptr);
    ASSERT_NE(r.d, nullptr);
    YeptrisNode root = yeptris_document_root(r.d, 0);
    YeptrisNode v = yeptris_node_map_get(root, "n", 1);
    ASSERT_NE(v, nullptr);
    size_t rl = 99;
    EXPECT_EQ(yeptris_node_raw(v, &rl), nullptr);
    EXPECT_EQ(rl, 0u);
    EXPECT_EQ(yeptris_node_raw(root, &rl), nullptr);
    EXPECT_EQ(yeptris_node_raw(nullptr, &rl), nullptr);
    /* a YAML-parsed document also has no raw tokens */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument y = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_NE(y, nullptr);
    YeptrisNode yr = yeptris_document_root(y, 0);
    EXPECT_EQ(yeptris_node_raw(yeptris_node_map_get(yr, "a", 1), &rl), nullptr);
    EXPECT_EQ(rl, 0u);
    yeptris_document_free(y);
    free_doc(r);
}

TEST(StrictJson, RawTokensUnderBomTranscode) {
    const std::string text = "{\"s\": \"a\\nb\", \"n\": 1.50}";
    const std::string enc = encode_utf(text, 2, false); /* UTF-16LE with BOM */
    YeptrisJsonParseOptions o = opts_with(YEPTRIS_JSON_F_RAW_TOKENS);
    o.bom_policy = YEPTRIS_JSON_BOM_TRANSCODE;
    Doc r = parse_ex(enc, &o);
    ASSERT_NE(r.d, nullptr);
    YeptrisNode root = yeptris_document_root(r.d, 0);
    YeptrisNode sv = yeptris_node_map_get(root, "s", 1);
    ASSERT_NE(sv, nullptr);
    EXPECT_EQ(node_str(sv), "a\nb");
    size_t rl = 0;
    const char* rp = yeptris_node_raw(sv, &rl);
    ASSERT_NE(rp, nullptr);
    EXPECT_EQ(std::string(rp, rl), "\"a\\nb\"");
    /* the raw token lives in the document-owned transcoded UTF-8 buffer,
     * not in the caller's UTF-16 bytes */
    EXPECT_TRUE(rp < enc.data() || rp >= enc.data() + enc.size());
    YeptrisNode nv = yeptris_node_map_get(root, "n", 1);
    EXPECT_EQ(raw_str(nv), "1.50");
    free_doc(r);
}

/* ---------------- non-finite literals ---------------- */

TEST(StrictJson, NonFiniteRejectedByDefault) {
    struct {
        const char* in;
        size_t off;
    } cases[] = {
        {"[NaN]", 1},       {"[Infinity]", 1},   {"[-Infinity]", 1},
        {"[+Infinity]", 1}, {"{\"a\": NaN}", 6}, {"NaN", 0},
    };
    for (const auto& c : cases) {
        Doc r = parse_ex(c.in, nullptr);
        ASSERT_EQ(r.d, nullptr) << c.in;
        EXPECT_EQ(r.st, YEPTRIS_ERROR_PARSE) << c.in;
        ASSERT_TRUE(r.has_err) << c.in;
        EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_NONFINITE) << c.in;
        EXPECT_EQ(r.err.offset, c.off) << c.in;
    }
    /* a malformed word is an ordinary syntax error, not NONFINITE */
    Doc r = parse_ex("{\"a\": NaNx}", nullptr);
    ASSERT_EQ(r.d, nullptr);
    ASSERT_TRUE(r.has_err);
    EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_SYNTAX);
    /* non-finite words are not map keys even when allowed */
    YeptrisJsonParseOptions o = opts_with(YEPTRIS_JSON_F_ALLOW_NONFINITE);
    Doc k = parse_ex("{NaN: 1}", &o);
    EXPECT_EQ(k.d, nullptr);
    EXPECT_EQ(k.st, YEPTRIS_ERROR_PARSE);
}

TEST(StrictJson, NonFiniteAllowedRepresentation) {
    const std::string in = "[NaN, Infinity, -Infinity, +Infinity]";
    YeptrisJsonParseOptions o =
        opts_with(YEPTRIS_JSON_F_ALLOW_NONFINITE | YEPTRIS_JSON_F_RAW_TOKENS);
    Doc r = parse_ex(in, &o);
    ASSERT_NE(r.d, nullptr);
    EXPECT_EQ(r.st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(r.d, 0);
    ASSERT_EQ(yeptris_node_seq_count(root), 4u);
    const char* names[4] = {".nan", ".inf", "-.inf", ".inf"};
    const char* raws[4] = {"NaN", "Infinity", "-Infinity", "+Infinity"};
    bool expect_nan[4] = {true, false, false, false};
    double expect_sign[4] = {0, 1, -1, 1};
    for (size_t i = 0; i < 4; i++) {
        YeptrisNode n = yeptris_node_seq_at(root, i);
        ASSERT_NE(n, nullptr);
        EXPECT_EQ(node_str(n), names[i]) << i;
        EXPECT_EQ(raw_str(n), raws[i]) << i;
        EXPECT_EQ(yeptris_node_tag_id(n), YEPTRIS_TAG_FLOAT) << i;
        EXPECT_EQ(yeptris_node_style(n), YEPTRIS_STYLE_PLAIN) << i;
        double d = 0.0;
        ASSERT_EQ(yeptris_node_float(n, &d), YEPTRIS_OK) << i;
        if (expect_nan[i]) {
            EXPECT_TRUE(std::isnan(d));
        } else {
            EXPECT_TRUE(std::isinf(d));
            EXPECT_EQ(d > 0 ? 1 : -1, expect_sign[i] > 0 ? 1 : -1);
        }
    }
    /* serialize_json never writes bare non-finite tokens: the word is
     * quoted (existing #937 law) and the image re-parses as strict JSON */
    size_t len = 0;
    char* out = yeptris_serialize_json(r.d, &len);
    ASSERT_NE(out, nullptr);
    std::string sj(out, len);
    free(out);
    EXPECT_EQ(sj, "[\".nan\", \".inf\", \"-.inf\", \".inf\"]\n");
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument back = yeptris_parse_json(sj.data(), sj.size(), &st);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    yeptris_document_free(back);
    free_doc(r);
}

/* ---------------- BOM policy ---------------- */

TEST(StrictJson, BomDefaultRejectAndSkipUtf8) {
    std::string in = "\xEF\xBB\xBF{\"k\":\"v\"}";
    {
        Doc r = parse_ex(in, nullptr);
        ASSERT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_PARSE);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_BOM);
        EXPECT_EQ(r.err.offset, 0u);
        EXPECT_EQ(r.err.line, 1u);
        EXPECT_EQ(r.err.col, 1u);
    }
    {
        YeptrisJsonParseOptions o = opts_with(0);
        o.bom_policy = YEPTRIS_JSON_BOM_SKIP_UTF8;
        Doc r = parse_ex(in, &o);
        ASSERT_NE(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_OK);
        YeptrisNode root = yeptris_document_root(r.d, 0);
        EXPECT_EQ(node_str(yeptris_node_map_get(root, "k", 1)), "v");
        free_doc(r);
    }
    {
        /* SKIP_UTF8 on BOM-less input is a no-op */
        YeptrisJsonParseOptions o = opts_with(0);
        o.bom_policy = YEPTRIS_JSON_BOM_SKIP_UTF8;
        Doc r = parse_ex("{\"k\":1}", &o);
        ASSERT_NE(r.d, nullptr);
        free_doc(r);
    }
    {
        /* SKIP_UTF8 does not transcode UTF-16: the BOM bytes are not UTF-8 JSON */
        const std::string u16 = encode_utf("{\"k\":1}", 2, false);
        YeptrisJsonParseOptions o = opts_with(0);
        o.bom_policy = YEPTRIS_JSON_BOM_SKIP_UTF8;
        Doc r = parse_ex(u16, &o);
        EXPECT_EQ(r.d, nullptr);
        EXPECT_NE(r.st, YEPTRIS_OK);
    }
}

TEST(StrictJson, BomTranscodeAllWidths) {
    const std::string text = "{\"k\":\"v\\u00e9\",\"n\":12}";
    const std::string want = "v\xC3\xA9";
    const int widths[2] = {2, 4};
    const bool ends[2] = {false, true};
    for (int w = 0; w < 2; w++) {
        for (int e = 0; e < 2; e++) {
            const std::string enc = encode_utf(text, widths[w], ends[e]);
            YeptrisJsonParseOptions o = opts_with(0);
            o.bom_policy = YEPTRIS_JSON_BOM_TRANSCODE;
            Doc r = parse_ex(enc, &o);
            ASSERT_NE(r.d, nullptr) << "width=" << widths[w] << " be=" << ends[e];
            EXPECT_EQ(r.st, YEPTRIS_OK);
            YeptrisNode root = yeptris_document_root(r.d, 0);
            YeptrisNode kv = yeptris_node_map_get(root, "k", 1);
            ASSERT_NE(kv, nullptr);
            EXPECT_EQ(node_str(kv), want);
            int64_t iv = 0;
            ASSERT_EQ(yeptris_node_int(yeptris_node_map_get(root, "n", 1), &iv), YEPTRIS_OK);
            EXPECT_EQ(iv, 12);
            free_doc(r);
        }
    }
    {
        /* BOM-less UTF-8 under TRANSCODE reads as UTF-8 */
        YeptrisJsonParseOptions o = opts_with(0);
        o.bom_policy = YEPTRIS_JSON_BOM_TRANSCODE;
        Doc r = parse_ex("{\"k\":\"v\"}", &o);
        ASSERT_NE(r.d, nullptr);
        free_doc(r);
    }
    {
        /* UTF-8 BOM under TRANSCODE is skipped like SKIP_UTF8 */
        YeptrisJsonParseOptions o = opts_with(0);
        o.bom_policy = YEPTRIS_JSON_BOM_TRANSCODE;
        const std::string b8 = "\xEF\xBB\xBF{\"k\":1}";
        Doc r = parse_ex(b8, &o);
        ASSERT_NE(r.d, nullptr);
        free_doc(r);
    }
    {
        /* ill-formed UTF-16 (a lone high surrogate) -> ERROR_ENCODING */
        YeptrisJsonParseOptions o = opts_with(0);
        o.bom_policy = YEPTRIS_JSON_BOM_TRANSCODE;
        std::string bad;
        bad.push_back((char)-1); /* 0xFF: BOM FE-less first byte */
        bad.push_back((char)-2); /* 0xFE */
        bad.push_back(0x00);
        bad.push_back((char)-40); /* 0xD8: U+D800, lone high surrogate */
        bad.push_back('}');
        bad.push_back(0x00);
        Doc r = parse_ex(bad, &o);
        ASSERT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_ENCODING);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_ENCODING);
    }
    {
        /* a UTF-8 BOM's syntax-error offsets index the parsed (post-BOM) buffer */
        YeptrisJsonParseOptions o = opts_with(0);
        o.bom_policy = YEPTRIS_JSON_BOM_SKIP_UTF8;
        const std::string b = "\xEF\xBB\xBF{\"a\":}";
        Doc r = parse_ex(b, &o);
        ASSERT_EQ(r.d, nullptr);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_SYNTAX);
        EXPECT_EQ(r.err.offset, 5u); /* '}' in the parsed buffer */
    }
}

/* ---------------- limits ---------------- */

TEST(StrictJson, ByteLimit) {
    const std::string in = "{\"a\":1}";
    {
        YeptrisJsonParseOptions o = opts_with(0);
        o.max_bytes = 6;
        Doc r = parse_ex(in, &o);
        ASSERT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_LIMIT);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_LIMIT);
    }
    {
        YeptrisJsonParseOptions o = opts_with(0);
        o.max_bytes = in.size(); /* exactly the length is allowed */
        Doc r = parse_ex(in, &o);
        ASSERT_NE(r.d, nullptr);
        free_doc(r);
    }
    {
        /* max_bytes = 0 means the library default */
        YeptrisJsonParseOptions o = opts_with(0);
        o.max_bytes = 0;
        Doc r = parse_ex(in, &o);
        ASSERT_NE(r.d, nullptr);
        free_doc(r);
    }
}

TEST(StrictJson, DepthLimit) {
    {
        YeptrisJsonParseOptions o = opts_with(0);
        o.max_depth = 2;
        Doc r = parse_ex("[[[1]]]", &o);
        ASSERT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_DEPTH);
        ASSERT_TRUE(r.has_err);
        EXPECT_EQ(r.err.code, (uint32_t)YEPTRIS_JSON_ERR_DEPTH);
        EXPECT_EQ(r.err.offset, 2u);
        EXPECT_EQ(r.err.line, 1u);
        EXPECT_EQ(r.err.col, 3u);
    }
    {
        YeptrisJsonParseOptions o = opts_with(0);
        o.max_depth = 3;
        Doc r = parse_ex("[[[1]]]", &o);
        ASSERT_NE(r.d, nullptr);
        free_doc(r);
    }
    {
        YeptrisJsonParseOptions o = opts_with(0);
        o.max_depth = 1;
        Doc r = parse_ex("[1]", &o);
        ASSERT_NE(r.d, nullptr);
        free_doc(r);
        Doc r2 = parse_ex("[[1]]", &o);
        ASSERT_EQ(r2.d, nullptr);
        ASSERT_TRUE(r2.has_err);
        EXPECT_EQ(r2.err.code, (uint32_t)YEPTRIS_JSON_ERR_DEPTH);
        EXPECT_EQ(r2.err.offset, 1u);
    }
    {
        /* the default is the strict grammar's 255 nested containers */
        std::string ok(255, '[');
        ok += '1';
        ok += std::string(255, ']');
        Doc a = parse_ex(ok, nullptr);
        ASSERT_NE(a.d, nullptr) << "255 nested containers must parse";
        free_doc(a);
        std::string deep(256, '[');
        deep += '1';
        deep += std::string(256, ']');
        Doc b = parse_ex(deep, nullptr);
        ASSERT_EQ(b.d, nullptr);
        EXPECT_EQ(b.st, YEPTRIS_ERROR_DEPTH);
        ASSERT_TRUE(b.has_err);
        EXPECT_EQ(b.err.code, (uint32_t)YEPTRIS_JSON_ERR_DEPTH);
        EXPECT_EQ(b.err.offset, 255u);
        EXPECT_EQ(b.err.col, 256u);
    }
}

/* ---------------- options ABI ---------------- */

TEST(StrictJson, OptionsVersioningAndValidation) {
    const std::string dup = "{\"a\":1,\"a\":2}";
    const std::string ok = "{\"a\":1}";
    {
        /* NULL opts = defaults: duplicate keys rejected */
        Doc r = parse_ex(dup, nullptr);
        EXPECT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_PARSE);
    }
    {
        /* a zero-initialized struct (size 0) = defaults */
        YeptrisJsonParseOptions z;
        memset(&z, 0, sizeof(z));
        Doc r = parse_ex(dup, &z);
        EXPECT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_PARSE);
        Doc g = parse_ex(ok, &z);
        ASSERT_NE(g.d, nullptr);
        free_doc(g);
    }
    {
        /* unknown flag bits -> ERROR_ARG (detail cleared) */
        YeptrisJsonParseOptions o = opts_with(1u << 9);
        Doc r = parse_ex(ok, &o);
        EXPECT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_ARG);
        EXPECT_FALSE(r.has_err);
    }
    {
        /* reserved must be 0 */
        YeptrisJsonParseOptions o = opts_with(0);
        o.reserved = 1;
        Doc r = parse_ex(ok, &o);
        EXPECT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_ARG);
    }
    {
        /* out-of-range bom_policy -> ERROR_ARG */
        YeptrisJsonParseOptions o = opts_with(0);
        o.bom_policy = 7;
        Doc r = parse_ex(ok, &o);
        EXPECT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_ARG);
    }
    {
        /* truncated older struct: size covers only `size` (defaults) */
        uint64_t raw[8];
        uint32_t sz = 4;
        memset(raw, 0, sizeof(raw));
        memcpy(raw, &sz, sizeof(sz));
        Doc r = parse_ex(dup, (const YeptrisJsonParseOptions*)raw);
        EXPECT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_PARSE);
    }
    {
        /* truncated struct covering size + flags: the flag applies, the rest
         * defaults (the size-versioned options law) */
        struct {
            uint32_t size;
            uint32_t flags;
        } trunc = {(uint32_t)sizeof(trunc), YEPTRIS_JSON_F_ALLOW_DUPLICATE_KEYS};
        Doc r = parse_ex(dup, (const YeptrisJsonParseOptions*)&trunc);
        ASSERT_NE(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_OK);
        free_doc(r);
    }
    {
        /* a truncated struct that covers size+flags but not max_bytes etc.
         * still parses a valid document */
        uint64_t raw[8];
        uint32_t hdr[2] = {8, YEPTRIS_JSON_F_RAW_TOKENS};
        memset(raw, 0, sizeof(raw));
        memcpy(raw, hdr, sizeof(hdr));
        const std::string doc = "{\"n\":1.50}";
        Doc r = parse_ex(doc, (const YeptrisJsonParseOptions*)raw);
        ASSERT_NE(r.d, nullptr);
        YeptrisNode root = yeptris_document_root(r.d, 0);
        EXPECT_EQ(raw_str(yeptris_node_map_get(root, "n", 1)), "1.50");
        free_doc(r);
    }
    {
        /* NULL data with nonzero len -> ERROR_ARG */
        YeptrisStatus st = YEPTRIS_OK;
        EXPECT_EQ(yeptris_parse_json_ex(nullptr, 3, nullptr, &st), nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
        /* NULL data with len 0 -> syntax error (empty is not a document) */
        st = YEPTRIS_OK;
        EXPECT_EQ(yeptris_parse_json_ex(nullptr, 0, nullptr, &st), nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    }
}

TEST(StrictJson, TabsAreWhitespaceAndScalarRootsWork) {
    {
        Doc r = parse_ex("\t{\"a\":\t1}\r\n", nullptr);
        ASSERT_NE(r.d, nullptr) << "RFC 8259 tabs are whitespace";
        free_doc(r);
    }
    {
        const std::string doc = "  1.50  ";
        Doc r = parse_ex(doc, nullptr);
        ASSERT_NE(r.d, nullptr);
        YeptrisNode root = yeptris_document_root(r.d, 0);
        EXPECT_EQ(node_str(root), "1.50");
        EXPECT_EQ(yeptris_node_tag_id(root), YEPTRIS_TAG_FLOAT);
        free_doc(r);
    }
    {
        const std::string doc = "\"hi\"";
        Doc r = parse_ex(doc, nullptr);
        ASSERT_NE(r.d, nullptr);
        EXPECT_EQ(node_str(yeptris_document_root(r.d, 0)), "hi");
        free_doc(r);
    }
    {
        const std::string doc = "null";
        Doc r = parse_ex(doc, nullptr);
        ASSERT_NE(r.d, nullptr);
        EXPECT_EQ(yeptris_node_tag_id(yeptris_document_root(r.d, 0)), YEPTRIS_TAG_NULL);
        free_doc(r);
    }
    {
        Doc r = parse_ex(" / ", nullptr); /* comments are still not JSON */
        EXPECT_EQ(r.d, nullptr);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_PARSE);
    }
}

TEST(StrictJson, SyntaxDetailMatchesLegacyParseJson) {
    struct Case {
        const char* in;
        size_t off;
    } cases[] = {
        {"", 0},       {"   ", 3},      {"{\"a\": 1 \"b\": 2}", 8},
        {"[1, 2", 5},  {"{\"a\":}", 5}, {"{\"a\": 1,}", 8},
        {"falsey", 5}, {"{1: 2}", 2},   {"[\"\xff\"]", 2}, /* encoding error at the bad byte */
    };
    for (const auto& c : cases) {
        size_t len = strlen(c.in);
        YeptrisStatus lst = YEPTRIS_OK;
        YeptrisDocument ld = yeptris_parse_json(c.in, len, &lst);
        YeptrisJsonError le;
        ASSERT_EQ(yeptris_json_last_error(&le), YEPTRIS_OK) << c.in;
        if (ld != nullptr) {
            yeptris_document_free(ld);
        }
        Doc r = parse_ex(std::string(c.in, len), nullptr);
        EXPECT_EQ(r.d, nullptr) << c.in;
        ASSERT_TRUE(r.has_err) << c.in;
        EXPECT_EQ(r.st, lst) << c.in;
        EXPECT_EQ(r.err.offset, c.off) << c.in;
        EXPECT_EQ(r.err.offset, le.offset) << c.in;
        EXPECT_EQ(r.err.code == (uint32_t)YEPTRIS_JSON_ERR_ENCODING ? YEPTRIS_ERROR_ENCODING
                                                                    : YEPTRIS_ERROR_PARSE,
                  lst)
            << c.in;
    }
}

/* ---------------- JSON pull extension ---------------- */

namespace {

struct Ev {
    int type = 0, style = 0, flow = 0, implicit = 0;
    std::string value;
    uint32_t line = 0, col = 0, end_line = 0, end_col = 0;
    bool operator==(const Ev& o) const {
        return type == o.type && style == o.style && flow == o.flow && implicit == o.implicit &&
               value == o.value && line == o.line && col == o.col && end_line == o.end_line &&
               end_col == o.end_col;
    }
};

Ev snap(const YeptrisEvent* e) {
    Ev o;
    o.type = (int)e->type;
    o.style = e->style;
    o.flow = e->flow;
    o.implicit = e->implicit;
    if (e->value != nullptr && e->value_len > 0) {
        o.value.assign(e->value, e->value_len);
    }
    o.line = e->line;
    o.col = e->col;
    o.end_line = e->end_line;
    o.end_col = e->end_col;
    return o;
}

std::vector<Ev> drain(YeptrisJsonPullParser p, YeptrisStatus* st) {
    std::vector<Ev> out;
    const YeptrisEvent* e;
    while ((e = yeptris_json_pull_next(p)) != nullptr) {
        out.push_back(snap(e));
    }
    *st = yeptris_json_pull_status(p, nullptr, nullptr);
    return out;
}

} // namespace

TEST(StrictJson, PullNewExParityWithLegacyPull) {
    const char* docs[] = {
        "{\"a\": [1, \"x\\ny\", true, null], \"b\": 2.5}",
        "  [1,2,{\"k\":\"v\"}]  ",
        "\"root\"",
        "\t{\"a\":\t1}\r\n",
        "{\"s\":\"\\u00e9\\ud83d\\ude00\"}",
    };
    for (const char* in : docs) {
        SCOPED_TRACE(in);
        size_t len = strlen(in);
        YeptrisStatus s1 = YEPTRIS_ERROR_INTERNAL;
        YeptrisJsonPullParser p1 = yeptris_json_pull_new(in, len);
        ASSERT_NE(p1, nullptr);
        std::vector<Ev> a = drain(p1, &s1);
        yeptris_json_pull_free(p1);
        YeptrisStatus s2 = YEPTRIS_ERROR_INTERNAL;
        YeptrisJsonPullParser p2 = yeptris_json_pull_new_ex(in, len, nullptr);
        ASSERT_NE(p2, nullptr);
        std::vector<Ev> b = drain(p2, &s2);
        yeptris_json_pull_free(p2);
        EXPECT_EQ(s2, s1);
        EXPECT_EQ(s2, YEPTRIS_OK);
        ASSERT_EQ(a.size(), b.size());
        for (size_t i = 0; i < a.size(); i++) {
            EXPECT_TRUE(a[i] == b[i]) << "event " << i;
        }
    }
}

TEST(StrictJson, PullNewExDuplicateDetailMatchesParse) {
    const std::string in = "{\"a\":{\"k\":1,\"k\":2}}";
    Doc r = parse_ex(in, nullptr);
    ASSERT_EQ(r.d, nullptr);
    ASSERT_TRUE(r.has_err);
    YeptrisJsonError pe = r.err;

    YeptrisJsonPullParser p = yeptris_json_pull_new_ex(in.data(), in.size(), nullptr);
    ASSERT_NE(p, nullptr);
    uint32_t line = 0, col = 0;
    EXPECT_EQ(yeptris_json_pull_status(p, &line, &col), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(line, pe.line);
    EXPECT_EQ(col, pe.col);
    EXPECT_EQ(yeptris_json_pull_next(p), nullptr); /* a rejection yields no events */
    size_t ro = 99, rl = 99;
    EXPECT_EQ(yeptris_json_pull_raw(p, &ro, &rl), 0);
    yeptris_json_pull_free(p);
    YeptrisJsonError e;
    ASSERT_EQ(yeptris_json_last_error(&e), YEPTRIS_OK);
    EXPECT_EQ(e.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
    EXPECT_EQ(e.offset, pe.offset);
    EXPECT_EQ(e.first_off, pe.first_off);
    EXPECT_EQ(e.first_len, pe.first_len);
    EXPECT_EQ(e.dup_off, pe.dup_off);
    EXPECT_EQ(e.dup_len, pe.dup_len);
    EXPECT_STREQ(e.path, "/a");

    /* ALLOW_DUPLICATE_KEYS yields the legacy events (duplicates in order) */
    YeptrisJsonParseOptions o = opts_with(YEPTRIS_JSON_F_ALLOW_DUPLICATE_KEYS);
    YeptrisJsonPullParser p2 = yeptris_json_pull_new_ex(in.data(), in.size(), &o);
    ASSERT_NE(p2, nullptr);
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    std::vector<Ev> ev = drain(p2, &st);
    yeptris_json_pull_free(p2);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_FALSE(ev.empty());
    YeptrisJsonPullParser p3 = yeptris_json_pull_new(in.data(), in.size());
    std::vector<Ev> ev3 = drain(p3, &st);
    yeptris_json_pull_free(p3);
    ASSERT_EQ(ev.size(), ev3.size());
    for (size_t i = 0; i < ev.size(); i++) {
        EXPECT_TRUE(ev[i] == ev3[i]);
    }
}

TEST(StrictJson, PullRawSpansAndNonFiniteEvents) {
    const std::string in =
        "{\"s\": \"a\\nb\", \"n\": 1.50, \"t\": true, \"f\": false, \"z\": null}";
    YeptrisJsonPullParser p = yeptris_json_pull_new_ex(in.data(), in.size(), nullptr);
    ASSERT_NE(p, nullptr);
    const YeptrisEvent* e;
    int scalars = 0, containers = 0;
    while ((e = yeptris_json_pull_next(p)) != nullptr) {
        size_t off = 12345, len = 0;
        int has = yeptris_json_pull_raw(p, &off, &len);
        if (e->type == YEPTRIS_EV_SCALAR) {
            scalars++;
            ASSERT_EQ(has, 1);
            EXPECT_LE(off + len, in.size());
            std::string raw = in.substr(off, len);
            if (e->style == YEPTRIS_STYLE_DOUBLE_QUOTED) {
                EXPECT_EQ(raw.front(), '"');
                EXPECT_EQ(raw.back(), '"');
                std::string dec(e->value, e->value_len);
                if (dec == "a\nb") {
                    EXPECT_EQ(raw, "\"a\\nb\""); /* escape kept untouched */
                } else {
                    EXPECT_EQ(raw, "\"" + dec + "\"");
                }
            } else {
                EXPECT_EQ(raw, std::string(e->value, e->value_len));
            }
        } else {
            containers++;
            EXPECT_EQ(has, 0);
        }
    }
    EXPECT_EQ(yeptris_json_pull_status(p, nullptr, nullptr), YEPTRIS_OK);
    EXPECT_GT(scalars, 0);
    EXPECT_GT(containers, 0);
    EXPECT_EQ(yeptris_json_pull_raw(nullptr, nullptr, nullptr), 0);
    yeptris_json_pull_free(p);
    /* before any event -> 0 */
    p = yeptris_json_pull_new_ex(in.data(), in.size(), nullptr);
    ASSERT_NE(p, nullptr);
    size_t off = 1, len = 1;
    EXPECT_EQ(yeptris_json_pull_raw(p, &off, &len), 0);
    yeptris_json_pull_free(p);

    /* non-finite events under ALLOW_NONFINITE: values are the input words,
     * raw spans are the same lexeme */
    const std::string nf = "[NaN, Infinity, -Infinity, +Infinity]";
    YeptrisJsonParseOptions o = opts_with(YEPTRIS_JSON_F_ALLOW_NONFINITE);
    p = yeptris_json_pull_new_ex(nf.data(), nf.size(), &o);
    ASSERT_NE(p, nullptr);
    std::vector<std::string> vals;
    std::vector<std::string> raws;
    while ((e = yeptris_json_pull_next(p)) != nullptr) {
        if (e->type == YEPTRIS_EV_SCALAR) {
            vals.push_back(std::string(e->value, e->value_len));
            size_t ro = 0, rl = 0;
            ASSERT_EQ(yeptris_json_pull_raw(p, &ro, &rl), 1);
            raws.push_back(nf.substr(ro, rl));
        }
    }
    EXPECT_EQ(yeptris_json_pull_status(p, nullptr, nullptr), YEPTRIS_OK);
    yeptris_json_pull_free(p);
    std::vector<std::string> want = {"NaN", "Infinity", "-Infinity", "+Infinity"};
    EXPECT_EQ(vals, want);
    EXPECT_EQ(raws, want);

    /* default opts: the same input is a NONFINITE rejection */
    p = yeptris_json_pull_new_ex(nf.data(), nf.size(), nullptr);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(yeptris_json_pull_status(p, nullptr, nullptr), YEPTRIS_ERROR_PARSE);
    YeptrisJsonError err;
    ASSERT_EQ(yeptris_json_last_error(&err), YEPTRIS_OK);
    EXPECT_EQ(err.code, (uint32_t)YEPTRIS_JSON_ERR_NONFINITE);
    yeptris_json_pull_free(p);
}

TEST(StrictJson, PullNewExBomAndLimits) {
    {
        const std::string text = "{\"k\":\"v\"}";
        const std::string enc = encode_utf(text, 2, false);
        YeptrisJsonParseOptions o = opts_with(0);
        o.bom_policy = YEPTRIS_JSON_BOM_TRANSCODE;
        YeptrisJsonPullParser p = yeptris_json_pull_new_ex(enc.data(), enc.size(), &o);
        ASSERT_NE(p, nullptr);
        std::vector<Ev> evs;
        const YeptrisEvent* e;
        while ((e = yeptris_json_pull_next(p)) != nullptr) {
            evs.push_back(snap(e));
        }
        EXPECT_EQ(yeptris_json_pull_status(p, nullptr, nullptr), YEPTRIS_OK);
        /* the value event decodes the UTF-16 string correctly; its raw span
         * indexes the puller-owned TRANSCODED buffer (small offsets) */
        bool saw_v = false, saw_raw = false;
        for (size_t i = 0; i < evs.size(); i++) {
            if (evs[i].type == YEPTRIS_EV_SCALAR && evs[i].value == "v") {
                saw_v = true;
            }
        }
        EXPECT_TRUE(saw_v);
        yeptris_json_pull_free(p);
        /* walk again to check raw offsets on the transcoded buffer */
        p = yeptris_json_pull_new_ex(enc.data(), enc.size(), &o);
        ASSERT_NE(p, nullptr);
        while ((e = yeptris_json_pull_next(p)) != nullptr) {
            if (e->type == YEPTRIS_EV_SCALAR && e->value_len == 1 && e->value[0] == 'k') {
                size_t ro = 999, rl = 0;
                ASSERT_EQ(yeptris_json_pull_raw(p, &ro, &rl), 1);
                EXPECT_EQ(ro, 1u); /* `"k"` at index 1 of the 9-byte UTF-8 buffer */
                EXPECT_EQ(rl, 3u);
                saw_raw = true;
            }
        }
        EXPECT_TRUE(saw_raw);
        yeptris_json_pull_free(p);
    }
    {
        const char* in = "{\"k\":1}";
        size_t len = strlen(in);
        YeptrisJsonParseOptions o = opts_with(0);
        o.max_bytes = 3;
        YeptrisJsonPullParser p = yeptris_json_pull_new_ex(in, len, &o);
        ASSERT_NE(p, nullptr);
        EXPECT_EQ(yeptris_json_pull_status(p, nullptr, nullptr), YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(yeptris_json_pull_next(p), nullptr);
        YeptrisJsonError e;
        ASSERT_EQ(yeptris_json_last_error(&e), YEPTRIS_OK);
        EXPECT_EQ(e.code, (uint32_t)YEPTRIS_JSON_ERR_LIMIT);
        yeptris_json_pull_free(p);
    }
    {
        const char* in = "[[[1]]]";
        size_t len = strlen(in);
        YeptrisJsonParseOptions o = opts_with(0);
        o.max_depth = 2;
        YeptrisJsonPullParser p = yeptris_json_pull_new_ex(in, len, &o);
        ASSERT_NE(p, nullptr);
        EXPECT_EQ(yeptris_json_pull_status(p, nullptr, nullptr), YEPTRIS_ERROR_DEPTH);
        EXPECT_EQ(yeptris_json_pull_next(p), nullptr);
        YeptrisJsonError e;
        ASSERT_EQ(yeptris_json_last_error(&e), YEPTRIS_OK);
        EXPECT_EQ(e.code, (uint32_t)YEPTRIS_JSON_ERR_DEPTH);
        EXPECT_EQ(e.offset, 2u);
        yeptris_json_pull_free(p);
    }
    {
        /* BOM rejected by default with detail BOM */
        const std::string b = "\xEF\xBB\xBF{\"k\":1}";
        YeptrisJsonPullParser p = yeptris_json_pull_new_ex(b.data(), b.size(), nullptr);
        ASSERT_NE(p, nullptr);
        EXPECT_EQ(yeptris_json_pull_status(p, nullptr, nullptr), YEPTRIS_ERROR_PARSE);
        YeptrisJsonError e;
        ASSERT_EQ(yeptris_json_last_error(&e), YEPTRIS_OK);
        EXPECT_EQ(e.code, (uint32_t)YEPTRIS_JSON_ERR_BOM);
        EXPECT_EQ(e.offset, 0u);
        yeptris_json_pull_free(p);
    }
    {
        /* invalid options -> NULL */
        YeptrisJsonParseOptions o = opts_with(1u << 11);
        EXPECT_EQ(yeptris_json_pull_new_ex("{}", 2, &o), nullptr);
        EXPECT_EQ(yeptris_json_pull_new_ex(nullptr, 2, nullptr), nullptr);
    }
}
