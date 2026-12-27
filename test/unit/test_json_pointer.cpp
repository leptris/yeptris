// test_json_pointer.cpp — the JSON Pointer face (RFC 6901, issue #1944):
// the RFC's own §5 vectors, the escape grammar, the array-index grammar,
// the not-found verdicts, and the tape-vs-DOM route law (both routes
// answer the same kind and the same bytes).
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include <yeptris.h>
#include <yeptris/dom.h>
#include <yeptris/json.h>
#include <yeptris/parse.h>
#include <yeptris/query.h>
#include <yeptris/tape.h>

namespace {

struct TapeGuard {
    yeptris_json_tape t{};

    ~TapeGuard() {
        yeptris_tape_free(&t);
    }
};

// The document borrows its input (tape spans and the materialized tree's
// input-region views), so the guard OWNS the bytes for the document's life.
struct DocGuard {
    std::string text;
    YeptrisDocument d = nullptr;

    ~DocGuard() {
        yeptris_document_free(d);
    }

    void parse_json(const std::string& s) {
        text = s;
        YeptrisStatus st = YEPTRIS_OK;
        d = yeptris_parse_json(text.c_str(), text.size(), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << s;
        ASSERT_NE(d, nullptr) << s;
    }

    void parse_yaml(const std::string& s) {
        text = s;
        YeptrisStatus st = YEPTRIS_OK;
        d = yeptris_parse(text.c_str(), text.size(), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << s;
        ASSERT_NE(d, nullptr) << s;
    }
};

const char* const kRfcDoc = "{"
                            "\"foo\": [\"bar\", \"baz\"],"
                            "\"\": 0,"
                            "\"a/b\": 1,"
                            "\"c%d\": 2,"
                            "\"e^f\": 3,"
                            "\"g|h\": 4,"
                            "\"i\\\\j\": 5,"
                            "\"k\\\"l\": 6,"
                            "\" \": 7,"
                            "\"m~n\": 8"
                            "}";

// Both routes for one pointer: the tape, a lazy JSON document (resolves
// on its tape), the same document once its tree is materialized, and a
// document built from scratch through the builder.
struct PointerProbe {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisPointerView v{};
};

static PointerProbe probe_tape(const yeptris_json_tape* t, const std::string& ptr) {
    PointerProbe p;
    p.st = yeptris_tape_at_pointer(t, ptr.data(), ptr.size(), &p.v);
    return p;
}

static PointerProbe probe_doc(YeptrisDocument d, const std::string& ptr) {
    PointerProbe p;
    p.st = yeptris_document_at_pointer(d, ptr.data(), ptr.size(), &p.v);
    return p;
}

static bool view_equal(const YeptrisPointerView& a, const YeptrisPointerView& b) {
    if (a.kind != b.kind) {
        return false;
    }
    switch (a.kind) {
    case YEPTRIS_POINTER_BOOL:
        return a.b == b.b;
    case YEPTRIS_POINTER_INT:
        return a.exact == b.exact && a.i64 == b.i64 && a.f64 == b.f64;
    case YEPTRIS_POINTER_FLOAT:
        return a.f64 == b.f64;
    case YEPTRIS_POINTER_STRING:
        return a.str_len == b.str_len && (a.str_len == 0 || memcmp(a.str, b.str, a.str_len) == 0);
    default:
        return true;
    }
}

static void release_all(std::vector<PointerProbe>& probes) {
    for (PointerProbe& p : probes) {
        yeptris_pointer_view_free(&p.v);
    }
}

// Every route over kRfcDoc: tape, lazy doc, materialized doc, builder doc.
struct AllRoutes {
    TapeGuard tape;
    DocGuard lazy;
    DocGuard materialized;
    DocGuard built;
    bool ok = false;

    void init() {
        YeptrisStatus st = YEPTRIS_OK;
        st = yeptris_parse_json_tape(kRfcDoc, strlen(kRfcDoc), &tape.t);
        if (st != YEPTRIS_OK) {
            return;
        }
        lazy.parse_json(kRfcDoc);
        materialized.parse_json(kRfcDoc);
        YeptrisNode root = yeptris_document_root(materialized.d, 0);
        (void)root; // materialize the tree: the DOM route answers from here on
        built.d = yeptris_document_new();
        YeptrisNode b = yeptris_node_new_mapping(built.d);
        auto add_scalar = [&](const char* key, const char* val) {
            YeptrisNode s = yeptris_node_new_scalar(built.d, val, strlen(val), YEPTRIS_STYLE_PLAIN);
            yeptris_node_map_add(b, key, strlen(key), s);
        };
        YeptrisNode seq = yeptris_node_new_sequence(built.d);
        yeptris_node_seq_add(
            seq, yeptris_node_new_scalar(built.d, "bar", 3, YEPTRIS_STYLE_DOUBLE_QUOTED));
        yeptris_node_seq_add(
            seq, yeptris_node_new_scalar(built.d, "baz", 3, YEPTRIS_STYLE_DOUBLE_QUOTED));
        yeptris_node_map_add(b, "foo", 3, seq);
        add_scalar("", "0");
        add_scalar("a/b", "1");
        add_scalar("c%d", "2");
        add_scalar("e^f", "3");
        add_scalar("g|h", "4");
        add_scalar("i\\j", "5");
        add_scalar("k\"l", "6");
        add_scalar(" ", "7");
        add_scalar("m~n", "8");
        ok = yeptris_document_set_root(built.d, b) == 0;
    }
};

} // namespace

// RFC 6901 §5: the example document and every pointer the RFC lists.
TEST(JsonPointer, Rfc6901Section5Vectors) {
    AllRoutes r;
    r.init();
    ASSERT_TRUE(r.ok);

    struct Vec {
        const char* ptr;
        YeptrisPointerKind kind;
        const char* str; // NULL: not a string
        int64_t i64;
    };
    const Vec vecs[] = {
        {"", YEPTRIS_POINTER_MAPPING, nullptr, 0},
        {"/foo", YEPTRIS_POINTER_SEQUENCE, nullptr, 0},
        {"/foo/0", YEPTRIS_POINTER_STRING, "bar", 0},
        {"/", YEPTRIS_POINTER_INT, nullptr, 0},
        {"/a~1b", YEPTRIS_POINTER_INT, nullptr, 1},
        {"/c%d", YEPTRIS_POINTER_INT, nullptr, 2},
        {"/e^f", YEPTRIS_POINTER_INT, nullptr, 3},
        {"/g|h", YEPTRIS_POINTER_INT, nullptr, 4},
        {"/i\\j", YEPTRIS_POINTER_INT, nullptr, 5},
        {"/k\"l", YEPTRIS_POINTER_INT, nullptr, 6},
        {"/ ", YEPTRIS_POINTER_INT, nullptr, 7},
        {"/m~0n", YEPTRIS_POINTER_INT, nullptr, 8},
    };

    for (const Vec& e : vecs) {
        std::string ptr = e.ptr;
        PointerProbe a = probe_tape(&r.tape.t, ptr);
        PointerProbe b = probe_doc(r.lazy.d, ptr);
        PointerProbe c = probe_doc(r.materialized.d, ptr);
        PointerProbe d = probe_doc(r.built.d, ptr);
        EXPECT_EQ(a.st, YEPTRIS_OK) << ptr;
        EXPECT_EQ(b.st, YEPTRIS_OK) << ptr;
        EXPECT_EQ(c.st, YEPTRIS_OK) << ptr;
        EXPECT_EQ(d.st, YEPTRIS_OK) << ptr;
        EXPECT_EQ(a.v.kind, e.kind) << ptr;
        EXPECT_EQ(b.v.kind, e.kind) << ptr;
        EXPECT_EQ(c.v.kind, e.kind) << ptr;
        EXPECT_EQ(d.v.kind, e.kind) << ptr;
        EXPECT_TRUE(view_equal(a.v, b.v)) << ptr;
        EXPECT_TRUE(view_equal(a.v, c.v)) << ptr;
        EXPECT_TRUE(view_equal(c.v, d.v)) << ptr;
        if (e.str != nullptr) {
            EXPECT_EQ(std::string(b.v.str, b.v.str_len), e.str) << ptr;
        }
        if (e.kind == YEPTRIS_POINTER_INT) {
            EXPECT_EQ(a.v.i64, e.i64) << ptr;
            EXPECT_EQ(a.v.exact, 1) << ptr;
        }
        std::vector<PointerProbe> all = {a, b, c, d};
        release_all(all);
    }
}

// The pointer is checked over the WHOLE string up front: a syntax error
// after a step that would have failed is still a syntax error (ARG).
TEST(JsonPointer, SyntaxErrorsAreArg) {
    TapeGuard t;
    ASSERT_EQ(yeptris_parse_json_tape(kRfcDoc, strlen(kRfcDoc), &t.t), YEPTRIS_OK);
    DocGuard d;
    d.parse_json(kRfcDoc);

    const char* bad[] = {"foo", "foo/bar", "/~2", "/~", "/foo/~", "/a~1b~", "/~/x"};
    for (const char* p : bad) {
        YeptrisPointerView v{};
        YeptrisStatus stu = yeptris_tape_at_pointer(&t.t, p, strlen(p), &v);
        YeptrisStatus std_ = yeptris_document_at_pointer(d.d, p, strlen(p), &v);
        EXPECT_EQ(stu, YEPTRIS_ERROR_ARG) << p;
        EXPECT_EQ(std_, YEPTRIS_ERROR_ARG) << p;
        EXPECT_EQ(v.kind, YEPTRIS_POINTER_NULL) << p;
    }
}

// A well-formed pointer that names nothing answers NOT_FOUND on every
// route — leading zeros, signs, exponents and "-" are not array indices.
TEST(JsonPointer, NotFoundVerdicts) {
    const char* doc = "{\"a\":[10,20],\"o\":{\"0\":\"zero\"},\"s\":\"txt\",\"big\":{}}";
    TapeGuard t;
    ASSERT_EQ(yeptris_parse_json_tape(doc, strlen(doc), &t.t), YEPTRIS_OK);
    DocGuard d;
    d.parse_json(doc);
    DocGuard l;
    l.parse_json(doc);

    const char* missing[] = {
        "/nope",  "/a/2",   "/a/01", "/a/-", "/a/-1",
        "/a/1e0", "/a/0/x", "/s/x",  "/s/0", "/a/99999999999999999999999999",
        "/o/1",
    };
    for (const char* p : missing) {
        YeptrisPointerView v{};
        YeptrisStatus stu = yeptris_tape_at_pointer(&t.t, p, strlen(p), &v);
        YeptrisStatus std_ = yeptris_document_at_pointer(d.d, p, strlen(p), &v);
        YeptrisStatus stl = yeptris_document_at_pointer(l.d, p, strlen(p), &v);
        EXPECT_EQ(stu, YEPTRIS_ERROR_NOT_FOUND) << p;
        EXPECT_EQ(std_, YEPTRIS_ERROR_NOT_FOUND) << p;
        EXPECT_EQ(stl, YEPTRIS_ERROR_NOT_FOUND) << p;
        EXPECT_EQ(v.kind, YEPTRIS_POINTER_NULL) << p;
    }

    // "0" on an object is the member named "0" (RFC 6901 §4)
    YeptrisPointerView v{};
    EXPECT_EQ(yeptris_document_at_pointer(d.d, "/o/0", 4, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_POINTER_STRING);
    EXPECT_EQ(std::string(v.str, v.str_len), "zero");
    yeptris_pointer_view_free(&v);
}

// RFC 6901 §4 escapes: ~1 then ~0 in ONE pass — "~01" is the two-byte
// text "~1"; a key with both escapes; escaped JSON keys/values decode to
// the same bytes on both routes (the route law for strings).
TEST(JsonPointer, EscapesAndDecodedStrings) {
    const char doc[] = "{\"~1\":\"tilde-one\",\"a~b\":\"t\",\"sl/ash\":\"s\","
                       "\"line\\nbreak\":\"x\\ny\\\"z\",\"\\u00e9\":\"caf\\u00e9\"}";
    TapeGuard t;
    ASSERT_EQ(yeptris_parse_json_tape(doc, sizeof(doc) - 1, &t.t), YEPTRIS_OK);
    DocGuard d;
    d.parse_json(std::string(doc, sizeof(doc) - 1));
    DocGuard l;
    l.parse_json(std::string(doc, sizeof(doc) - 1));

    struct Case {
        const char* ptr;
        const char* val;
    };
    const Case cases[] = {
        {"/~01", "tilde-one"},
        {"/a~0b", "t"},
        {"/sl~1ash", "s"},
        {"/line\nbreak", "x\ny\"z"},
        {"/\xc3\xa9", "caf\xc3\xa9"},
    };
    for (const Case& c : cases) {
        std::string ptr = c.ptr;
        PointerProbe a = probe_tape(&t.t, ptr);
        PointerProbe b = probe_doc(d.d, ptr);
        PointerProbe e = probe_doc(l.d, ptr);
        EXPECT_EQ(a.st, YEPTRIS_OK) << ptr;
        EXPECT_EQ(b.st, YEPTRIS_OK) << ptr;
        EXPECT_EQ(e.st, YEPTRIS_OK) << ptr;
        EXPECT_EQ(a.v.kind, YEPTRIS_POINTER_STRING) << ptr;
        EXPECT_EQ(std::string(a.v.str, a.v.str_len), c.val) << ptr;
        EXPECT_TRUE(view_equal(a.v, b.v)) << ptr;
        EXPECT_TRUE(view_equal(a.v, e.v)) << ptr;
        std::vector<PointerProbe> all = {a, b, e};
        release_all(all);
    }
}

// Scalars of every JSON kind, a lenient tape, and the int64 overflow
// shape: kind + exact + the source span.
TEST(JsonPointer, KindsAndNumbers) {
    const char* doc = "{\"n\":null,\"t\":true,\"f\":false,\"i\":-42,\"x\":1.5,"
                      "\"e\":1e3,\"big\":123456789012345678901234567890}";
    TapeGuard ts;
    TapeGuard tl;
    ASSERT_EQ(yeptris_parse_json_tape(doc, strlen(doc), &ts.t), YEPTRIS_OK);
    ASSERT_EQ(yeptris_parse_json_tape_lenient(doc, strlen(doc), &tl.t), YEPTRIS_OK);
    DocGuard d;
    d.parse_json(doc);
    DocGuard mat;
    mat.parse_json(doc);
    (void)yeptris_document_root(mat.d, 0);

    auto check = [&](const char* ptr, YeptrisPointerKind kind) {
        std::string p = ptr;
        PointerProbe a = probe_tape(&ts.t, p);
        PointerProbe l = probe_tape(&tl.t, p);
        PointerProbe b = probe_doc(d.d, p);
        PointerProbe c = probe_doc(mat.d, p);
        EXPECT_EQ(a.st, YEPTRIS_OK) << p;
        EXPECT_EQ(l.st, YEPTRIS_OK) << p;
        EXPECT_EQ(b.st, YEPTRIS_OK) << p;
        EXPECT_EQ(c.st, YEPTRIS_OK) << p;
        EXPECT_EQ(a.v.kind, kind) << p;
        EXPECT_EQ(l.v.kind, kind) << p;
        EXPECT_EQ(b.v.kind, kind) << p;
        EXPECT_EQ(c.v.kind, kind) << p;
        EXPECT_TRUE(view_equal(a.v, b.v)) << p;
        EXPECT_TRUE(view_equal(a.v, c.v)) << p;
        EXPECT_TRUE(view_equal(a.v, l.v)) << p;
        std::vector<PointerProbe> all = {a, l, b, c};
        release_all(all);
    };
    check("/n", YEPTRIS_POINTER_NULL);
    check("/t", YEPTRIS_POINTER_BOOL);
    check("/f", YEPTRIS_POINTER_BOOL);
    check("/i", YEPTRIS_POINTER_INT);
    check("/x", YEPTRIS_POINTER_FLOAT);
    check("/e", YEPTRIS_POINTER_FLOAT);
    check("/big", YEPTRIS_POINTER_INT);

    YeptrisPointerView v{};
    ASSERT_EQ(yeptris_document_at_pointer(d.d, "/t", 2, &v), YEPTRIS_OK);
    EXPECT_EQ(v.b, 1);
    ASSERT_EQ(yeptris_document_at_pointer(d.d, "/i", 2, &v), YEPTRIS_OK);
    EXPECT_EQ(v.i64, -42);
    EXPECT_EQ(v.exact, 1);
    ASSERT_EQ(yeptris_document_at_pointer(d.d, "/x", 2, &v), YEPTRIS_OK);
    EXPECT_DOUBLE_EQ(v.f64, 1.5);
    ASSERT_EQ(yeptris_document_at_pointer(d.d, "/big", 4, &v), YEPTRIS_OK);
    EXPECT_EQ(v.exact, 0); // beyond int64: the span carries the text
    EXPECT_EQ(v.str_len, (size_t)30);
    EXPECT_EQ(std::string(v.str, v.str_len), "123456789012345678901234567890");
    yeptris_pointer_view_free(&v);
}

// The DOM route over a YAML document: mapping keys match by scalar
// content, an alias resolves to its target, a timestamp scalar answers
// STRING (the JSON model has no kind for it).
TEST(JsonPointer, YamlDocumentRoute) {
    DocGuard d;
    d.parse_yaml("base: &b\n  x: 1\n  y: [a, b]\nref: *b\nwhen: 2001-12-14\n1: one\n");
    YeptrisPointerView v{};
    ASSERT_EQ(yeptris_document_at_pointer(d.d, "/base/y/1", 9, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_POINTER_STRING);
    EXPECT_EQ(std::string(v.str, v.str_len), "b");
    yeptris_pointer_view_free(&v);

    ASSERT_EQ(yeptris_document_at_pointer(d.d, "/ref/x", 6, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_POINTER_INT);
    EXPECT_EQ(v.i64, 1);
    yeptris_pointer_view_free(&v);

    ASSERT_EQ(yeptris_document_at_pointer(d.d, "/when", 5, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_POINTER_STRING);
    EXPECT_EQ(std::string(v.str, v.str_len), "2001-12-14");
    yeptris_pointer_view_free(&v);

    // a non-string (integer) key matches by its scalar content bytes
    ASSERT_EQ(yeptris_document_at_pointer(d.d, "/1", 2, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_POINTER_STRING);
    EXPECT_EQ(std::string(v.str, v.str_len), "one");
    yeptris_pointer_view_free(&v);
}

TEST(JsonPointer, ArgumentAndEmptyDocumentVerdicts) {
    YeptrisPointerView v{};
    EXPECT_EQ(yeptris_tape_at_pointer(nullptr, "", 0, &v), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_document_at_pointer(nullptr, "", 0, &v), YEPTRIS_ERROR_ARG);
    DocGuard d;
    d.parse_json("{\"a\":1}");
    EXPECT_EQ(yeptris_document_at_pointer(d.d, nullptr, 3, &v), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_tape_at_pointer(nullptr, nullptr, 5, &v), YEPTRIS_ERROR_ARG);

    // the NULL-with-len-0 pointer is the empty pointer (the whole document)
    YeptrisStatus st = yeptris_document_at_pointer(d.d, nullptr, 0, &v);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_POINTER_MAPPING);
    yeptris_pointer_view_free(&v);

    // a zeroed tape has no root: every pointer is NOT_FOUND
    yeptris_json_tape empty{};
    YeptrisPointerView w{};
    EXPECT_EQ(yeptris_tape_at_pointer(&empty, "", 0, &w), YEPTRIS_ERROR_NOT_FOUND);
    EXPECT_EQ(yeptris_tape_at_pointer(&empty, "/a", 2, &w), YEPTRIS_ERROR_NOT_FOUND);
}

// The view lives on borrowed bytes (or an owned decode of an escaped
// tape string): freeing is a no-op on a borrowing view.
TEST(JsonPointer, ViewFreeIsSafeOnBorrowingViews) {
    TapeGuard t;
    ASSERT_EQ(yeptris_parse_json_tape("\"plain\"", 7, &t.t), YEPTRIS_OK);
    YeptrisPointerView v{};
    ASSERT_EQ(yeptris_tape_at_pointer(&t.t, "", 0, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_POINTER_STRING);
    EXPECT_EQ(v.owned, 0);
    EXPECT_STREQ(std::string(v.str, v.str_len).c_str(), "plain");
    yeptris_pointer_view_free(&v);
    EXPECT_EQ(v.kind, YEPTRIS_POINTER_NULL);
    EXPECT_EQ(v.str, nullptr);
    yeptris_pointer_view_free(nullptr);
}
