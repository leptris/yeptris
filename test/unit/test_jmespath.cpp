// test_jmespath.cpp — the JMESPath query face (#1945): the compiler's
// error classes, evaluation over the tape and the DOM (the YAML leg),
// the built-in functions, the result accessors, the route-parity sweep
// over the compliance corpus, and the published JMESPath compliance
// suite (github.com/jmespath/jmespath.test, pinned by
// scripts/fetch-corpora.sh; the test skips cleanly when absent).
#include <gtest/gtest.h>

#ifndef _WIN32
#include <dirent.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <yeptris.h>
#include <yeptris/dom.h>
#include <yeptris/emit.h>
#include <yeptris/jmespath.h>
#include <yeptris/json.h>
#include <yeptris/parse.h>
#include <yeptris/tape.h>

#ifndef TEST_JMESPATH_CORPUS_DIR
#define TEST_JMESPATH_CORPUS_DIR ""
#endif

namespace {

struct TapeGuard {
    yeptris_json_tape t{};

    ~TapeGuard() {
        yeptris_tape_free(&t);
    }
};

struct ExprGuard {
    yeptris_jmespath* e = nullptr;

    ~ExprGuard() {
        yeptris_jmespath_free(e);
    }
};

struct ResGuard {
    yeptris_jmes_result* r = nullptr;

    ~ResGuard() {
        yeptris_jmes_result_free(r);
    }
};

// The document borrows its input bytes; the guard owns them.
struct DocGuard {
    std::string text;
    YeptrisDocument d = nullptr;

    ~DocGuard() {
        yeptris_document_free(d);
    }

    void parse_json(const std::string& s) {
        text = s;
        YeptrisStatus st = YEPTRIS_OK;
        d = yeptris_parse_json(text.data(), text.size(), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << s;
        ASSERT_NE(d, nullptr) << s;
    }

    void parse_yaml(const std::string& s) {
        text = s;
        YeptrisStatus st = YEPTRIS_OK;
        d = yeptris_parse(text.data(), text.size(), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << s;
        ASSERT_NE(d, nullptr) << s;
    }
};

static YeptrisStatus compile_into(const std::string& expr, ExprGuard& g) {
    YeptrisStatus st = YEPTRIS_OK;
    g.e = yeptris_jmespath_compile(expr.data(), expr.size(), &st);
    return st;
}

static std::string result_json(const yeptris_jmes_result* r) {
    size_t len = 0;
    char* s = yeptris_jmes_result_json(r, &len);
    std::string out(s != nullptr ? s : "", s != nullptr ? len : 0);
    free(s);
    return out;
}

struct JmesRun {
    YeptrisStatus st = YEPTRIS_OK;
    std::string json;
};

static JmesRun run_tape(const std::string& doc, const std::string& expr) {
    JmesRun out;
    ExprGuard g;
    out.st = compile_into(expr, g);
    if (out.st != YEPTRIS_OK) {
        return out;
    }
    TapeGuard tp;
    YeptrisStatus pst = yeptris_parse_json_tape(doc.data(), doc.size(), &tp.t);
    EXPECT_EQ(pst, YEPTRIS_OK) << doc;
    ResGuard r;
    out.st = yeptris_tape_jmespath_eval(&tp.t, g.e, &r.r);
    if (out.st == YEPTRIS_OK) {
        out.json = result_json(r.r);
    }
    return out;
}

static JmesRun run_doc(const std::string& doc, const std::string& expr, bool materialize,
                       bool yaml) {
    JmesRun out;
    ExprGuard g;
    out.st = compile_into(expr, g);
    if (out.st != YEPTRIS_OK) {
        return out;
    }
    DocGuard dg;
    if (yaml) {
        dg.parse_yaml(doc);
    } else {
        dg.parse_json(doc);
    }
    if (materialize) {
        (void)yeptris_document_root(dg.d, 0);
    }
    ResGuard r;
    out.st = yeptris_document_jmespath_eval(dg.d, g.e, &r.r);
    if (out.st == YEPTRIS_OK) {
        out.json = result_json(r.r);
    }
    return out;
}

// ---- semantic JSON comparison (object order irrelevant, numbers
// numeric) via the library's own DOM (the test_json_patch pattern) --------

#ifndef _WIN32
// dump_node/clone_node serve the corpus sweeps only (POSIX, like dirent).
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
    free(s);
    yeptris_document_free(d);
    return out;
}
#endif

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

static bool json_text_equal(const std::string& a, const std::string& b) {
    YeptrisStatus sa = YEPTRIS_OK;
    YeptrisStatus sb = YEPTRIS_OK;
    YeptrisDocument da = yeptris_parse_json(a.data(), a.size(), &sa);
    YeptrisDocument db = yeptris_parse_json(b.data(), b.size(), &sb);
    bool eq = false;
    if (da != nullptr && db != nullptr && sa == YEPTRIS_OK && sb == YEPTRIS_OK) {
        eq = node_equal(yeptris_document_root(da, 0), yeptris_document_root(db, 0));
    }
    yeptris_document_free(da);
    yeptris_document_free(db);
    return eq;
}

#ifndef _WIN32
// the corpus sweeps read fixtures through these three POSIX-only helpers.
static std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) {
        return "";
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// ---- public-API DOM helpers ---------------------------------------------

static YeptrisNode member(YeptrisNode node, const char* name) {
    if (node == nullptr || yeptris_node_kind(node) != YEPTRIS_NODE_MAPPING) {
        return nullptr;
    }
    return yeptris_node_map_get(node, name, strlen(name));
}

static std::string node_text(YeptrisNode node) {
    if (node == nullptr) {
        return "";
    }
    size_t len = 0;
    const char* v = yeptris_node_value(node, &len);
    return std::string(v != nullptr ? v : "", len);
}
#endif

// ---- one eval on both routes: the common test helper --------------------

static void expect_eval(const std::string& doc, const std::string& expr, const std::string& want) {
    JmesRun tape = run_tape(doc, expr);
    ASSERT_EQ(tape.st, YEPTRIS_OK) << expr << " :: " << yeptris_last_error(nullptr, nullptr);
    EXPECT_TRUE(json_text_equal(tape.json, want))
        << expr << " -> " << tape.json << " want " << want;
    for (int mode = 0; mode < 3; mode++) {
        JmesRun d = run_doc(doc, expr, mode != 1, mode == 2);
        ASSERT_EQ(d.st, YEPTRIS_OK) << expr;
        EXPECT_EQ(d.json, tape.json) << expr << " (route mode " << mode << ")";
    }
}

static void expect_eval_err(const std::string& doc, const std::string& expr, YeptrisStatus want) {
    JmesRun tape = run_tape(doc, expr);
    EXPECT_EQ(tape.st, want) << expr;
    JmesRun lazy = run_doc(doc, expr, false, false);
    EXPECT_EQ(lazy.st, want) << expr;
    JmesRun mat = run_doc(doc, expr, true, false);
    EXPECT_EQ(mat.st, want) << expr;
    JmesRun yaml = run_doc(doc, expr, true, true);
    EXPECT_EQ(yaml.st, want) << expr;
}

const char* const kDoc = R"({"foo":{"bar":[1,2,3],"baz":"qux"},"list":[
  {"a":1,"b":"x"},{"a":4,"b":"y"},{"a":10,"b":"z"}],"n":-3,"s":"héllo"})";

// ---- compilation surface -------------------------------------------------

TEST(JmesPath, CompileErrorsCarryThePublishedClasses) {
    struct Row {
        const char* expr;
        YeptrisStatus st;
    };
    const Row rows[] = {
        {"", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"foo.", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {".foo", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"foo..bar", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"foo.1", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"foo[", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"foo[0, 1]", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"foo[abc]", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"`not json`", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"@``", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"\"to_string\"(`1`)", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"\"\\u\"", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"foo ||", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"foo[8:2:0:1]", YEPTRIS_ERROR_JMESPATH_SYNTAX},
        {"unknown_function(`1`)", YEPTRIS_ERROR_JMESPATH_UNKNOWN_FUNCTION},
        {"abs()", YEPTRIS_ERROR_JMESPATH_ARITY},
        {"abs(`1`, `2`)", YEPTRIS_ERROR_JMESPATH_ARITY},
        {"not_null()", YEPTRIS_ERROR_JMESPATH_ARITY},
        {"merge()", YEPTRIS_ERROR_JMESPATH_ARITY},
    };
    for (const Row& row : rows) {
        ExprGuard g;
        YeptrisStatus st = compile_into(row.expr, g);
        EXPECT_EQ(st, row.st) << row.expr;
        EXPECT_EQ(g.e, nullptr) << row.expr;
        EXPECT_STRNE(yeptris_last_error(nullptr, nullptr), "") << row.expr;
    }
    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_jmespath_compile(nullptr, 0, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
}

TEST(JmesPath, CompileErrorReportsColumn) {
    ExprGuard g;
    YeptrisStatus st = compile_into("foo.", g);
    ASSERT_EQ(st, YEPTRIS_ERROR_JMESPATH_SYNTAX);
    uint32_t line = 0, col = 0;
    const char* msg = yeptris_last_error(&line, &col);
    EXPECT_NE(strstr(msg, "syntax error"), nullptr) << msg;
    EXPECT_EQ(line, 1u);
    EXPECT_GT(col, 1u);
}

// ---- basic semantics across all routes -----------------------------------

TEST(JmesPath, FieldPathsAndMissing) {
    expect_eval(kDoc, "foo.bar", "[1,2,3]");
    expect_eval(kDoc, "foo.bar[0]", "1");
    expect_eval(kDoc, "foo.bar[-1]", "3");
    expect_eval(kDoc, "foo.nope", "null");
    expect_eval(kDoc, "foo.nope.deeper", "null");
    expect_eval(kDoc, "list[1].b", "\"y\"");
    expect_eval(kDoc, "@.foo.baz", "\"qux\"");
    expect_eval(kDoc, "n", "-3");
}

TEST(JmesPath, ProjectionsAndFilters) {
    expect_eval(kDoc, "list[*].a", "[1,4,10]");
    expect_eval(kDoc, "list[?a > `2`].b", "[\"y\",\"z\"]");
    expect_eval(kDoc, "list[?a >= `4` && b != 'z'].a", "[4]");
    expect_eval(kDoc, "list[?a == `1` || a == `10`].b", "[\"x\",\"z\"]");
    expect_eval(kDoc, "list[*].a | [1]", "4");
    expect_eval(kDoc, "list[0:2].b", "[\"x\",\"y\"]");
    expect_eval(kDoc, "foo.bar[::-1]", "[3,2,1]");
    expect_eval(kDoc, "foo.*", "[[1,2,3],\"qux\"]");
    expect_eval(kDoc, "list[].a", "[1,4,10]");
    expect_eval(kDoc, "list[*].{name: b, value: a}",
                "[{\"name\":\"x\",\"value\":1},"
                "{\"name\":\"y\",\"value\":4},"
                "{\"name\":\"z\",\"value\":10}]");
    expect_eval(kDoc, "list[?a > `2`].nothere", "[]");
    expect_eval(kDoc, "foo.[bar, baz]", "[[1,2,3],\"qux\"]");
    expect_eval(kDoc, "foo.{\"b.a.r\": bar[0], baz: baz}", "{\"b.a.r\":1,\"baz\":\"qux\"}");
}

TEST(JmesPath, BooleanAndComparisonSemantics) {
    expect_eval(R"({"t":true,"f":false,"z":0,"e":[],"s":""})", "t && f", "false");
    expect_eval(R"({"t":true,"f":false,"z":0,"e":[],"s":""})", "z || s", "0");
    expect_eval(R"({"t":true,"f":false,"z":0,"e":[],"s":""})", "!z", "false");
    expect_eval(R"({"t":true,"f":false,"z":0,"e":[],"s":""})", "!e", "true");
    expect_eval(R"({"t":true,"f":false,"z":0,"e":[],"s":""})", "e || s || t", "true");
    expect_eval(R"({"a":1,"b":2})", "a == b", "false");
    expect_eval(R"({"a":1,"b":2})", "a != b", "true");
    expect_eval(R"({"a":"x","b":2})", "a < b", "null");
    expect_eval(R"({"a":"a","b":"b"})", "a < b", "true");
    expect_eval(R"({"a":1,"b":1.0})", "a == b", "true");
    expect_eval(R"({"a":true,"b":1})", "a == b", "false");
    expect_eval(R"({"a":[1,{"x":[2]}]})", "a == `[1,{\"x\":[2]}]`", "true");
    expect_eval(R"({"a":{"x":1,"y":[2]}})", "a == `{\"y\":[2],\"x\":1}`", "true");
}

TEST(JmesPath, LiteralsAndStrings) {
    expect_eval("{}", "`\"foo\"`", "\"foo\"");
    expect_eval("{}", "'foo\\'bar'", "\"foo'bar\"");
    expect_eval("{}", "'\\\\'", "\"\\\\\\\\\"");
    expect_eval("{}", "`{\"a\": [1, true, null]}`.a[1]", "true");
    expect_eval(R"({"✓":"ok"})", "\"✓\"", "\"ok\"");
    expect_eval(R"({"☯":true})", "\"☯\"", "true");
    expect_eval(R"({"a\nb":1})", "\"a\\nb\"", "1");
}

TEST(JmesPath, FunctionsCore) {
    expect_eval(kDoc, "length(foo.bar)", "3");
    expect_eval(kDoc, "length(s)", "5");
    expect_eval(kDoc, "length(foo)", "2");
    expect_eval(kDoc, "keys(foo) | sort(@)", "[\"bar\",\"baz\"]");
    expect_eval(kDoc, "values(foo) | length(@)", "2");
    expect_eval(kDoc, "type(foo)", "\"object\"");
    expect_eval(kDoc, "type(list[0].a)", "\"number\"");
    expect_eval(kDoc, "type(n)", "\"number\"");
    expect_eval(kDoc, "type(`null`)", "\"null\"");
    expect_eval(kDoc, "type(`true`)", "\"boolean\"");
    expect_eval(kDoc, "to_string(`[0,1]`)", "\"[0,1]\"");
    expect_eval(kDoc, "to_number('1e21')", "1e+21");
    expect_eval(kDoc, "to_number('4')", "4");
    expect_eval(kDoc, "to_number('nope')", "null");
    expect_eval(kDoc, "to_array(`0`)", "[0]");
    expect_eval(kDoc, "sort_by(list, &a)[].b", "[\"x\",\"y\",\"z\"]");
    expect_eval(kDoc, "max_by(list, &a).b", "\"z\"");
    expect_eval(kDoc, "min_by(list, &a).b", "\"x\"");
    expect_eval(kDoc, "abs(n)", "3");
    expect_eval(kDoc, "ceil(`1.2`)", "2");
    expect_eval(kDoc, "floor(`1.2`)", "1");
    expect_eval(kDoc, "sum(`[1,2,3]`)", "6");
    expect_eval(kDoc, "avg(`[1,2,3]`)", "2");
    expect_eval(kDoc, "join('-', ['a','b','c'])", "\"a-b-c\"");
    expect_eval(kDoc, "contains(s, 'éll')", "true");
    expect_eval(kDoc, "reverse(s)", "\"olléh\"");
    expect_eval(kDoc, "starts_with(s, 'hé')", "true");
    expect_eval(kDoc, "ends_with(s, 'lo')", "true");
    expect_eval(kDoc, "merge(`{\"a\":1}`, `{\"b\":2}`, `{\"a\":3}`)", "{\"a\":3,\"b\":2}");
    expect_eval(kDoc, "map(&a, list)", "[1,4,10]");
    expect_eval(kDoc, "not_null(missing, n)", "-3");
    expect_eval(kDoc, "not_null(missing, `null`)", "null");
}

TEST(JmesPath, FunctionTypeAndValueErrors) {
    expect_eval_err(kDoc, "abs(s)", YEPTRIS_ERROR_JMESPATH_TYPE);
    expect_eval_err(kDoc, "length(n)", YEPTRIS_ERROR_JMESPATH_TYPE);
    expect_eval_err(kDoc, "sort(@)", YEPTRIS_ERROR_JMESPATH_TYPE);
    expect_eval_err(kDoc, "sum(`[1,\"a\"]`)", YEPTRIS_ERROR_JMESPATH_TYPE);
    expect_eval_err(kDoc, "sort_by(list, a)", YEPTRIS_ERROR_JMESPATH_TYPE);
    expect_eval_err(kDoc, "join(',', foo.bar)", YEPTRIS_ERROR_JMESPATH_TYPE);
    expect_eval_err(kDoc, "foo.bar[8:2:0]", YEPTRIS_ERROR_JMESPATH_VALUE);
    // a non-array slice is null before the step is consulted
    expect_eval(kDoc, "foo[8:2:0]", "null");
}

TEST(JmesPath, UnicodeCodePointLengthAndReverse) {
    expect_eval(R"({"s":"𝄞✓"})", "length(s)", "2");
    expect_eval(R"({"s":"𝄞✓"})", "reverse(s)", "\"✓𝄞\"");
    expect_eval(R"({"s":"abc"})", "reverse(s)", "\"cba\"");
}

// ---- the result API ------------------------------------------------------

TEST(JmesPath, ResultAccessorsAndSerialization) {
    TapeGuard tp;
    std::string doc = R"({"arr":[1,2.5,"x",true,null,{"k":"v"}],"obj":{"a":1,"b":"two"},"e":""})";
    ASSERT_EQ(yeptris_parse_json_tape(doc.data(), doc.size(), &tp.t), YEPTRIS_OK);
    ExprGuard g;
    ASSERT_EQ(compile_into("@", g), YEPTRIS_OK);
    ResGuard rr;
    ASSERT_EQ(yeptris_tape_jmespath_eval(&tp.t, g.e, &rr.r), YEPTRIS_OK);
    ASSERT_NE(rr.r, nullptr);
    YeptrisJmesHandle root = yeptris_jmes_result_root(rr.r);
    EXPECT_EQ(root, 0u);
    EXPECT_EQ(yeptris_jmes_result_root(nullptr), YEPTRIS_JMES_NONE);

    YeptrisJmesValue v{};
    ASSERT_EQ(yeptris_jmes_value(rr.r, root, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JMES_OBJECT);
    EXPECT_EQ(v.count, 3u);
    YeptrisJmesHandle arr = yeptris_jmes_object_get(rr.r, root, "arr", 3);
    ASSERT_NE(arr, YEPTRIS_JMES_NONE);
    ASSERT_EQ(yeptris_jmes_value(rr.r, arr, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JMES_ARRAY);
    EXPECT_EQ(v.count, 6u);

    // element 0: int
    YeptrisJmesHandle e0 = yeptris_jmes_array_at(rr.r, arr, 0);
    ASSERT_NE(e0, YEPTRIS_JMES_NONE);
    ASSERT_EQ(yeptris_jmes_value(rr.r, e0, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JMES_NUMBER);
    EXPECT_EQ(v.is_int, 1);
    EXPECT_EQ(v.i64, 1);
    EXPECT_DOUBLE_EQ(v.f64, 1.0);
    // element 1: float
    ASSERT_EQ(yeptris_jmes_value(rr.r, yeptris_jmes_array_at(rr.r, arr, 1), &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JMES_NUMBER);
    EXPECT_EQ(v.is_int, 0);
    EXPECT_DOUBLE_EQ(v.f64, 2.5);
    // element 2: string
    ASSERT_EQ(yeptris_jmes_value(rr.r, yeptris_jmes_array_at(rr.r, arr, 2), &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JMES_STRING);
    EXPECT_EQ(v.str_len, 1u);
    EXPECT_EQ(std::string(v.str, v.str_len), "x");
    // element 3: bool
    ASSERT_EQ(yeptris_jmes_value(rr.r, yeptris_jmes_array_at(rr.r, arr, 3), &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JMES_BOOL);
    EXPECT_EQ(v.b, 1);
    // element 4: null
    ASSERT_EQ(yeptris_jmes_value(rr.r, yeptris_jmes_array_at(rr.r, arr, 4), &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JMES_NULL);
    // out of range / wrong kind
    EXPECT_EQ(yeptris_jmes_array_at(rr.r, arr, 6), YEPTRIS_JMES_NONE);
    EXPECT_EQ(yeptris_jmes_array_at(rr.r, root, 0), YEPTRIS_JMES_NONE);
    EXPECT_EQ(yeptris_jmes_value(rr.r, 999999, &v), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_jmes_value(rr.r, root, nullptr), YEPTRIS_ERROR_ARG);

    // the bulk value-sequence read
    YeptrisJmesValue vals[6]{};
    EXPECT_EQ(yeptris_jmes_array_values(rr.r, arr, vals, 6), 6u);
    EXPECT_EQ(vals[0].i64, 1);
    EXPECT_EQ(vals[4].kind, YEPTRIS_JMES_NULL);
    YeptrisJmesValue one{};
    EXPECT_EQ(yeptris_jmes_array_values(rr.r, arr, &one, 1), 6u);
    EXPECT_EQ(one.kind, YEPTRIS_JMES_NUMBER);

    // object member order + bytes
    const char* keys[3] = {nullptr, nullptr, nullptr};
    size_t klens[3] = {0, 0, 0};
    YeptrisJmesHandle mv[3] = {YEPTRIS_JMES_NONE, YEPTRIS_JMES_NONE, YEPTRIS_JMES_NONE};
    for (size_t i = 0; i < 3; i++) {
        ASSERT_EQ(yeptris_jmes_object_at(rr.r, root, i, &keys[i], &klens[i], &mv[i]), 1);
        ASSERT_NE(mv[i], YEPTRIS_JMES_NONE);
    }
    EXPECT_EQ(std::string(keys[0], klens[0]), "arr");
    EXPECT_EQ(std::string(keys[1], klens[1]), "obj");
    EXPECT_EQ(std::string(keys[2], klens[2]), "e");
    EXPECT_EQ(yeptris_jmes_object_at(rr.r, root, 3, nullptr, nullptr, nullptr), 0);
    YeptrisJmesHandle empty = mv[2];
    ASSERT_EQ(yeptris_jmes_value(rr.r, empty, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JMES_STRING);
    EXPECT_EQ(v.str_len, 0u);
    EXPECT_EQ(v.str, nullptr);
    EXPECT_EQ(yeptris_jmes_object_get(rr.r, root, "nope", 4), YEPTRIS_JMES_NONE);

    // serialization text
    size_t len = 0;
    char* text = yeptris_jmes_result_json(rr.r, &len);
    ASSERT_NE(text, nullptr);
    std::string s(text, len);
    free(text);
    EXPECT_TRUE(json_text_equal(s, doc)) << s;
}

TEST(JmesPath, ResultJsonEscapesControlsAndNonFinite) {
    /* the JSON image of a result is strict JSON: a control character
     * below 0x20 outside the short escapes rides a full \u00XX word
     * (the scratch buffer once held six bytes, so the word lost its
     * last hex digit and a NUL rode into the output), and a non-finite
     * float rides the quoted engine word (".inf" / "-.inf" / ".nan"),
     * never the bare invalid-JSON words. */
    JmesRun ctrl = run_tape(R"({"a": "\u0001\u001fx"})", "a");
    ASSERT_EQ(ctrl.st, YEPTRIS_OK);
    EXPECT_EQ(ctrl.json, "\"\\u0001\\u001fx\"");
    {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(ctrl.json.data(), ctrl.json.size(), &st);
        EXPECT_EQ(st, YEPTRIS_OK) << ctrl.json;
        yeptris_document_free(d);
    }
    JmesRun pos = run_tape(R"({"a": 1e400})", "a");
    ASSERT_EQ(pos.st, YEPTRIS_OK);
    EXPECT_EQ(pos.json, "\".inf\"");
    JmesRun neg = run_doc(R"({"a": -1e400})", "a", true, false);
    ASSERT_EQ(neg.st, YEPTRIS_OK);
    EXPECT_EQ(neg.json, "\"-.inf\"");
    JmesRun nan = run_doc("a: .nan\n", "a", true, true);
    ASSERT_EQ(nan.st, YEPTRIS_OK);
    EXPECT_EQ(nan.json, "\".nan\"");
    for (const std::string& j : {pos.json, neg.json, nan.json}) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(j.data(), j.size(), &st);
        EXPECT_EQ(st, YEPTRIS_OK) << j;
        yeptris_document_free(d);
    }
}

TEST(JmesPath, ResultOutlivesCompiledExpression) {
    TapeGuard tp;
    const char* doc = R"({"a":"literal-path","xs":[1,2]})";
    ASSERT_EQ(yeptris_parse_json_tape(doc, strlen(doc), &tp.t), YEPTRIS_OK);
    std::string expr = R"(`{"k": "v\`lit", "xs": [1, 2]}`)";
    ExprGuard g;
    ASSERT_EQ(compile_into(expr, g), YEPTRIS_OK);
    ResGuard r;
    ASSERT_EQ(yeptris_tape_jmespath_eval(&tp.t, g.e, &r.r), YEPTRIS_OK);
    yeptris_jmespath_free(g.e);
    g.e = nullptr;
    std::string out = result_json(r.r);
    EXPECT_TRUE(json_text_equal(out, "{\"k\":\"v`lit\",\"xs\":[1,2]}")) << out;
}

TEST(JmesPath, ObjectMemberRoundTrip) {
    TapeGuard tp;
    const char* doc = R"({"a":1,"b":null})";
    ASSERT_EQ(yeptris_parse_json_tape(doc, strlen(doc), &tp.t), YEPTRIS_OK);
    ExprGuard g;
    ASSERT_EQ(compile_into("@", g), YEPTRIS_OK);
    ResGuard r;
    ASSERT_EQ(yeptris_tape_jmespath_eval(&tp.t, g.e, &r.r), YEPTRIS_OK);
    YeptrisJmesHandle b = yeptris_jmes_object_get(r.r, 0, "b", 1);
    ASSERT_NE(b, YEPTRIS_JMES_NONE);
    YeptrisJmesValue v{};
    ASSERT_EQ(yeptris_jmes_value(r.r, b, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JMES_NULL);
}

// ---- route parity over the compliance corpus -----------------------------

#ifndef _WIN32
static const char* const kParityExprs[] = {
    "@",
    "foo",
    "foo.bar",
    "foo.bar.baz",
    "foo[0]",
    "foo[-1]",
    "foo[0:2]",
    "foo[::-1]",
    "foo[*]",
    "foo.*",
    "foo[]",
    "[*]",
    "*",
    "foo[*].a",
    "[*].a",
    "[?a == `1`]",
    "foo[?a > `1`].a",
    "foo | [0]",
    "length(@)",
    "type(@)",
    "keys(@)",
    "values(@)",
    "to_string(@)",
    "[foo, bar]",
    "{x: foo, y: bar}",
    "items[*].v",
    "items[?v > `1`].v",
    "sort_by(items, &v)",
    "join(',', @)",
    "sum(@)",
    "max(@)",
    "reverse(@)",
};

static void parity_sweep(const std::vector<std::string>& docs, int* checked) {
    for (const std::string& doc : docs) {
        for (const char* expr : kParityExprs) {
            JmesRun tape = run_tape(doc, expr);
            JmesRun lazy = run_doc(doc, expr, false, false);
            EXPECT_EQ(lazy.st, tape.st) << expr << " :: " << doc;
            if (tape.st == YEPTRIS_OK) {
                EXPECT_EQ(lazy.json, tape.json) << expr << " :: " << doc;
            }
            JmesRun mat = run_doc(doc, expr, true, false);
            EXPECT_EQ(mat.st, tape.st) << expr << " :: " << doc;
            if (tape.st == YEPTRIS_OK) {
                EXPECT_EQ(mat.json, tape.json) << expr << " :: " << doc;
            }
            // the YAML leg: parse the JSON text as YAML (core schema DOM)
            JmesRun yaml = run_doc(doc, expr, true, true);
            EXPECT_EQ(yaml.st, tape.st) << expr << " :: " << doc;
            if (tape.st == YEPTRIS_OK) {
                EXPECT_EQ(yaml.json, tape.json) << expr << " :: " << doc;
            }
            // lenient tape: same structure, same answer
            {
                ExprGuard g;
                YeptrisStatus st = compile_into(expr, g);
                if (st == YEPTRIS_OK) {
                    TapeGuard lt;
                    YeptrisStatus pst =
                        yeptris_parse_json_tape_lenient(doc.data(), doc.size(), &lt.t);
                    if (pst == YEPTRIS_OK) {
                        ResGuard r;
                        YeptrisStatus est = yeptris_tape_jmespath_eval(&lt.t, g.e, &r.r);
                        EXPECT_EQ(est, tape.st) << expr << " (lenient) :: " << doc;
                        if (est == YEPTRIS_OK) {
                            EXPECT_EQ(result_json(r.r), tape.json) << expr << " (lenient)";
                        }
                    }
                }
            }
            (*checked)++;
        }
    }
}
#endif

/* The corpus sweeps ride dirent: POSIX only, exactly like YTape's
 * PsychPureCorpusMatches and the fuzz parse sweep (the MSVC shim
 * serves the C walkers; no C++ TU compiles it). The unit and
 * route-parity pins below still run on Windows. */
#ifndef _WIN32
TEST(JmesPath, TapeDomParityComplianceCorpus) {
    const std::string dir = TEST_JMESPATH_CORPUS_DIR;
    if (dir.empty()) {
        GTEST_SKIP() << "corpus dir undefined";
    }
    DIR* dp = opendir((dir + "/tests").c_str());
    if (dp == nullptr) {
        GTEST_SKIP() << "jmespath-test corpus not fetched (" << dir << ")";
    }
    std::vector<std::string> docs;
    struct dirent* de = nullptr;
    while ((de = readdir(dp)) != nullptr) {
        size_t n = strlen(de->d_name);
        if (n < 6 || strcmp(de->d_name + n - 5, ".json") != 0) {
            continue;
        }
        std::string path = dir + "/tests/" + de->d_name;
        std::string text = read_file(path);
        if (text.empty()) {
            continue;
        }
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(text.data(), text.size(), &st);
        ASSERT_NE(d, nullptr) << path;
        YeptrisNode root = yeptris_document_root(d, 0);
        size_t groups = yeptris_node_seq_count(root);
        for (size_t i = 0; i < groups; i++) {
            YeptrisNode given = member(yeptris_node_seq_at(root, i), "given");
            if (given != nullptr) {
                docs.push_back(dump_node(given));
            }
        }
        yeptris_document_free(d);
    }
    closedir(dp);
    ASSERT_GT(docs.size(), 100u);
    int checked = 0;
    parity_sweep(docs, &checked);
    EXPECT_GT(checked, 100u);
}

// ---- the published JMESPath compliance suite ------------------------------

struct ComplStats {
    int total = 0;
    int passed = 0;
    int compile_errors = 0;
    int eval_errors = 0;
    int failed = 0;
};

static const char* status_error_name(YeptrisStatus st) {
    switch (st) {
    case YEPTRIS_ERROR_JMESPATH_SYNTAX:
        return "syntax";
    case YEPTRIS_ERROR_JMESPATH_UNKNOWN_FUNCTION:
        return "unknown-function";
    case YEPTRIS_ERROR_JMESPATH_ARITY:
        return "invalid-arity";
    case YEPTRIS_ERROR_JMESPATH_TYPE:
        return "invalid-type";
    case YEPTRIS_ERROR_JMESPATH_VALUE:
        return "invalid-value";
    default:
        return nullptr;
    }
}

static void run_compliance_file(const std::string& path, ComplStats* stats) {
    const std::string text = read_file(path);
    ASSERT_FALSE(text.empty()) << path;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument corpus = yeptris_parse_json(text.data(), text.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK) << path;
    ASSERT_NE(corpus, nullptr) << path;
    YeptrisNode root = yeptris_document_root(corpus, 0);
    size_t groups = yeptris_node_seq_count(root);
    for (size_t gi = 0; gi < groups; gi++) {
        YeptrisNode grp = yeptris_node_seq_at(root, gi);
        YeptrisNode given = member(grp, "given");
        YeptrisNode cases = member(grp, "cases");
        if (given == nullptr || cases == nullptr) {
            continue;
        }
        const std::string given_json = dump_node(given);
        TapeGuard tg;
        ASSERT_EQ(yeptris_parse_json_tape(given_json.data(), given_json.size(), &tg.t), YEPTRIS_OK)
            << given_json;
        DocGuard doc;
        doc.parse_json(given_json);

        size_t nc = yeptris_node_seq_count(cases);
        for (size_t ci = 0; ci < nc; ci++) {
            YeptrisNode c = yeptris_node_seq_at(cases, ci);
            YeptrisNode exprn = member(c, "expression");
            if (exprn == nullptr) {
                continue;
            }
            std::string expr = node_text(exprn);
            YeptrisNode resultn = member(c, "result");
            YeptrisNode errorn = member(c, "error");
            YeptrisNode benchn = member(c, "bench");
            (void)benchn;
            std::string want_error;
            if (errorn != nullptr) {
                want_error = node_text(errorn);
            }
            stats->total++;
            SCOPED_TRACE(path + " :: " + expr);
            ExprGuard eg;
            YeptrisStatus cst = compile_into(expr, eg);
            if (cst != YEPTRIS_OK) {
                stats->compile_errors++;
                const char* got = status_error_name(cst);
                if (want_error.empty()) {
                    stats->failed++;
                    ADD_FAILURE() << "unexpected compile error " << (int)cst << " for " << expr;
                } else if (got == nullptr || want_error != got) {
                    stats->failed++;
                    ADD_FAILURE() << "compile error " << (got != nullptr ? got : "?") << " ("
                                  << (int)cst << "), want " << want_error;
                } else {
                    stats->passed++;
                }
                continue;
            }
            if (!want_error.empty() && want_error != "invalid-type" &&
                want_error != "invalid-value") {
                /* syntax, unknown-function and arity are compile-time classes;
                 * invalid-type and invalid-value are runtime verdicts */
                stats->failed++;
                ADD_FAILURE() << "compiled cleanly, want error " << want_error;
                continue;
            }
            ResGuard rt, rd;
            YeptrisStatus tst = yeptris_tape_jmespath_eval(&tg.t, eg.e, &rt.r);
            YeptrisStatus dst = yeptris_document_jmespath_eval(doc.d, eg.e, &rd.r);
            if (tst != dst) {
                stats->failed++;
                ADD_FAILURE() << "route disagreement: tape status " << (int)tst << ", doc status "
                              << (int)dst;
                continue;
            }
            if (tst != YEPTRIS_OK) {
                stats->eval_errors++;
                const char* got = status_error_name(tst);
                if (got == nullptr || want_error != got) {
                    stats->failed++;
                    ADD_FAILURE() << "eval status " << (int)tst << " ("
                                  << (got != nullptr ? got : "?") << "), want error " << want_error;
                } else {
                    stats->passed++;
                }
                continue;
            }
            if (resultn == nullptr) {
                // a bench-only case: it must compile and evaluate cleanly
                stats->passed++;
                continue;
            }
            std::string want = dump_node(resultn);
            std::string tjson = result_json(rt.r);
            std::string djson = result_json(rd.r);
            if (tjson != djson) {
                stats->failed++;
                ADD_FAILURE() << "route JSON mismatch: " << tjson << " vs " << djson;
            } else if (!json_text_equal(tjson, want)) {
                stats->failed++;
                ADD_FAILURE() << "got " << tjson << ", want " << want;
            } else {
                stats->passed++;
            }
        }
    }
    yeptris_document_free(corpus);
}

TEST(JmesPath, ComplianceSuite) {
    const std::string dir = TEST_JMESPATH_CORPUS_DIR;
    if (dir.empty()) {
        GTEST_SKIP() << "corpus dir undefined";
    }
    DIR* dp = opendir((dir + "/tests").c_str());
    if (dp == nullptr) {
        GTEST_SKIP() << "jmespath-test corpus not fetched (" << dir << ")";
    }
    std::vector<std::string> files;
    struct dirent* de = nullptr;
    while ((de = readdir(dp)) != nullptr) {
        size_t n = strlen(de->d_name);
        if (n < 6 || strcmp(de->d_name + n - 5, ".json") != 0) {
            continue;
        }
        files.push_back(dir + "/tests/" + de->d_name);
    }
    closedir(dp);
    std::sort(files.begin(), files.end());
    ASSERT_FALSE(files.empty());
    ComplStats stats;
    for (const std::string& f : files) {
        run_compliance_file(f, &stats);
    }
    EXPECT_EQ(stats.failed, 0) << stats.failed << " of " << stats.total << " failed";
    EXPECT_GT(stats.passed, 850);
    EXPECT_GT(stats.compile_errors + stats.eval_errors, 100);
}
#endif

// ---- single-pass linear behavior ----------------------------------------

TEST(JmesPath, LargeProjectionSinglePass) {
    std::string doc = "{\"items\":[";
    const int n = 20000;
    for (int i = 0; i < n; i++) {
        if (i != 0) {
            doc += ",";
        }
        doc += "{\"v\":" + std::to_string(i) + "}";
    }
    doc += "]}";
    JmesRun tape = run_tape(doc, "items[?v >= `10000`].v | length(@)");
    ASSERT_EQ(tape.st, YEPTRIS_OK);
    EXPECT_EQ(tape.json, "10000");
    JmesRun doc_r = run_doc(doc, "items[*].v | length(@)", false, false);
    ASSERT_EQ(doc_r.st, YEPTRIS_OK);
    EXPECT_EQ(doc_r.json, "20000");
}

} // namespace
