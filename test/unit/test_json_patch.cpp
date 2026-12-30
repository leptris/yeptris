// test_json_patch.cpp — JSON Patch (RFC 6902) and JSON Merge Patch
// (RFC 7396) over the builder, issues #1946: the RFC vectors, the
// json-patch-tests corpus, atomicity (a failing op leaves the document
// untouched), the error channel's op/path detail, and the copy law.
#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include <yeptris.h>
#include <yeptris/dom.h>
#include <yeptris/json.h>
#include <yeptris/parse.h>
#include <yeptris/query.h>

#ifndef TEST_JSON_PATCH_CORPUS_DIR
#define TEST_JSON_PATCH_CORPUS_DIR ""
#endif

namespace {

// ---- public-API DOM helpers (clone a subtree, dump it as JSON) --------

static YeptrisNode clone_node(YeptrisDocument dst, YeptrisNode src) {
    if (src == nullptr) {
        return nullptr;
    }
    YeptrisNodeKind k = yeptris_node_kind(src);
    if (k == YEPTRIS_NODE_MAPPING) {
        YeptrisNode m = yeptris_node_new_mapping(dst);
        size_t n = yeptris_node_map_count(src);
        for (size_t i = 0; i < n; i++) {
            YeptrisNode key = nullptr;
            YeptrisNode val = nullptr;
            if (yeptris_node_map_at(src, i, &key, &val) != 0) {
                break;
            }
            YeptrisNode ck = clone_node(dst, key);
            YeptrisNode cv = clone_node(dst, val);
            if (ck == nullptr || cv == nullptr || yeptris_node_map_add_node(m, ck, cv) != 0) {
                return nullptr;
            }
        }
        return m;
    }
    if (k == YEPTRIS_NODE_SEQUENCE) {
        YeptrisNode s = yeptris_node_new_sequence(dst);
        size_t n = yeptris_node_seq_count(src);
        for (size_t i = 0; i < n; i++) {
            YeptrisNode c = clone_node(dst, yeptris_node_seq_at(src, i));
            if (c == nullptr || yeptris_node_seq_add(s, c) != 0) {
                return nullptr;
            }
        }
        return s;
    }
    size_t len = 0;
    const char* v = yeptris_node_value(src, &len);
    YeptrisScalarStyle style = yeptris_node_style(src);
    if (style == YEPTRIS_STYLE_ANY) {
        style = YEPTRIS_STYLE_PLAIN;
    }
    return yeptris_node_new_scalar(dst, v != nullptr ? v : "", len, style);
}

// The subtree's JSON text: clone into a fresh document and serialize.
static std::string dump_node(YeptrisNode n) {
    YeptrisDocument d = yeptris_document_new();
    if (d == nullptr) {
        return "";
    }
    YeptrisNode c = clone_node(d, n);
    if (c == nullptr || yeptris_document_set_root(d, c) != 0) {
        yeptris_document_free(d);
        return "";
    }
    size_t len = 0;
    char* s = yeptris_serialize_json(d, &len);
    std::string out(s != nullptr ? s : "", s != nullptr ? len : 0);
    std::free(s);
    yeptris_document_free(d);
    return out;
}

static bool scalar_eq(YeptrisNode a, YeptrisNode b) {
    YeptrisTagId ta = yeptris_node_tag_id(a);
    YeptrisTagId tb = yeptris_node_tag_id(b);
    size_t la = 0;
    size_t lb = 0;
    const char* va = yeptris_node_value(a, &la);
    const char* vb = yeptris_node_value(b, &lb);
    int a_num = ta == YEPTRIS_TAG_INT || ta == YEPTRIS_TAG_FLOAT;
    int b_num = tb == YEPTRIS_TAG_INT || tb == YEPTRIS_TAG_FLOAT;
    if (a_num && b_num) {
        std::string sa(va, la);
        std::string sb(vb, lb);
        char* ea = nullptr;
        char* eb = nullptr;
        double da = strtod(sa.c_str(), &ea);
        double db = strtod(sb.c_str(), &eb);
        return da == db;
    }
    if (ta != tb) {
        return false;
    }
    if (ta == YEPTRIS_TAG_NULL) {
        return true;
    }
    if (ta == YEPTRIS_TAG_BOOL) {
        // both spell true/false in JSON text
        return la == lb && memcmp(va, vb, la) == 0;
    }
    return la == lb && (la == 0 || memcmp(va, vb, la) == 0);
}

static bool node_equal(YeptrisNode a, YeptrisNode b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    YeptrisNodeKind ka = yeptris_node_kind(a);
    YeptrisNodeKind kb = yeptris_node_kind(b);
    if (ka != kb) {
        return false;
    }
    if (ka == YEPTRIS_NODE_SCALAR) {
        return scalar_eq(a, b);
    }
    if (ka == YEPTRIS_NODE_SEQUENCE) {
        size_t na = yeptris_node_seq_count(a);
        size_t nb = yeptris_node_seq_count(b);
        if (na != nb) {
            return false;
        }
        for (size_t i = 0; i < na; i++) {
            if (!node_equal(yeptris_node_seq_at(a, i), yeptris_node_seq_at(b, i))) {
                return false;
            }
        }
        return true;
    }
    if (ka == YEPTRIS_NODE_MAPPING) {
        size_t na = yeptris_node_map_count(a);
        size_t nb = yeptris_node_map_count(b);
        if (na != nb) {
            return false;
        }
        for (size_t i = 0; i < na; i++) {
            YeptrisNode ka_node = nullptr;
            YeptrisNode va = nullptr;
            if (yeptris_node_map_at(a, i, &ka_node, &va) != 0) {
                return false;
            }
            size_t klen = 0;
            const char* kp = yeptris_node_value(ka_node, &klen);
            YeptrisNode vb = yeptris_node_map_get(b, kp != nullptr ? kp : "", klen);
            if (vb == nullptr || !node_equal(va, vb)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

// JSON text equality (semantic: object member order is irrelevant).
static bool json_text_equal(const std::string& a, const std::string& b) {
    YeptrisStatus sa = YEPTRIS_OK;
    YeptrisStatus sb = YEPTRIS_OK;
    YeptrisDocument da = yeptris_parse_json(a.c_str(), a.size(), &sa);
    YeptrisDocument db = yeptris_parse_json(b.c_str(), b.size(), &sb);
    bool eq = false;
    if (da != nullptr && db != nullptr && sa == YEPTRIS_OK && sb == YEPTRIS_OK) {
        eq = node_equal(yeptris_document_root(da, 0), yeptris_document_root(db, 0));
    }
    yeptris_document_free(da);
    yeptris_document_free(db);
    return eq;
}

struct PatchRun {
    YeptrisStatus st = YEPTRIS_OK;
    std::string out;    // serialized result on success
    std::string before; // serialized document before the call
    std::string after;  // serialized document after the call (the atomicity pin)
    std::string err;    // yeptris_last_error message on failure
};

static std::string serialize_doc(YeptrisDocument d) {
    size_t l = 0;
    char* s = yeptris_serialize_json(d, &l);
    std::string out(s != nullptr ? s : "", s != nullptr ? l : 0);
    std::free(s);
    return out;
}

static PatchRun run_patch(const std::string& doc, const std::string& patch) {
    PatchRun r;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json(doc.c_str(), doc.size(), &st);
    if (d == nullptr) {
        r.st = st;
        return r;
    }
    r.before = serialize_doc(d);
    YeptrisStatus pst = YEPTRIS_OK;
    r.st = yeptris_json_patch(d, patch.c_str(), patch.size(), &pst);
    if (r.st == YEPTRIS_OK) {
        r.out = serialize_doc(d);
    } else {
        uint32_t line = 0;
        uint32_t col = 0;
        const char* m = yeptris_last_error(&line, &col);
        r.err = m != nullptr ? m : "";
    }
    r.after = serialize_doc(d);
    yeptris_document_free(d);
    return r;
}

static std::string run_merge(const std::string& doc, const std::string& patch,
                             YeptrisStatus* out_st) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json(doc.c_str(), doc.size(), &st);
    if (d == nullptr) {
        if (out_st != nullptr) {
            *out_st = st;
        }
        return "";
    }
    YeptrisStatus pst = YEPTRIS_OK;
    YeptrisStatus r = yeptris_json_merge_patch(d, patch.c_str(), patch.size(), &pst);
    std::string out;
    if (r == YEPTRIS_OK) {
        size_t ol = 0;
        char* os = yeptris_serialize_json(d, &ol);
        out.assign(os != nullptr ? os : "", os != nullptr ? ol : 0);
        std::free(os);
    }
    yeptris_document_free(d);
    if (out_st != nullptr) {
        *out_st = r;
    }
    return out;
}

static std::string read_file(const std::string& path) {
    std::ifstream f(path);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static YeptrisNode member(YeptrisNode obj, const char* key) {
    return yeptris_node_map_get(obj, key, strlen(key));
}

} // namespace

// ---- RFC 6902 Appendix A ------------------------------------------------

TEST(JsonPatch, Rfc6902AppendixA) {
    struct Vec {
        const char* doc;
        const char* patch;
        const char* expected;
    };
    const Vec vecs[] = {
        // A.1 Adding an Object Member
        {"{\"foo\":\"bar\"}", "[{\"op\":\"add\",\"path\":\"/baz\",\"value\":\"qux\"}]",
         "{\"foo\":\"bar\",\"baz\":\"qux\"}"},
        // A.2 Adding an Array Element
        {"{\"foo\":[\"bar\",\"baz\"]}", "[{\"op\":\"add\",\"path\":\"/foo/1\",\"value\":\"qux\"}]",
         "{\"foo\":[\"bar\",\"qux\",\"baz\"]}"},
        // A.3 Removing an Object Member
        {"{\"baz\":\"qux\",\"foo\":\"bar\"}", "[{\"op\":\"remove\",\"path\":\"/baz\"}]",
         "{\"foo\":\"bar\"}"},
        // A.4 Removing an Array Element
        {"{\"foo\":[\"bar\",\"qux\",\"baz\"]}", "[{\"op\":\"remove\",\"path\":\"/foo/1\"}]",
         "{\"foo\":[\"bar\",\"baz\"]}"},
        // A.5 Replacing a Value
        {"{\"baz\":\"qux\",\"foo\":\"bar\"}",
         "[{\"op\":\"replace\",\"path\":\"/baz\",\"value\":\"boo\"}]",
         "{\"foo\":\"bar\",\"baz\":\"boo\"}"},
        // A.6 Moving a Value
        {"{\"foo\":{\"bar\":\"baz\",\"waldo\":\"fred\"},\"qux\":{\"corge\":\"grault\"}}",
         "[{\"op\":\"move\",\"from\":\"/foo/waldo\",\"path\":\"/qux/thud\"}]",
         "{\"foo\":{\"bar\":\"baz\"},\"qux\":{\"corge\":\"grault\",\"thud\":\"fred\"}}"},
        // A.7 Moving an Array Element
        {"{\"foo\":[\"all\",\"grass\",\"cows\",\"eat\"]}",
         "[{\"op\":\"move\",\"from\":\"/foo/1\",\"path\":\"/foo/3\"}]",
         "{\"foo\":[\"all\",\"cows\",\"eat\",\"grass\"]}"},
        // A.8 Testing a Value: Success
        {"{\"baz\":\"qux\",\"foo\":[\"a\",2,\"c\"]}",
         "[{\"op\":\"test\",\"path\":\"/baz\",\"value\":\"qux\"},"
         "{\"op\":\"test\",\"path\":\"/foo/1\",\"value\":2}]",
         "{\"baz\":\"qux\",\"foo\":[\"a\",2,\"c\"]}"},
        // A.10 Adding a nested Member Object
        {"{\"foo\":\"bar\"}",
         "[{\"op\":\"add\",\"path\":\"/child\",\"value\":{\"grandchild\":{}}}]",
         "{\"foo\":\"bar\",\"child\":{\"grandchild\":{}}}"},
        // A.11 Ignoring Unrecognized Elements
        {"{\"foo\":\"bar\"}", "[{\"op\":\"add\",\"path\":\"/baz\",\"value\":\"qux\",\"xyz\":123}]",
         "{\"foo\":\"bar\",\"baz\":\"qux\"}"},
        // A.14 ~ Escape Ordering
        {"{\"/\":9,\"~1\":10}", "[{\"op\":\"test\",\"path\":\"/~01\",\"value\":10}]",
         "{\"/\":9,\"~1\":10}"},
        // A.16 Adding an Array Value
        {"{\"foo\":[\"bar\"]}",
         "[{\"op\":\"add\",\"path\":\"/foo/-\",\"value\":[\"abc\",\"def\"]}]",
         "{\"foo\":[\"bar\",[\"abc\",\"def\"]]}"},
    };
    for (const Vec& v : vecs) {
        PatchRun r = run_patch(v.doc, v.patch);
        EXPECT_EQ(r.st, YEPTRIS_OK) << v.patch;
        EXPECT_TRUE(json_text_equal(r.out, v.expected)) << v.patch << " -> " << r.out;
    }
}

TEST(JsonPatch, Rfc6902AppendixAErrors) {
    struct Vec {
        const char* doc;
        const char* patch;
    };
    const Vec vecs[] = {
        // A.9 Testing a Value: Error
        {"{\"baz\":\"qux\"}", "[{\"op\":\"test\",\"path\":\"/baz\",\"value\":\"bar\"}]"},
        // A.12 Adding to a Non-existent Target
        {"{\"foo\":\"bar\"}", "[{\"op\":\"add\",\"path\":\"/baz/bat\",\"value\":\"qux\"}]"},
        // 4.1 add with missing object
        {"{\"q\":{\"bar\":2}}", "[{\"op\":\"add\",\"path\":\"/a/b\",\"value\":1}]"},
        // A.15 Comparing Strings and Numbers
        {"{\"/\":9,\"~1\":10}", "[{\"op\":\"test\",\"path\":\"/~01\",\"value\":\"10\"}]"},
    };
    for (const Vec& v : vecs) {
        PatchRun r = run_patch(v.doc, v.patch);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_PATCH) << v.patch;
        EXPECT_EQ(r.after, r.before) << v.patch; // atomicity: byte-identical
        EXPECT_FALSE(r.err.empty()) << v.patch;
    }
}

// ---- RFC 7396 JSON Merge Patch ------------------------------------------

TEST(JsonMergePatch, Rfc7396Examples) {
    struct Vec {
        const char* doc;
        const char* patch;
        const char* expected;
    };
    const Vec vecs[] = {
        {"{\"a\":\"b\"}", "{\"a\":\"c\"}", "{\"a\":\"c\"}"},
        {"{\"a\":\"b\"}", "{\"b\":\"c\"}", "{\"a\":\"b\",\"b\":\"c\"}"},
        {"{\"a\":\"b\"}", "{\"a\":null}", "{}"},
        {"{\"a\":\"b\",\"b\":\"c\"}", "{\"a\":null}", "{\"b\":\"c\"}"},
        {"{\"a\":[\"b\"]}", "{\"a\":\"c\"}", "{\"a\":\"c\"}"},
        {"{\"a\":\"c\"}", "{\"a\":[\"b\"]}", "{\"a\":[\"b\"]}"},
        {"{\"a\":{\"b\":\"c\"}}", "{\"a\":{\"b\":\"d\",\"c\":null}}", "{\"a\":{\"b\":\"d\"}}"},
        {"{\"a\":[{\"b\":\"c\"}]}", "{\"a\":[1]}", "{\"a\":[1]}"},
        {"[\"a\",\"b\"]", "[\"c\",\"d\"]", "[\"c\",\"d\"]"},
        {"{\"a\":\"b\"}", "[\"c\"]", "[\"c\"]"},
        {"{\"a\":\"foo\"}", "null", "null"},
        {"{\"a\":\"foo\"}", "\"bar\"", "\"bar\""},
        {"{\"e\":null}", "{\"a\":1}", "{\"e\":null,\"a\":1}"},
        {"[1,2]", "{\"a\":\"b\",\"c\":null}", "{\"a\":\"b\"}"},
        {"{}", "{\"a\":{\"bb\":{\"ccc\":null}}}", "{\"a\":{\"bb\":{}}}"},
    };
    for (const Vec& v : vecs) {
        YeptrisStatus st = YEPTRIS_OK;
        std::string out = run_merge(v.doc, v.patch, &st);
        EXPECT_EQ(st, YEPTRIS_OK) << v.patch;
        EXPECT_TRUE(json_text_equal(out, v.expected)) << v.patch << " -> " << out;
    }
}

// ---- atomicity: a failing op leaves the document byte-identical ---------

TEST(JsonPatch, AtomicityOnFailure) {
    // an op that succeeds followed by one that fails: the first op's
    // effect must NOT be visible (the whole patch rolls back)
    const std::string doc = "{\"a\":[1,2,3],\"b\":{\"c\":\"x\"}}";
    const std::string patch = "[{\"op\":\"add\",\"path\":\"/a/0\",\"value\":9},"
                              "{\"op\":\"test\",\"path\":\"/b/c\",\"value\":\"nope\"}]";
    PatchRun r = run_patch(doc, patch);
    EXPECT_EQ(r.st, YEPTRIS_ERROR_PATCH);
    EXPECT_EQ(r.out, "");
    EXPECT_EQ(r.after, r.before);
    EXPECT_NE(r.before.find("\"c\": \"x\""), std::string::npos) << r.before;

    // the same patch through the real API: the document serializes to the
    // exact bytes it carried before the failed call
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json(doc.c_str(), doc.size(), &st);
    ASSERT_NE(d, nullptr);
    size_t l0 = 0;
    char* s0 = yeptris_serialize_json(d, &l0);
    std::string before(s0 != nullptr ? s0 : "", l0);
    std::free(s0);

    YeptrisStatus pst = YEPTRIS_OK;
    YeptrisStatus rc = yeptris_json_patch(d, patch.c_str(), patch.size(), &pst);
    EXPECT_EQ(rc, YEPTRIS_ERROR_PATCH);
    EXPECT_EQ(pst, YEPTRIS_ERROR_PATCH);

    size_t l1 = 0;
    char* s1 = yeptris_serialize_json(d, &l1);
    std::string after(s1 != nullptr ? s1 : "", l1);
    std::free(s1);
    EXPECT_EQ(after, before);

    // the error channel names the operation index and its path
    uint32_t line = 0;
    uint32_t col = 0;
    const char* msg = yeptris_last_error(&line, &col);
    std::string err(msg != nullptr ? msg : "");
    EXPECT_NE(err.find("op 1"), std::string::npos) << err;
    EXPECT_NE(err.find("/b/c"), std::string::npos) << err;
    yeptris_document_free(d);
}

TEST(JsonPatch, AtomicityOnMalformedOperation) {
    // every failure class leaves the document untouched: a missing member,
    // an unknown op, a bad path, an out-of-range index, a prefix move
    const std::string doc = "{\"a\":[\"x\"],\"b\":1}";
    const char* patches[] = {
        "[{\"op\":\"add\",\"path\":\"/c\",\"value\":1},{\"op\":\"add\",\"path\":\"/b\"}]",
        "[{\"op\":\"spam\",\"path\":\"/b\"}]",
        "[{\"op\":\"remove\",\"path\":\"/a/5\"}]",
        "[{\"op\":\"add\",\"path\":\"/a/01\",\"value\":1}]",
        "[{\"op\":\"move\",\"from\":\"/a\",\"path\":\"/a/0/b\"}]",
        "[{\"op\":\"copy\",\"from\":\"/nope\",\"path\":\"/c\"}]",
        "[{\"op\":\"remove\",\"path\":\"\"}]",
        "[{\"op\":\"add\",\"path\":\"noslash\",\"value\":1}]",
    };
    for (const char* p : patches) {
        PatchRun r = run_patch(doc, p);
        EXPECT_EQ(r.st, YEPTRIS_ERROR_PATCH) << p;
        EXPECT_EQ(r.after, r.before) << p;
    }
}

TEST(JsonPatch, ArgumentParseAndShapeErrors) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json("{\"a\":1}", 7, &st);
    ASSERT_NE(d, nullptr);
    YeptrisStatus pst = YEPTRIS_OK;
    EXPECT_EQ(yeptris_json_patch(nullptr, "[]", 2, &pst), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(pst, YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_json_patch(d, nullptr, 0, &pst), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_json_patch(d, "{not json", 9, &pst), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(yeptris_json_patch(d, "{\"op\":\"add\"}", 13, &pst), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(yeptris_json_merge_patch(d, "{not json", 9, &pst), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(yeptris_json_merge_patch(nullptr, "{}", 2, &pst), YEPTRIS_ERROR_ARG);
    yeptris_document_free(d);

    // an empty document has no JSON image: ARG, and nothing is touched
    YeptrisDocument e = yeptris_document_new();
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(yeptris_json_patch(e, "[]", 2, &pst), YEPTRIS_ERROR_ARG);
    yeptris_document_free(e);
}

// The copy law: after a successful patch the document is fully usable
// (root, serialization, further patches) — and a second patch sees the
// first patch's result.
TEST(JsonPatch, SuccessivePatchesAndCopyLaw) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json("{\"a\":1}", 7, &st);
    ASSERT_NE(d, nullptr);
    YeptrisStatus pst = YEPTRIS_OK;
    const char* p1 = "[{\"op\":\"add\",\"path\":\"/b\",\"value\":2}]";
    EXPECT_EQ(yeptris_json_patch(d, p1, strlen(p1), &pst), YEPTRIS_OK);
    const char* p2 = "[{\"op\":\"replace\",\"path\":\"/a\",\"value\":3}]";
    EXPECT_EQ(yeptris_json_patch(d, p2, strlen(p2), &pst), YEPTRIS_OK);
    const std::string out = serialize_doc(d);
    EXPECT_TRUE(json_text_equal(out, "{\"a\":3,\"b\":2}")) << out;
    YeptrisNode root = yeptris_document_root(d, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
    yeptris_document_free(d);
}

// A YAML document (lazy record tape) patches through its JSON image.
TEST(JsonPatch, YamlDocumentPatchesThroughItsJsonImage) {
    const std::string yaml = "items:\n  - one\n  - two\ncount: 2\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(yaml.c_str(), yaml.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(d, nullptr);
    YeptrisStatus pst = YEPTRIS_OK;
    const char* patch = "[{\"op\":\"add\",\"path\":\"/items/-\",\"value\":\"three\"}]";
    EXPECT_EQ(yeptris_json_patch(d, patch, strlen(patch), &pst), YEPTRIS_OK);
    const std::string out = serialize_doc(d);
    EXPECT_TRUE(json_text_equal(out, "{\"items\":[\"one\",\"two\",\"three\"],\"count\":2}")) << out;
    yeptris_document_free(d);
}

// Value equality for `test`: numbers compare by value (1 == 1.0), an
// int never equals its string, and object member order is irrelevant.
TEST(JsonPatch, TestEqualitySemantics) {
    PatchRun r1 = run_patch("{\"v\":1}", "[{\"op\":\"test\",\"path\":\"/v\",\"value\":1.0}]");
    EXPECT_EQ(r1.st, YEPTRIS_OK);
    PatchRun r2 = run_patch("{\"v\":1}", "[{\"op\":\"test\",\"path\":\"/v\",\"value\":\"1\"}]");
    EXPECT_EQ(r2.st, YEPTRIS_ERROR_PATCH);
    PatchRun r3 = run_patch("{\"a\":{\"x\":1,\"y\":2}}",
                            "[{\"op\":\"test\",\"path\":\"/a\",\"value\":{\"y\":2,\"x\":1}}]");
    EXPECT_EQ(r3.st, YEPTRIS_OK);
    PatchRun r4 = run_patch("{\"a\":[1,2]}", "[{\"op\":\"test\",\"path\":\"/a\",\"value\":[2,1]}]");
    EXPECT_EQ(r4.st, YEPTRIS_ERROR_PATCH);
    PatchRun r5 = run_patch("{\"a\":true}", "[{\"op\":\"test\",\"path\":\"/a\",\"value\":true}]");
    EXPECT_EQ(r5.st, YEPTRIS_OK);
    PatchRun r6 = run_patch("{\"a\":null}", "[{\"op\":\"test\",\"path\":\"/a\",\"value\":null}]");
    EXPECT_EQ(r6.st, YEPTRIS_OK);
    PatchRun r7 = run_patch("{}", "[{\"op\":\"test\",\"path\":\"/a\",\"value\":null}]");
    EXPECT_EQ(r7.st, YEPTRIS_ERROR_PATCH);
}

// Root replacement, the "-" append marker, and the empty member name.
TEST(JsonPatch, RootAppendAndEmptyKey) {
    PatchRun r1 = run_patch("{\"a\":1}", "[{\"op\":\"add\",\"path\":\"\",\"value\":[1,2]}]");
    EXPECT_EQ(r1.st, YEPTRIS_OK);
    EXPECT_TRUE(json_text_equal(r1.out, "[1,2]")) << r1.out;

    PatchRun r2 = run_patch("[1]", "[{\"op\":\"replace\",\"path\":\"\",\"value\":{\"k\":true}}]");
    EXPECT_EQ(r2.st, YEPTRIS_OK);
    EXPECT_TRUE(json_text_equal(r2.out, "{\"k\":true}")) << r2.out;

    PatchRun r3 = run_patch("{\"\":1}", "[{\"op\":\"replace\",\"path\":\"/\",\"value\":2}]");
    EXPECT_EQ(r3.st, YEPTRIS_OK);
    EXPECT_TRUE(json_text_equal(r3.out, "{\"\":2}")) << r3.out;

    PatchRun r4 = run_patch("{\"\":1}", "[{\"op\":\"remove\",\"path\":\"/\"}]");
    EXPECT_EQ(r4.st, YEPTRIS_OK);
    EXPECT_TRUE(json_text_equal(r4.out, "{}")) << r4.out;

    PatchRun r5 = run_patch("[]", "[{\"op\":\"add\",\"path\":\"/-\",\"value\":{\"a\":1}}]");
    EXPECT_EQ(r5.st, YEPTRIS_OK);
    EXPECT_TRUE(json_text_equal(r5.out, "[{\"a\":1}]")) << r5.out;

    // replacing a member keeps its position (an existing key swaps value)
    PatchRun r6 = run_patch("{\"a\":1,\"b\":2}", "[{\"op\":\"add\",\"path\":\"/a\",\"value\":9}]");
    EXPECT_EQ(r6.st, YEPTRIS_OK);
    EXPECT_TRUE(json_text_equal(r6.out, "{\"a\":9,\"b\":2}")) << r6.out;
    EXPECT_LT(r6.out.find("\"a\""), r6.out.find("\"b\"")) << r6.out;
}

// ---- the json-patch-tests corpus ----------------------------------------

namespace {

struct CorpusStats {
    int total = 0;
    int skipped = 0;
    int failed = 0;
};

static void run_corpus_file(const std::string& path, CorpusStats* stats) {
    const std::string text = read_file(path);
    ASSERT_FALSE(text.empty()) << path;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument corpus = yeptris_parse_json(text.c_str(), text.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK) << path;
    ASSERT_NE(corpus, nullptr) << path;
    YeptrisNode root = yeptris_document_root(corpus, 0);
    ASSERT_NE(root, nullptr);

    size_t n = yeptris_node_seq_count(root);
    for (size_t i = 0; i < n; i++) {
        YeptrisNode t = yeptris_node_seq_at(root, i);
        YeptrisNode disabled = member(t, "disabled");
        if (disabled != nullptr && yeptris_node_tag_id(disabled) == YEPTRIS_TAG_BOOL) {
            size_t dl = 0;
            const char* dv = yeptris_node_value(disabled, &dl);
            if (dv != nullptr && dl == 4 && memcmp(dv, "true", 4) == 0) {
                stats->skipped++;
                continue;
            }
        }
        YeptrisNode comment = member(t, "comment");
        std::string label;
        if (comment != nullptr) {
            size_t cl = 0;
            const char* cv = yeptris_node_value(comment, &cl);
            label.assign(cv != nullptr ? cv : "", cl);
        }
        YeptrisNode docn = member(t, "doc");
        YeptrisNode patchn = member(t, "patch");
        YeptrisNode errorn = member(t, "error");
        YeptrisNode expectedn = member(t, "expected");
        ASSERT_NE(docn, nullptr) << label;
        ASSERT_NE(patchn, nullptr) << label;

        const std::string doctext = dump_node(docn);
        const std::string patchtext = dump_node(patchn);
        stats->total++;

        if (errorn != nullptr) {
            PatchRun r = run_patch(doctext, patchtext);
            if (r.st == YEPTRIS_OK) {
                stats->failed++;
                ADD_FAILURE() << label << ": expected failure, got " << r.out;
            } else if (r.after != r.before) {
                stats->failed++;
                ADD_FAILURE() << label << ": failed op changed the document";
            }
            continue;
        }
        if (expectedn == nullptr) {
            continue;
        }
        const std::string expected = dump_node(expectedn);
        PatchRun r = run_patch(doctext, patchtext);
        if (r.st != YEPTRIS_OK) {
            stats->failed++;
            ADD_FAILURE() << label << ": patch failed: " << r.err;
            continue;
        }
        if (!json_text_equal(r.out, expected)) {
            stats->failed++;
            ADD_FAILURE() << label << ": got " << r.out << ", want " << expected;
        }
    }
    yeptris_document_free(corpus);
}

TEST(JsonPatch, OverflowNumberValueSerializesAsJson) {
    /* the fuzz_json_patch nightly catch (run 52729254644, crash-da252cf3):
     * a patch value whose decimal overflows to infinity serialized as the
     * bare word inf — not JSON. The patched image must stay strict JSON
     * that re-parses and re-serializes byte-stably. */
    const char* target = "{\"a\":1}";
    const char* patch = "[{\"op\":\"add\",\"path\":\"/x\",\"vap\":\"test\",\"path\":\"/a\","
                        "\"value\":2e666666676666666666666666}]";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_json(target, strlen(target), &st);
    ASSERT_NE(doc, nullptr);
    YeptrisStatus pst = YEPTRIS_OK;
    ASSERT_EQ(yeptris_json_patch(doc, patch, strlen(patch), &pst), YEPTRIS_OK);
    size_t len = 0;
    char* out = yeptris_serialize_json(doc, &len);
    ASSERT_NE(out, nullptr);
    std::string s(out, len);
    yeptris_document_free(doc);
    EXPECT_EQ(s, "{\"a\": 1, \"x\": 2e666666676666666666666666}\n");
    YeptrisDocument d2 = yeptris_parse_json(out, len, &st);
    ASSERT_NE(d2, nullptr) << s;
    size_t len2 = 0;
    char* out2 = yeptris_serialize_json(d2, &len2);
    ASSERT_NE(out2, nullptr);
    EXPECT_EQ(std::string(out2, len2), s);
    free(out);
    free(out2);
    yeptris_document_free(d2);
}

} // namespace

TEST(JsonPatch, JsonPatchTestsCorpus) {
    const std::string dir = TEST_JSON_PATCH_CORPUS_DIR;
    if (dir.empty()) {
        GTEST_SKIP() << "corpus dir undefined";
    }
    std::ifstream probe(dir + "/tests.json");
    if (!probe.good()) {
        GTEST_SKIP() << "json-patch-tests corpus not fetched (" << dir << ")";
    }
    CorpusStats stats;
    run_corpus_file(dir + "/tests.json", &stats);
    run_corpus_file(dir + "/spec_tests.json", &stats);
    EXPECT_EQ(stats.failed, 0);
    EXPECT_GT(stats.total, 100);
}
