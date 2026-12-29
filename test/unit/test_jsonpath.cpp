// test_jsonpath.cpp — the JSONPath query face (#1978): RFC 9535.
// The compiler's validity classes (syntax, unknown function, arity,
// well-typedness, I-JSON integer range), evaluation over the tape and
// the DOM (the YAML leg) with route parity, the selectors (name,
// wildcard, index, slice, filter, descendant), the Nothing/null and
// comparison semantics, the five function extensions (length, count,
// match, search, value) with the RFC 9485 I-Regexp bridge, Normalized
// Paths, the result accessors, the published compliance suite
// (jsonpath-standard/jsonpath-compliance-test-suite, pinned in
// scripts/fetch-corpora.sh; the test skips cleanly when absent) and a
// large-projection single-pass check.
#include <gtest/gtest.h>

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
#include <yeptris/json.h>
#include <yeptris/jsonpath.h>
#include <yeptris/parse.h>
#include <yeptris/tape.h>

#ifndef TEST_JSONPATH_CORPUS_DIR
#define TEST_JSONPATH_CORPUS_DIR ""
#endif

namespace {

struct TapeGuard {
    yeptris_json_tape t{};

    ~TapeGuard() {
        yeptris_tape_free(&t);
    }
};

struct ExprGuard {
    yeptris_jsonpath* e = nullptr;

    ~ExprGuard() {
        yeptris_jsonpath_free(e);
    }
};

struct ResGuard {
    yeptris_jsonpath_result* r = nullptr;

    ~ResGuard() {
        yeptris_jsonpath_result_free(r);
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
    g.e = yeptris_jsonpath_compile(expr.data(), expr.size(), &st);
    return st;
}

static std::string result_json(const yeptris_jsonpath_result* r) {
    size_t len = 0;
    char* s = yeptris_jsonpath_result_json(r, &len);
    std::string out(s != nullptr ? s : "", s != nullptr ? len : 0);
    free(s);
    return out;
}

static std::vector<std::string> result_paths(const yeptris_jsonpath_result* r) {
    std::vector<std::string> out;
    size_t n = yeptris_jsonpath_result_count(r);
    for (size_t i = 0; i < n; i++) {
        size_t len = 0;
        char* p = yeptris_jsonpath_result_path(r, i, &len);
        out.push_back(p != nullptr ? std::string(p, len) : std::string());
        free(p);
    }
    return out;
}

struct JpRun {
    YeptrisStatus st = YEPTRIS_OK;
    std::string json;
    std::vector<std::string> paths;
};

static JpRun run_tape(const std::string& doc, const std::string& expr) {
    JpRun out;
    ExprGuard g;
    out.st = compile_into(expr, g);
    if (out.st != YEPTRIS_OK) {
        return out;
    }
    TapeGuard tp;
    YeptrisStatus pst = yeptris_parse_json_tape(doc.data(), doc.size(), &tp.t);
    EXPECT_EQ(pst, YEPTRIS_OK) << doc;
    ResGuard r;
    out.st = yeptris_tape_jsonpath_eval(&tp.t, g.e, &r.r);
    if (out.st == YEPTRIS_OK) {
        out.json = result_json(r.r);
        out.paths = result_paths(r.r);
    }
    return out;
}

static JpRun run_doc(const std::string& doc, const std::string& expr, bool materialize, bool yaml) {
    JpRun out;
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
    out.st = yeptris_document_jsonpath_eval(dg.d, g.e, &r.r);
    if (out.st == YEPTRIS_OK) {
        out.json = result_json(r.r);
        out.paths = result_paths(r.r);
    }
    return out;
}

// ---- semantic JSON comparison (object order irrelevant) ------------------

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

static std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) {
        return "";
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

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

static std::vector<std::string> node_string_array(YeptrisNode node) {
    std::vector<std::string> out;
    if (node == nullptr || yeptris_node_kind(node) != YEPTRIS_NODE_SEQUENCE) {
        return out;
    }
    size_t n = yeptris_node_seq_count(node);
    for (size_t i = 0; i < n; i++) {
        out.push_back(node_text(yeptris_node_seq_at(node, i)));
    }
    return out;
}

// ---- one eval on all routes: the common test helper ----------------------

static void expect_eval(const std::string& doc, const std::string& expr, const std::string& want) {
    JpRun tape = run_tape(doc, expr);
    ASSERT_EQ(tape.st, YEPTRIS_OK) << expr << " :: " << yeptris_last_error(nullptr, nullptr);
    EXPECT_TRUE(json_text_equal(tape.json, want))
        << expr << " -> " << tape.json << " want " << want;
    for (int mode = 0; mode < 3; mode++) {
        JpRun d = run_doc(doc, expr, mode != 1, mode == 2);
        ASSERT_EQ(d.st, YEPTRIS_OK) << expr;
        EXPECT_EQ(d.json, tape.json) << expr << " (route mode " << mode << ")";
        EXPECT_EQ(d.paths, tape.paths) << expr << " (paths, route mode " << mode << ")";
    }
}

static void expect_paths(const std::string& doc, const std::string& expr,
                         const std::vector<std::string>& want) {
    JpRun tape = run_tape(doc, expr);
    ASSERT_EQ(tape.st, YEPTRIS_OK) << expr << " :: " << yeptris_last_error(nullptr, nullptr);
    EXPECT_EQ(tape.paths, want) << expr;
    for (int mode = 0; mode < 3; mode++) {
        JpRun d = run_doc(doc, expr, mode != 1, mode == 2);
        ASSERT_EQ(d.st, YEPTRIS_OK) << expr;
        EXPECT_EQ(d.json, tape.json) << expr << " (route mode " << mode << ")";
        EXPECT_EQ(d.paths, want) << expr << " (paths, route mode " << mode << ")";
    }
}

const char* const kDoc = R"({"foo":{"bar":[1,2,3],"baz":"qux"},"list":[
  {"a":1,"b":"x"},{"a":4,"b":"y"},{"a":10,"b":"z"}],"n":-3,"s":"héllo"})";

// ---- compilation surface -------------------------------------------------

TEST(JsonPath, CompileErrorsCarryThePublishedClasses) {
    struct Row {
        const char* expr;
        YeptrisStatus st;
    };
    const Row rows[] = {
        {"", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {" $", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$ ", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$.a ", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$.&", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$.1", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$.a-b", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[]", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[0,]", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[,0]", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[0 2]", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$..", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$.. a", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$. a", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[01]", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[-0]", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[+1]", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[1.0]", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[1:2:3:4]", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($["\x12"])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($["\'"])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($['\"'])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($["\uD800"])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($["\uDC00"])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($["\uD800\uD800"])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($["\uD800\u1234"])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?'\uD800' == '\uD800'])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?true])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?'abc'])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?2])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?@.a==.1])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?@.a==012])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?@.a==--1])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?@.a==1e])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?@.a==1e2.3])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?@.a==True])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?!!@.a])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?match(@.a, 'a.*'])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?count (@.*)==1])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {"$[?@[ 0 ] == 1]", YEPTRIS_ERROR_JSONPATH_TYPE},
        {R"($[?length(@.a)])", YEPTRIS_ERROR_JSONPATH_TYPE},
        {R"($[?count(1)>2])", YEPTRIS_ERROR_JSONPATH_TYPE},
        {R"($[?length(@.*)<3])", YEPTRIS_ERROR_JSONPATH_TYPE},
        {R"($[?length(@[1, 2])<3])", YEPTRIS_ERROR_JSONPATH_TYPE},
        {R"($[?match(@.a, 'a.*')==true])", YEPTRIS_ERROR_JSONPATH_TYPE},
        {R"($[?value(@.a)])", YEPTRIS_ERROR_JSONPATH_TYPE},
        {R"($[?@[*]==0])", YEPTRIS_ERROR_JSONPATH_TYPE},
        {R"($[?@[0:0]==0])", YEPTRIS_ERROR_JSONPATH_TYPE},
        {R"($[?@..a==0])", YEPTRIS_ERROR_JSONPATH_TYPE},
        {R"($[?(@.a)==1])", YEPTRIS_ERROR_JSONPATH_SYNTAX},
        {R"($[?count()==1])", YEPTRIS_ERROR_JSONPATH_ARITY},
        {R"($[?count(@.a,@.b)==1])", YEPTRIS_ERROR_JSONPATH_ARITY},
        {R"($[?length()==1])", YEPTRIS_ERROR_JSONPATH_ARITY},
        {R"($[?match(@.a)])", YEPTRIS_ERROR_JSONPATH_ARITY},
        {R"($[?match(@.a,@.b,@.c)==1])", YEPTRIS_ERROR_JSONPATH_ARITY},
        {R"($[?search(@.a)])", YEPTRIS_ERROR_JSONPATH_ARITY},
        {R"($[?value()==4])", YEPTRIS_ERROR_JSONPATH_ARITY},
        {R"($[?value(@.a,@.b)==4])", YEPTRIS_ERROR_JSONPATH_ARITY},
        {R"($[?foo(@.a)])", YEPTRIS_ERROR_JSONPATH_UNKNOWN_FUNCTION},
        {"$[-9007199254740992]", YEPTRIS_ERROR_JSONPATH_VALUE},
        {"$[9007199254740992]", YEPTRIS_ERROR_JSONPATH_VALUE},
        {"$[9007199254740992::]", YEPTRIS_ERROR_JSONPATH_VALUE},
        {"$[::-9007199254740992]", YEPTRIS_ERROR_JSONPATH_VALUE},
        {"$[231584178474632390847141970017375815706539969331281128078915168015826259279872]",
         YEPTRIS_ERROR_JSONPATH_VALUE},
    };
    for (const Row& row : rows) {
        ExprGuard g;
        YeptrisStatus st = compile_into(row.expr, g);
        EXPECT_EQ(st, row.st) << row.expr;
        EXPECT_EQ(g.e, nullptr) << row.expr;
        EXPECT_STRNE(yeptris_last_error(nullptr, nullptr), "") << row.expr;
    }
    // invalid UTF-8 in the query text
    {
        std::string bad = "$.";
        bad += (char)0xFF;
        ExprGuard g;
        YeptrisStatus st = compile_into(bad, g);
        EXPECT_EQ(st, YEPTRIS_ERROR_JSONPATH_SYNTAX);
        EXPECT_EQ(g.e, nullptr);
    }
    // raw control character in a string literal
    {
        std::string sel = "$[\"";
        sel += '\0';
        sel += "\"]";
        ExprGuard g;
        YeptrisStatus st = compile_into(sel, g);
        EXPECT_EQ(st, YEPTRIS_ERROR_JSONPATH_SYNTAX);
        EXPECT_EQ(g.e, nullptr);
    }
    // valid queries compile cleanly
    const char* const ok[] = {
        "$",
        "$.a",
        "$['a']",
        "$[\"a\"]",
        "$[0]",
        "$[-1]",
        "$[1:2:3]",
        "$[::0]",
        "$.*",
        "$..a",
        "$..[*]",
        "$[?@.a]",
        "$[?@.a==1]",
        "$[?length(@)>0]",
        "$[?match(@,'a')]",
        "$[?count(@.*)==1]",
        "$[?value(@.*)==1]",
        R"($[?length(@ .a .b) == 3])",
        R"($[?length(@)==length($ [0] .a)])",
        R"($[?@.a=="a" && @.b>1 || !@.c])",
        R"($[?@ == -0])",
        R"($[?@ == 1e2])",
        "$[?count(\n@.*)==1]",
        R"($[?! @.a])",
    };
    for (const char* expr : ok) {
        ExprGuard g;
        YeptrisStatus st = compile_into(expr, g);
        EXPECT_EQ(st, YEPTRIS_OK) << expr << " :: " << yeptris_last_error(nullptr, nullptr);
        EXPECT_NE(g.e, nullptr) << expr;
    }
    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_jsonpath_compile(nullptr, 0, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
}

TEST(JsonPath, CompileErrorReportsColumn) {
    ExprGuard g;
    YeptrisStatus st = compile_into("foo", g);
    ASSERT_EQ(st, YEPTRIS_ERROR_JSONPATH_SYNTAX);
    uint32_t line = 0, col = 0;
    const char* msg = yeptris_last_error(&line, &col);
    EXPECT_NE(strstr(msg, "syntax error"), nullptr) << msg;
    EXPECT_EQ(line, 1u);
    EXPECT_EQ(col, 1u);
    ExprGuard g2;
    st = compile_into("$.a ", g2);
    ASSERT_EQ(st, YEPTRIS_ERROR_JSONPATH_SYNTAX);
    msg = yeptris_last_error(&line, &col);
    EXPECT_EQ(line, 1u);
    EXPECT_GT(col, 1u);
}

// ---- basic selectors across all routes -----------------------------------

TEST(JsonPath, BasicSelectorsAndSegments) {
    expect_eval(kDoc, "$", std::string("[") + kDoc + "]");
    expect_eval(kDoc, "$.foo.bar", "[[1,2,3]]");
    expect_eval(kDoc, "$['foo']['bar']", "[[1,2,3]]");
    expect_eval(kDoc, R"($["foo"].baz)", R"(["qux"])");
    expect_eval(kDoc, "$.foo.bar[0]", "[1]");
    expect_eval(kDoc, "$.foo.bar[-1]", "[3]");
    expect_eval(kDoc, "$.foo.bar[-4]", "[]");
    expect_eval(kDoc, "$.foo.bar[3]", "[]");
    expect_eval(kDoc, "$.foo.bar[0,2]", "[1,3]");
    expect_eval(kDoc, "$.foo.bar[0,0]", "[1,1]");
    expect_eval(kDoc, "$.foo.*", R"([[1,2,3],"qux"])");
    expect_eval(kDoc, "$.list[*].a", "[1,4,10]");
    expect_eval(kDoc, "$.list[?@.a > 2].b", R"(["y","z"])");
    expect_eval(kDoc, "$..bar", "[[1,2,3]]");
    expect_eval(kDoc, "$..a", "[1,4,10]");
    expect_eval(kDoc, "$..[0]", R"([1,{"a":1,"b":"x"}])");
    expect_eval(kDoc, "$.nope", "[]");
    expect_eval(kDoc, "$.nope.deeper", "[]");
    expect_eval(kDoc, "$['s']", R"(["héllo"])");
}

// ---- null vs Nothing -----------------------------------------------------

TEST(JsonPath, NullIsNotNothing) {
    const char* doc = R"({"a":null,"b":[null],"c":[{}],"null":1,"x":{"a":null}})";
    expect_eval(doc, "$.a", "[null]");
    expect_eval(doc, "$.a[0]", "[]");
    expect_eval(doc, "$.a.d", "[]");
    expect_eval(doc, "$.b[0]", "[null]");
    expect_eval(doc, "$.b[*]", "[null]");
    expect_eval(doc, "$.b[?@]", "[null]");
    expect_eval(doc, "$.b[?@==null]", "[null]");
    expect_eval(doc, "$.c[?@.d==null]", "[]");
    expect_eval(doc, "$.null", "[1]");
    expect_eval(R"({"x":[{"a":null}]})", "$.x[?@.a == null]", R"([{"a":null}])");
    expect_eval(R"({"x":[{"a":null}]})", "$.x[?@.a == @.missing]", "[]");
    expect_eval(R"({"p":1,"q":2})", "$[?@.missing == @.othermissing]", "[1,2]");
}

// ---- comparisons and logical operators -----------------------------------

TEST(JsonPath, ComparisonsAndLogicalOperators) {
    const char* doc = R"({"v":[0,1,2,"a","b",true,false,null,[1,2],{"x":1}]})";
    expect_eval(doc, "$.v[?@ == 1]", "[1]");
    expect_eval(doc, "$.v[?@ == 1.0]", "[1]");
    expect_eval(doc, "$.v[?@ != 1]", R"([0,2,"a","b",true,false,null,[1,2],{"x":1}])");
    expect_eval(doc, "$.v[?@ < 2]", "[0,1]");
    expect_eval(doc, "$.v[?@ <= 0]", "[0]");
    expect_eval(doc, "$.v[?@ > 0]", "[1,2]");
    expect_eval(doc, "$.v[?@ >= 1]", "[1,2]");
    expect_eval(doc, "$.v[?@ == null]", "[null]");
    expect_eval(doc, "$.v[?@ == 'a']", R"(["a"])");
    expect_eval(doc, "$.v[?@ < 'b']", R"(["a"])");
    expect_eval(doc, "$.v[?@ < @]", "[]");
    expect_eval(doc, "$.v[?@ <= @]", R"([0,1,2,"a","b",true,false,null,[1,2],{"x":1}])");
    expect_eval(doc, "$.v[?@ == @]", R"([0,1,2,"a","b",true,false,null,[1,2],{"x":1}])");
    expect_eval(doc, "$.v[?1 <= 2]", R"([0,1,2,"a","b",true,false,null,[1,2],{"x":1}])");
    expect_eval(doc, "$.v[?@.a == $.absent]", R"([0,1,2,"a","b",true,false,null,[1,2],{"x":1}])");
    // deep equality of arrays/objects
    const char* eq =
        R"({"vals":[{"x":1,"y":[2]},{"y":[2],"x":1},[1,{"x":2}],[1,{"x":2}],{"x":1}]})";
    expect_eval(eq, "$.vals[?@ == $.vals[0]]", R"([{"x":1,"y":[2]},{"y":[2],"x":1}])");
    expect_eval(eq, "$.vals[?@ == $.vals[2]]", R"([[1,{"x":2}],[1,{"x":2}]])");
    // logical operators and grouping
    const char* lg = R"({"v":[{"a":1,"b":1},{"a":1},{"b":1},{"c":1}]})";
    expect_eval(lg, "$.v[?@.a && @.b]", R"([{"a":1,"b":1}])");
    expect_eval(lg, "$.v[?@.a || @.b]", R"([{"a":1,"b":1},{"a":1},{"b":1}])");
    expect_eval(lg, "$.v[?!@.a]", R"([{"b":1},{"c":1}])");
    expect_eval(lg, "$.v[?(@.a && !@.b)]", R"([{"a":1}])");
    expect_eval(lg, "$.v[?!(@.a || @.b)]", R"([{"c":1}])");
    // existence of a null node is true; @.a==null only when present
    expect_eval(R"({"v":[{"a":null},{"a":false},{"a":0},{}]})", "$.v[?@.a]",
                R"([{"a":null},{"a":false},{"a":0}])");
    expect_eval(R"({"v":[{"a":null},{"a":false},{"a":0},{}]})", "$.v[?@.a == null]",
                R"([{"a":null}])");
}

// ---- filters, nesting, root/current scoping ------------------------------

TEST(JsonPath, FiltersAndNesting) {
    const char* doc = R"({"a":[3,5,1,2,4,6,{"b":"j"},{"b":"k"},{"b":{}},{"b":"kilo"}],)"
                      R"("o":{"p":1,"q":2,"r":3,"s":5,"t":{"u":6}},"e":"f"})";
    expect_eval(doc, "$.a[?@.b == 'kilo']", R"([{"b":"kilo"}])");
    expect_eval(doc, "$.a[?(@.b == 'kilo')]", R"([{"b":"kilo"}])");
    expect_eval(doc, "$.a[?@>3.5]", "[5,4,6]");
    expect_eval(doc, "$.a[?@.b]", R"([{"b":"j"},{"b":"k"},{"b":{}},{"b":"kilo"}])");
    expect_eval(
        doc, "$[?@.*]",
        R"([[3,5,1,2,4,6,{"b":"j"},{"b":"k"},{"b":{}},{"b":"kilo"}],{"p":1,"q":2,"r":3,"s":5,"t":{"u":6}}])");
    expect_eval(doc, "$[?@[?@.b]]", R"([[3,5,1,2,4,6,{"b":"j"},{"b":"k"},{"b":{}},{"b":"kilo"}]])");
    expect_eval(doc, R"($.a[?@<2 || @.b == "k"])", R"([1,{"b":"k"}])");
    expect_eval(doc, "$.a[?match(@.b, '[jk]')]", R"([{"b":"j"},{"b":"k"}])");
    expect_eval(doc, "$.a[?search(@.b, '[jk]')]", R"([{"b":"j"},{"b":"k"},{"b":"kilo"}])");
    expect_eval(doc, "$.o[?@>1 && @<4]", "[2,3]");
    expect_eval(doc, "$.o[?@.u || @.x]", R"([{"u":6}])");
    expect_eval(doc, "$.a[?@.b == $.x]", "[3,5,1,2,4,6]");
    expect_eval(doc, "$.a[?@ == @]", R"([3,5,1,2,4,6,{"b":"j"},{"b":"k"},{"b":{}},{"b":"kilo"}])");
    expect_eval(doc, "$.o[?@<3, ?@<3]", "[1,2,1,2]");
    // root $ inside a filter compares against the document root
    expect_eval(R"({"limit":2,"items":[1,2,3,4]})", "$.items[?@ > $.limit]", "[3,4]");
    // nested filter: @ refers to the directly enclosing filter's current node
    expect_eval(R"({"rows":[[1,7],[2],[9,10]],"gate":5})", "$.rows[?@[?@ > 5]]", "[[1,7],[9,10]]");
    // whitespace forms from the grammar
    expect_eval(R"([{"a":{"b":"foo"}}])", "$[?length(@ .a .b) == 3 ]", R"([{"a":{"b":"foo"}}])");
    expect_eval(R"([{"a":"xy"}])", "$[? @.a == 'xy' ]", R"([{"a":"xy"}])");
    expect_eval(R"([{"a":"xy"}])", "$[?!\t@.missing]", R"([{"a":"xy"}])");
}

// ---- slices --------------------------------------------------------------

TEST(JsonPath, SliceSelectors) {
    const char* doc = R"([0,1,2,3,4,5,6,7,8,9])";
    expect_eval(doc, "$[1:3]", "[1,2]");
    expect_eval(doc, "$[5:]", "[5,6,7,8,9]");
    expect_eval(doc, "$[1:5:2]", "[1,3]");
    expect_eval(doc, "$[5:1:-2]", "[5,3]");
    expect_eval(doc, "$[::-1]", "[9,8,7,6,5,4,3,2,1,0]");
    expect_eval(doc, "$[:0:-1]", "[9,8,7,6,5,4,3,2,1]");
    expect_eval(doc, "$[2::-1]", "[2,1,0]");
    expect_eval(doc, "$[-1:-3:-1]", "[9,8]");
    expect_eval(doc, "$[-1:-7:-2]", "[9,7,5]");
    expect_eval(doc, "$[-5:7]", "[5,6]");
    expect_eval(doc, "$[-2:]", "[8,9]");
    expect_eval(doc, "$[1:-1]", "[1,2,3,4,5,6,7,8]");
    expect_eval(doc, "$[1:2:0]", "[]");
    expect_eval(doc, "$[::0]", "[]");
    expect_eval(doc, "$[0:10]", "[0,1,2,3,4,5,6,7,8,9]");
    expect_eval(doc, "$[2:2]", "[]");
    expect_eval(doc, "$[:]", "[0,1,2,3,4,5,6,7,8,9]");
    expect_eval(doc, "$[::]", "[0,1,2,3,4,5,6,7,8,9]");
    expect_eval(doc, "$[9007199254740991::]", "[]");
    expect_eval(doc, "$[-9007199254740991::]", "[0,1,2,3,4,5,6,7,8,9]");
    expect_eval(doc, "$[::-9007199254740991]", "[9]");
    expect_eval(doc, "$[1:10:113667776004]", "[1]");
    expect_eval(doc, "$[-1:-10:-113667776004]", "[9]");
    expect_eval(doc, "$[2:113667776004]", "[2,3,4,5,6,7,8,9]");
    expect_eval(doc, "$[-113667776004:1]", "[0]");
    expect_eval(doc, "$[113667776004:0:-1]", "[9,8,7,6,5,4,3,2,1]");
    expect_eval(doc, "$[3:-113667776004:-1]", "[3,2,1,0]");
    // slice spaces and chaining
    expect_eval(doc, "$[1 : 5 : 2]", "[1,3]");
    expect_eval(R"([[0,1,2],[3,4,5],[6,7,8]])", "$[0:2][1:2]", "[1,4]");
    expect_eval(R"({"a":"not an array"})", "$.a[0:2]", "[]");
}

// ---- descendant segments + duplicates ------------------------------------

TEST(JsonPath, DescendantAndDuplicates) {
    const char* doc = R"({"o":{"j":1,"k":2},"a":[5,3,[{"j":4},{"k":6}]]})";
    expect_eval(doc, "$..j", "[1,4]");
    expect_eval(doc, "$..[0]", R"([5,{"j":4}])");
    expect_eval(doc, "$..o", R"([{"j":1,"k":2}])");
    expect_eval(doc, "$.a..[0,1]", R"([5,3,{"j":4},{"k":6}])");
    expect_eval(doc, "$..*",
                R"([{"j":1,"k":2},[5,3,[{"j":4},{"k":6}]],1,2,5,3,)"
                R"([{"j":4},{"k":6}],{"j":4},{"k":6},4,6])");
    expect_eval(R"({"x":{"a":"b"},"y":{"a":"c"}})", "$..a", R"(["b","c"])");
    // duplicates keep their multiplicity and order
    expect_eval(R"(["a","b"])", "$[0,0]", R"(["a","a"])");
    expect_eval(R"(["a","b","c","d","e","f","g"])", "$[0:2, 5]", R"(["a","b","f"])");
    expect_eval(R"(["a","b","c","d"])", "$[0, 1, 0, 3]", R"(["a","b","a","d"])");
}

// ---- functions: length, count, value -------------------------------------

TEST(JsonPath, FunctionsLengthCountValue) {
    expect_eval(R"([{"s":"😀☺"}])", "$[?length(@.s) == 2]", R"([{"s":"😀☺"}])");
    expect_eval(R"([{"s":"abc"}])", "$[?length(@.s) == 3]", R"([{"s":"abc"}])");
    expect_eval(R"({"v":[1,true,null,{},[],"ab",{"a":1,"b":2}]})", "$.v[?length(@) >= 1]",
                R"(["ab",{"a":1,"b":2}])");
    expect_eval(R"({"v":[1,true,null,{},[],"ab",{"a":1,"b":2}]})", "$.v[?length(@) >= 0]",
                R"([{},[],"ab",{"a":1,"b":2}])");
    expect_eval(R"({"v":[{"a":[1,2,3]},{"a":[1],"d":"f"},{"a":1,"d":"f"},{}]})",
                "$.v[?count(@..*) > 2]", R"([{"a":[1,2,3]},{"a":[1],"d":"f"}])");
    expect_eval(R"({"v":[{"a":[1]},{"a":[1,2]}]})", "$.v[?count(@.a[*]) > 1]", R"([{"a":[1,2]}])");
    expect_eval(R"({"v":[{"a":[1],"d":"f"},{"a":1,"d":"f"},{"a":1}]})",
                "$.v[?count(@['a','d']) > 1]", R"([{"a":[1],"d":"f"},{"a":1,"d":"f"}])");
    expect_eval(R"({"v":[{"a":1},{}]})", "$.v[?count(@.a) == 1]", R"([{"a":1}])");
    expect_eval(R"({"v":[{"a":null},{}]})", "$.v[?count(@.a) == 1]", R"([{"a":null}])");
    expect_eval(R"({"v":[[4],{"foo":4},{"foo":5},[1,2],[]]})", "$.v[?value(@.*) == 4]",
                R"([[4],{"foo":4}])");
    expect_eval(R"({"v":[{"a":"ab"},{"a":"abc"},{"b":"ab"}]})", "$.v[?length(value(@.a)) == 2]",
                R"([{"a":"ab"}])");
    expect_eval(R"({"v":["ab","abc","xabc","abx"]})", "$.v[?length(@)==3 && length(@)>2]",
                R"(["abc","abx"])");
}

// ---- functions: match, search + the I-Regexp bridge ----------------------

TEST(JsonPath, FunctionsMatchSearch) {
    const char* doc = R"({"v":["ab","abc","bc","xabc","abx"]})";
    expect_eval(doc, "$.v[?match(@, 'a.*')]", R"(["ab","abc","abx"])");
    expect_eval(doc, "$.v[?search(@, 'a.*')]", R"(["ab","abc","xabc","abx"])");
    expect_eval(doc, "$.v[?!match(@, 'a.*')]", R"(["bc","xabc"])");
    expect_eval(doc, R"($.v[?match(@, "a.*")])", R"(["ab","abc","abx"])");
    // alternation
    const char* alt = R"({"v":["ab","cd","abcd","xab","cdx"]})";
    expect_eval(alt, "$.v[?match(@, 'ab|cd')]", R"(["ab","cd"])");
    expect_eval(alt, "$.v[?search(@, 'ab|cd')]", R"(["ab","cd","abcd","xab","cdx"])");
    // dot: everything except LF/CR (U+2028 and U+2029 match)
    const char* dot = R"({"v":["a\nb","a\rb","a\u2028b","a\u2029b","axb"]})";
    expect_eval(dot, "$.v[?match(@, 'a.b')]", R"(["a\u2028b","a\u2029b","axb"])");
    expect_eval(dot, "$.v[?search(@, 'a.b')]", R"(["a\u2028b","a\u2029b","axb"])");
    // anchors are ordinary characters in I-Regexp
    expect_eval(R"({"v":["^abc","abc","a^b"]})", "$.v[?match(@, '^ab.*')]", R"(["^abc"])");
    expect_eval(R"({"v":["^abc","abc","a^b"]})", "$.v[?match(@, 'a^b')]", R"(["a^b"])");
    expect_eval(R"({"v":["a^bc","abc"]})", "$.v[?search(@, '^b')]", R"(["a^bc"])");
    expect_eval(R"({"v":["a^bc","abc"]})", "$.v[?search(@, '^a')]", "[]");
    expect_eval(R"({"v":["ab$c","ab","a$b"]})", "$.v[?search(@, 'b$')]", R"(["ab$c"])");
    // character classes, ranges, quantifiers, escapes
    expect_eval(R"({"v":["ab","cb","db","aab",""]})", "$.v[?match(@, '[a-c]+')]",
                R"(["ab","cb","aab"])");
    expect_eval(R"({"v":["abc","abbc","ac"]})", "$.v[?match(@, 'ab{1,2}c')]", R"(["abc","abbc"])");
    expect_eval(R"({"v":["a.c","abc"]})", R"($.v[?match(@, 'a\\.c')])", R"(["a.c"])");
    expect_eval(R"({"v":["a+c","aac"]})", R"($.v[?match(@, 'a\\+c')])", R"(["a+c"])");
    expect_eval(R"({"v":["a.c","abc"]})", "$.v[?match(@, 'a[.b]c')]", R"(["a.c","abc"])");
    expect_eval(R"({"v":["a.c","a]c","abc"]})", R"($.v[?match(@, 'a[\\].]c')])",
                R"(["a.c","a]c"])");
    // unicode general categories
    const char* cats = R"({"v":["Ж","ж","1","Жж"]})";
    expect_eval(cats, R"($.v[?match(@, '\\p{Lu}')])", R"(["Ж"])");
    expect_eval(cats, R"($.v[?match(@, '\\P{Lu}')])", R"(["ж","1"])");
    expect_eval(cats, R"($.v[?search(@, '\\p{Lu}')])", R"(["Ж","Жж"])");
    expect_eval(cats, R"($.v[?search(@, '\\P{Lu}')])", R"(["ж","1","Жж"])");
    // non-string operands and non-conforming patterns are LogicalFalse
    expect_eval(doc, "$.v[?match(@, 1)]", "[]");
    expect_eval(doc, "$.v[?match(1, 'a.*')]", "[]");
    expect_eval(doc, "$.v[?search(@, 1)]", "[]");
    expect_eval(doc, "$.v[?search(1, 'a.*')]", "[]");
    expect_eval(doc, "$.v[?match(@, '[')]", "[]");
    expect_eval(doc, "$.v[?match(@, 'a{')]", "[]");
    expect_eval(doc, R"($.v[?match(@, '\\d')])", "[]"); /* \d is not an I-Regexp escape */
    // empty pattern: match("", "") true; search(x, "") true
    expect_eval(R"({"v":["","a"]})", "$.v[?match(@, '')]", R"([""])");
    expect_eval(R"({"v":["","a"]})", "$.v[?search(@, '')]", R"(["","a"])");
    // a regexp taken from the document
    expect_eval(R"({"regex":"a.*","values":["ab","xab","bc"]})", "$.values[?match(@, $.regex)]",
                R"(["ab"])");
    expect_eval(R"({"regex":"a.*","values":["ab","xab","bc"]})", "$.values[?search(@, $.regex)]",
                R"(["ab","xab"])");
    expect_eval(R"({"regex":"[jk]","values":["j","k","l"]})", "$.values[?match(@, $.regex)]",
                R"(["j","k"])");
}

// ---- Normalized Paths (RFC 9535 §2.7) ------------------------------------

TEST(JsonPath, NormalizedPaths) {
    expect_paths(R"({"k":"v"})", "$", {"$"});
    expect_paths(R"({"a":1})", "$.a", {"$['a']"});
    expect_paths(R"({"a":1})", R"($["a"])", {"$['a']"});
    expect_paths(R"({"a":{"b":[10,20,30]}})", "$.a.b[1:2]", {"$['a']['b'][1]"});
    expect_paths("[0,1,2,3,4]", "$[-3]", {"$[2]"});
    expect_paths("[[1],[2]]", "$[*][0]", {"$[0][0]", "$[1][0]"});
    expect_paths(R"({"a":1,"b":2})", "$.*", {"$['a']", "$['b']"});
    expect_paths("[7]", "$[0,0]", {"$[0]", "$[0]"});
    expect_paths(R"({"p":1,"q":2})", "$[?@>1]", {"$['q']"});
    expect_paths(R"([{"a":1},{"a":2}])", "$[?@.a>1]", {"$[1]"});
    expect_paths(R"({"o":{"j":1,"k":2},"a":[5,3,[{"j":4},{"k":6}]]})", "$..j",
                 {"$['o']['j']", "$['a'][2][0]['j']"});
    // escapes: unicode escapes decode to the member name
    expect_paths(R"({"\u000b":1})", R"($["\u000B"])", {"$['\\u000b']"});
    expect_paths(R"({"a":1})", R"($["\u0061"])", {"$['a']"});
    // quotes/backslashes: apostrophe and backslash are escaped in paths
    expect_paths(R"({"'":1})", R"($["'"])", {"$['\\'']"});
    expect_paths(R"({"\\":1})", R"($["\\"])", {"$['\\\\']"});
    expect_paths(R"({"a'b":1})", R"($['a\'b'])", {"$['a\\'b']"});
    expect_paths(R"({"\"":1})", R"($['"'])", {"$['\"']"});
    // control escapes: \b \f \n \r \t, others \u00xx lowercase
    expect_paths(R"({"\b":1})", R"($["\b"])", {"$['\\b']"});
    expect_paths(R"({"\f":1})", R"($["\f"])", {"$['\\f']"});
    expect_paths(R"({"\n":1})", R"($["\n"])", {"$['\\n']"});
    expect_paths(R"({"\r":1})", R"($["\r"])", {"$['\\r']"});
    expect_paths(R"({"\t":1})", R"($["\t"])", {"$['\\t']"});
    expect_paths(R"({"\u0001":1})", R"($["\u0001"])", {"$['\\u0001']"});
    expect_paths(R"({"\u001f":1})", R"($["\u001f"])", {"$['\\u001f']"});
    // non-ASCII names are unescaped
    expect_paths(R"({"☺":1,"😀":2})", "$.☺", {"$['☺']"});
    expect_paths(R"({"☺":1,"😀":2})", "$.😀", {"$['😀']"});
    // empty member name
    expect_paths(R"({"":1})", "$['']", {"$['']"});
    // path accessor bounds / NULL
    size_t plen = 1;
    EXPECT_EQ(yeptris_jsonpath_result_path(nullptr, 0, &plen), nullptr);
    EXPECT_EQ(plen, 0u);
}

// ---- the result API ------------------------------------------------------

TEST(JsonPath, ResultAccessorsAndSerialization) {
    TapeGuard tp;
    std::string doc = R"({"arr":[1,2.5,"x",true,null,{"k":"v"}],"obj":{"a":1,"b":"two"},"e":""})";
    ASSERT_EQ(yeptris_parse_json_tape(doc.data(), doc.size(), &tp.t), YEPTRIS_OK);
    ExprGuard g;
    ASSERT_EQ(compile_into("$.arr[*]", g), YEPTRIS_OK);
    ResGuard rr;
    ASSERT_EQ(yeptris_tape_jsonpath_eval(&tp.t, g.e, &rr.r), YEPTRIS_OK);
    ASSERT_NE(rr.r, nullptr);
    EXPECT_EQ(yeptris_jsonpath_result_root(rr.r), 0u);
    EXPECT_EQ(yeptris_jsonpath_result_root(nullptr), YEPTRIS_JSONPATH_NONE);
    EXPECT_EQ(yeptris_jsonpath_result_count(rr.r), 6u);
    EXPECT_EQ(yeptris_jsonpath_result_count(nullptr), 0u);
    EXPECT_EQ(yeptris_jsonpath_result_at(rr.r, 6), YEPTRIS_JSONPATH_NONE);
    EXPECT_EQ(yeptris_jsonpath_result_at(nullptr, 0), YEPTRIS_JSONPATH_NONE);

    YeptrisJsonPathValue v{};
    YeptrisJsonPathHandle root = yeptris_jsonpath_result_root(rr.r);
    ASSERT_EQ(yeptris_jsonpath_value(rr.r, root, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JSONPATH_ARRAY);
    EXPECT_EQ(v.count, 6u);

    // element 0: int
    YeptrisJsonPathHandle e0 = yeptris_jsonpath_result_at(rr.r, 0);
    ASSERT_NE(e0, YEPTRIS_JSONPATH_NONE);
    ASSERT_EQ(yeptris_jsonpath_value(rr.r, e0, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JSONPATH_NUMBER);
    EXPECT_EQ(v.is_int, 1);
    EXPECT_EQ(v.i64, 1);
    EXPECT_DOUBLE_EQ(v.f64, 1.0);
    // element 1: float
    ASSERT_EQ(yeptris_jsonpath_value(rr.r, yeptris_jsonpath_result_at(rr.r, 1), &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JSONPATH_NUMBER);
    EXPECT_EQ(v.is_int, 0);
    EXPECT_DOUBLE_EQ(v.f64, 2.5);
    // element 2: string
    ASSERT_EQ(yeptris_jsonpath_value(rr.r, yeptris_jsonpath_result_at(rr.r, 2), &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JSONPATH_STRING);
    EXPECT_EQ(v.str_len, 1u);
    EXPECT_EQ(std::string(v.str, v.str_len), "x");
    // element 3: bool; element 4: null; element 5: object
    ASSERT_EQ(yeptris_jsonpath_value(rr.r, yeptris_jsonpath_result_at(rr.r, 3), &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JSONPATH_BOOL);
    EXPECT_EQ(v.b, 1);
    ASSERT_EQ(yeptris_jsonpath_value(rr.r, yeptris_jsonpath_result_at(rr.r, 4), &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JSONPATH_NULL);
    YeptrisJsonPathHandle obj = yeptris_jsonpath_result_at(rr.r, 5);
    ASSERT_NE(obj, YEPTRIS_JSONPATH_NONE);
    ASSERT_EQ(yeptris_jsonpath_value(rr.r, obj, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JSONPATH_OBJECT);
    EXPECT_EQ(v.count, 1u);
    const char* key = nullptr;
    size_t klen = 0;
    YeptrisJsonPathHandle mv = YEPTRIS_JSONPATH_NONE;
    ASSERT_EQ(yeptris_jsonpath_object_at(rr.r, obj, 0, &key, &klen, &mv), 1);
    EXPECT_EQ(std::string(key, klen), "k");
    ASSERT_EQ(yeptris_jsonpath_value(rr.r, mv, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JSONPATH_STRING);
    EXPECT_EQ(std::string(v.str, v.str_len), "v");
    EXPECT_EQ(yeptris_jsonpath_object_at(rr.r, obj, 1, nullptr, nullptr, nullptr), 0);
    EXPECT_NE(yeptris_jsonpath_object_get(rr.r, obj, "k", 1), YEPTRIS_JSONPATH_NONE);
    EXPECT_EQ(yeptris_jsonpath_object_get(rr.r, obj, "nope", 4), YEPTRIS_JSONPATH_NONE);
    // the bulk value-sequence read over the nodelist root
    YeptrisJsonPathValue vals[6]{};
    EXPECT_EQ(yeptris_jsonpath_array_values(rr.r, root, vals, 6), 6u);
    EXPECT_EQ(vals[0].kind, YEPTRIS_JSONPATH_NUMBER);
    EXPECT_EQ(vals[1].kind, YEPTRIS_JSONPATH_NUMBER);
    EXPECT_EQ(vals[4].kind, YEPTRIS_JSONPATH_NULL);
    YeptrisJsonPathValue one{};
    EXPECT_EQ(yeptris_jsonpath_array_values(rr.r, root, &one, 1), 6u);
    EXPECT_EQ(one.kind, YEPTRIS_JSONPATH_NUMBER);
    EXPECT_EQ(yeptris_jsonpath_array_at(rr.r, root, 6), YEPTRIS_JSONPATH_NONE);
    EXPECT_EQ(yeptris_jsonpath_array_at(rr.r, e0, 0), YEPTRIS_JSONPATH_NONE);
    EXPECT_EQ(yeptris_jsonpath_value(rr.r, 999999, &v), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_jsonpath_value(rr.r, root, nullptr), YEPTRIS_ERROR_ARG);
    // serialization text
    size_t len = 0;
    char* text = yeptris_jsonpath_result_json(rr.r, &len);
    ASSERT_NE(text, nullptr);
    std::string s(text, len);
    free(text);
    EXPECT_TRUE(json_text_equal(s, R"([1,2.5,"x",true,null,{"k":"v"}])")) << s;

    // a nodelist holding one array; the empty string keeps str == NULL
    ExprGuard g2;
    ASSERT_EQ(compile_into("$.arr", g2), YEPTRIS_OK);
    ResGuard r2;
    ASSERT_EQ(yeptris_tape_jsonpath_eval(&tp.t, g2.e, &r2.r), YEPTRIS_OK);
    EXPECT_EQ(yeptris_jsonpath_result_count(r2.r), 1u);
    YeptrisJsonPathHandle arr = yeptris_jsonpath_result_at(r2.r, 0);
    ASSERT_NE(arr, YEPTRIS_JSONPATH_NONE);
    ASSERT_EQ(yeptris_jsonpath_value(r2.r, arr, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JSONPATH_ARRAY);
    EXPECT_EQ(v.count, 6u);
    YeptrisJsonPathHandle el1 = yeptris_jsonpath_array_at(r2.r, arr, 1);
    ASSERT_NE(el1, YEPTRIS_JSONPATH_NONE);
    ASSERT_EQ(yeptris_jsonpath_value(r2.r, el1, &v), YEPTRIS_OK);
    EXPECT_DOUBLE_EQ(v.f64, 2.5);

    ExprGuard g3;
    ASSERT_EQ(compile_into("$.e", g3), YEPTRIS_OK);
    ResGuard r3;
    ASSERT_EQ(yeptris_tape_jsonpath_eval(&tp.t, g3.e, &r3.r), YEPTRIS_OK);
    YeptrisJsonPathHandle eh = yeptris_jsonpath_result_at(r3.r, 0);
    ASSERT_NE(eh, YEPTRIS_JSONPATH_NONE);
    ASSERT_EQ(yeptris_jsonpath_value(r3.r, eh, &v), YEPTRIS_OK);
    EXPECT_EQ(v.kind, YEPTRIS_JSONPATH_STRING);
    EXPECT_EQ(v.str_len, 0u);
    EXPECT_EQ(v.str, nullptr);

    // object member round trip through a selected object
    ExprGuard g4;
    ASSERT_EQ(compile_into("$.obj", g4), YEPTRIS_OK);
    ResGuard r4;
    ASSERT_EQ(yeptris_tape_jsonpath_eval(&tp.t, g4.e, &r4.r), YEPTRIS_OK);
    YeptrisJsonPathHandle o2 = yeptris_jsonpath_result_at(r4.r, 0);
    const char* k2 = nullptr;
    size_t kl2 = 0;
    YeptrisJsonPathHandle v2 = YEPTRIS_JSONPATH_NONE;
    ASSERT_EQ(yeptris_jsonpath_object_at(r4.r, o2, 0, &k2, &kl2, &v2), 1);
    EXPECT_EQ(std::string(k2, kl2), "a");
    ASSERT_EQ(yeptris_jsonpath_object_at(r4.r, o2, 1, &k2, &kl2, &v2), 1);
    EXPECT_EQ(std::string(k2, kl2), "b");
    YeptrisJsonPathHandle b = yeptris_jsonpath_object_get(r4.r, o2, "b", 1);
    ASSERT_NE(b, YEPTRIS_JSONPATH_NONE);
    ASSERT_EQ(yeptris_jsonpath_value(r4.r, b, &v), YEPTRIS_OK);
    EXPECT_EQ(std::string(v.str, v.str_len), "two");
}

TEST(JsonPath, ResultOutlivesCompiledExpression) {
    TapeGuard tp;
    const char* doc = R"({"ab":1,"xs":[1,2]})";
    ASSERT_EQ(yeptris_parse_json_tape(doc, strlen(doc), &tp.t), YEPTRIS_OK);
    ExprGuard g;
    ASSERT_EQ(compile_into(R"($['a\u0062'])", g), YEPTRIS_OK);
    ResGuard r;
    ASSERT_EQ(yeptris_tape_jsonpath_eval(&tp.t, g.e, &r.r), YEPTRIS_OK);
    yeptris_jsonpath_free(g.e);
    g.e = nullptr;
    EXPECT_TRUE(json_text_equal(result_json(r.r), "[1]"));
    std::vector<std::string> paths = result_paths(r.r);
    ASSERT_EQ(paths.size(), 1u);
    EXPECT_EQ(paths[0], "$['ab']");
}

// ---- tape/DOM/lenient parity over the compliance corpus -----------------

static const char* const kParityExprs[] = {
    "$",
    "$.a",
    "$['a']",
    "$.*",
    "$[*]",
    "$..*",
    "$..a",
    "$[0]",
    "$[-1]",
    "$[0:2]",
    "$[::-1]",
    "$[1:5:2]",
    "$[0,0]",
    "$['a','b']",
    "$[?@]",
    "$[?@ == 1]",
    "$[?@.a]",
    "$[?@.a > 1]",
    "$[?@.a == 'x']",
    "$[?@.a != null]",
    "$[?length(@) > 1]",
    "$[?count(@.*) == 1]",
    "$[?value(@.a) == 1]",
    "$[?match(@, 'a.*')]",
    "$[?search(@, 'a')]",
    "$[?@.a == $.b]",
    "$..[0]",
};

struct ParityStats {
    int checked = 0;
    int docs = 0;
};

static void parity_doc(const std::string& doc, bool yaml_same, ParityStats* stats) {
    stats->docs++;
    for (const char* expr : kParityExprs) {
        JpRun tape = run_tape(doc, expr);
        JpRun lazy = run_doc(doc, expr, false, false);
        EXPECT_EQ(lazy.st, tape.st) << expr << " :: " << doc;
        if (tape.st == YEPTRIS_OK) {
            EXPECT_EQ(lazy.json, tape.json) << expr << " :: " << doc;
            EXPECT_EQ(lazy.paths, tape.paths) << expr << " :: " << doc;
        }
        JpRun mat = run_doc(doc, expr, true, false);
        EXPECT_EQ(mat.st, tape.st) << expr << " :: " << doc;
        if (tape.st == YEPTRIS_OK) {
            EXPECT_EQ(mat.json, tape.json) << expr << " :: " << doc;
            EXPECT_EQ(mat.paths, tape.paths) << expr << " :: " << doc;
        }
        // the YAML leg: only when parsing the JSON text as YAML yields
        // the same document (YAML has different line-break characters —
        // U+2028/U+2029 fold — and rejects some JSON-legal control
        // characters); the DOM route itself is pinned by the
        // materialized-JSON leg above and by the unit tests' YAML legs
        if (yaml_same) {
            JpRun yaml = run_doc(doc, expr, true, true);
            EXPECT_EQ(yaml.st, tape.st) << expr << " :: " << doc;
            if (tape.st == YEPTRIS_OK && yaml.st == YEPTRIS_OK) {
                EXPECT_EQ(yaml.json, tape.json) << expr << " :: " << doc;
                EXPECT_EQ(yaml.paths, tape.paths) << expr << " :: " << doc;
            }
        }
        // lenient tape: same structure, same answer
        ExprGuard g;
        YeptrisStatus st = compile_into(expr, g);
        if (st == YEPTRIS_OK) {
            TapeGuard lt;
            YeptrisStatus pst = yeptris_parse_json_tape_lenient(doc.data(), doc.size(), &lt.t);
            if (pst == YEPTRIS_OK) {
                ResGuard r;
                YeptrisStatus est = yeptris_tape_jsonpath_eval(&lt.t, g.e, &r.r);
                EXPECT_EQ(est, tape.st) << expr << " (lenient) :: " << doc;
                if (est == YEPTRIS_OK) {
                    EXPECT_EQ(result_json(r.r), tape.json) << expr << " (lenient)";
                }
            }
        }
        stats->checked++;
    }
}

static void parity_corpus(ParityStats* stats) {
    const std::string dir = TEST_JSONPATH_CORPUS_DIR;
    if (dir.empty()) {
        GTEST_SKIP() << "corpus dir undefined";
    }
    const std::string path = dir + "/cts.json";
    const std::string text = read_file(path);
    if (text.empty()) {
        GTEST_SKIP() << "jsonpath compliance suite not fetched (" << path << ")";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument corpus = yeptris_parse_json(text.data(), text.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK) << path;
    ASSERT_NE(corpus, nullptr) << path;
    YeptrisNode root = yeptris_document_root(corpus, 0);
    YeptrisNode tests = member(root, "tests");
    ASSERT_NE(tests, nullptr) << path;
    size_t nt = yeptris_node_seq_count(tests);
    std::vector<std::string> docs;
    for (size_t i = 0; i < nt; i++) {
        YeptrisNode t = yeptris_node_seq_at(tests, i);
        YeptrisNode doc = member(t, "document");
        if (doc != nullptr) {
            docs.push_back(dump_node(doc));
        }
    }
    yeptris_document_free(corpus);
    ASSERT_GT(docs.size(), 100u);
    // unique documents keep the sweep bounded
    std::sort(docs.begin(), docs.end());
    docs.erase(std::unique(docs.begin(), docs.end()), docs.end());
    for (const std::string& doc : docs) {
        bool yaml_same = false;
        YeptrisStatus jst = YEPTRIS_OK;
        YeptrisStatus yst = YEPTRIS_OK;
        YeptrisDocument jd = yeptris_parse_json(doc.data(), doc.size(), &jst);
        YeptrisDocument yd = yeptris_parse(doc.data(), doc.size(), &yst);
        if (jd != nullptr && yd != nullptr && jst == YEPTRIS_OK && yst == YEPTRIS_OK) {
            yaml_same = node_equal(yeptris_document_root(jd, 0), yeptris_document_root(yd, 0));
        }
        yeptris_document_free(jd);
        yeptris_document_free(yd);
        parity_doc(doc, yaml_same, stats);
    }
    EXPECT_GT(stats->checked, 1000);
}

TEST(JsonPath, TapeDomParityComplianceCorpus) {
    ParityStats stats;
    parity_corpus(&stats);
}

// ---- the published RFC 9535 compliance suite -----------------------------

struct ComplStats {
    int total = 0;
    int valid = 0;
    int invalid = 0;
    int passed = 0;
    int failed = 0;
};

static bool jsonpath_compile_error(YeptrisStatus st) {
    return st == YEPTRIS_ERROR_JSONPATH_SYNTAX || st == YEPTRIS_ERROR_JSONPATH_UNKNOWN_FUNCTION ||
           st == YEPTRIS_ERROR_JSONPATH_ARITY || st == YEPTRIS_ERROR_JSONPATH_TYPE ||
           st == YEPTRIS_ERROR_JSONPATH_VALUE;
}

static std::vector<std::string> node_texts(YeptrisNode seq) {
    return node_string_array(seq);
}

/* Compares the produced nodelist + Normalized Paths against an expected
 * pair (the "result"/"result_paths" members). */
static bool matches_expectation(const std::string& got, const std::vector<std::string>& got_paths,
                                YeptrisNode result_node, YeptrisNode paths_node) {
    if (!json_text_equal(got, dump_node(result_node))) {
        return false;
    }
    if (paths_node != nullptr) {
        std::vector<std::string> want_paths = node_texts(paths_node);
        if (got_paths != want_paths) {
            return false;
        }
    }
    return true;
}

static void run_compliance_suite(const std::string& path, ComplStats* stats) {
    const std::string text = read_file(path);
    ASSERT_FALSE(text.empty()) << path;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument corpus = yeptris_parse_json(text.data(), text.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK) << path;
    ASSERT_NE(corpus, nullptr) << path;
    YeptrisNode root = yeptris_document_root(corpus, 0);
    YeptrisNode tests = member(root, "tests");
    ASSERT_NE(tests, nullptr) << path;
    size_t nt = yeptris_node_seq_count(tests);
    for (size_t ti = 0; ti < nt; ti++) {
        YeptrisNode t = yeptris_node_seq_at(tests, ti);
        YeptrisNode sel_node = member(t, "selector");
        if (sel_node == nullptr) {
            continue;
        }
        std::string name = node_text(member(t, "name"));
        std::string sel = node_text(sel_node);
        bool invalid = member(t, "invalid_selector") != nullptr;
        stats->total++;
        SCOPED_TRACE(name + " :: " + sel);
        ExprGuard g;
        YeptrisStatus cst = compile_into(sel, g);
        if (invalid) {
            stats->invalid++;
            if (cst != YEPTRIS_OK && jsonpath_compile_error(cst)) {
                stats->passed++;
            } else {
                stats->failed++;
                ADD_FAILURE() << "invalid selector compiled with status " << (int)cst;
            }
            continue;
        }
        stats->valid++;
        if (cst != YEPTRIS_OK) {
            stats->failed++;
            ADD_FAILURE() << "valid selector failed to compile (" << (int)cst
                          << "): " << yeptris_last_error(nullptr, nullptr);
            continue;
        }
        YeptrisNode doc_node = member(t, "document");
        if (doc_node == nullptr) {
            stats->failed++;
            ADD_FAILURE() << "valid case without a document";
            continue;
        }
        std::string doc = dump_node(doc_node);
        TapeGuard tg;
        YeptrisStatus pst = yeptris_parse_json_tape(doc.data(), doc.size(), &tg.t);
        if (pst != YEPTRIS_OK) {
            stats->failed++;
            ADD_FAILURE() << "document did not parse: " << doc;
            continue;
        }
        ResGuard rt;
        YeptrisStatus tst = yeptris_tape_jsonpath_eval(&tg.t, g.e, &rt.r);
        if (tst != YEPTRIS_OK) {
            stats->failed++;
            ADD_FAILURE() << "tape evaluation failed: " << (int)tst << " "
                          << yeptris_last_error(nullptr, nullptr);
            continue;
        }
        DocGuard dg;
        dg.parse_json(doc);
        ResGuard rd;
        YeptrisStatus dst = yeptris_document_jsonpath_eval(dg.d, g.e, &rd.r);
        if (dst != YEPTRIS_OK) {
            stats->failed++;
            ADD_FAILURE() << "document evaluation failed: " << (int)dst;
            continue;
        }
        std::string tjson = result_json(rt.r);
        std::string djson = result_json(rd.r);
        std::vector<std::string> tpaths = result_paths(rt.r);
        std::vector<std::string> dpaths = result_paths(rd.r);
        if (tjson != djson) {
            stats->failed++;
            ADD_FAILURE() << "route JSON mismatch: tape " << tjson << " vs doc " << djson;
            continue;
        }
        if (tpaths != dpaths) {
            stats->failed++;
            ADD_FAILURE() << "route path mismatch: tape " << tpaths[0] << " vs doc " << dpaths[0];
            continue;
        }
        YeptrisNode resultn = member(t, "result");
        YeptrisNode resultsn = member(t, "results");
        bool ok = false;
        if (resultn != nullptr) {
            ok = matches_expectation(tjson, tpaths, resultn, member(t, "result_paths"));
            if (!ok) {
                std::string want = dump_node(resultn);
                std::vector<std::string> wpaths = node_texts(member(t, "result_paths"));
                if (!json_text_equal(tjson, want)) {
                    ADD_FAILURE() << "got " << tjson << ", want " << want;
                } else {
                    std::string gotp, wantp;
                    for (size_t i = 0; i < wpaths.size(); i++) {
                        gotp += (i ? "," : "") + (i < tpaths.size() ? tpaths[i] : "?");
                        wantp += (i ? "," : "") + wpaths[i];
                    }
                    ADD_FAILURE() << "paths got [" << gotp << "] want [" << wantp << "]";
                }
            }
        } else if (resultsn != nullptr) {
            YeptrisNode rpaths = member(t, "results_paths");
            size_t nc = yeptris_node_seq_count(resultsn);
            for (size_t ci = 0; ci < nc && !ok; ci++) {
                YeptrisNode cand = yeptris_node_seq_at(resultsn, ci);
                YeptrisNode cand_paths = rpaths != nullptr && ci < yeptris_node_seq_count(rpaths)
                                             ? yeptris_node_seq_at(rpaths, ci)
                                             : nullptr;
                if (matches_expectation(tjson, tpaths, cand, cand_paths)) {
                    ok = true;
                }
            }
            if (!ok) {
                ADD_FAILURE() << "got " << tjson << ", matching none of " << nc
                              << " allowed result orders";
            }
        } else {
            ADD_FAILURE() << "valid case without result/results";
        }
        if (ok) {
            stats->passed++;
        } else {
            stats->failed++;
        }
    }
    yeptris_document_free(corpus);
}

/* Implementation-defined choices (RFC 9535 leaves these to the
 * implementation; no compliance row is skipped or adjudicated — all
 * 753 cases pass as published):
 *  - Object child order: wildcard/filter/descendant visit object
 *    members in document order. The suite's non-deterministic cases
 *    ("results"/"results_paths") accept every compliant ordering; this
 *    implementation's deterministic order is one of them.
 *  - Numbers outside the I-JSON interoperable range compare with the
 *    engine's own numeric equality/ordering (exact int64 where the
 *    value fits, double otherwise), as RFC 9535 §2.3.5.2.2 permits.
 *  - match()/search(): RFC 9485 I-Regexp patterns are validated and
 *    translated through the bounded regex kernel; a pattern over the
 *    kernel's 1024-byte program budget (or using the kernel's
 *    documented byte-wise literal / in-bracket property limits) is
 *    treated as non-conforming -> LogicalFalse, per RFC 9535 §2.4.6. */
TEST(JsonPath, ComplianceSuite) {
    const std::string dir = TEST_JSONPATH_CORPUS_DIR;
    if (dir.empty()) {
        GTEST_SKIP() << "corpus dir undefined";
    }
    const std::string path = dir + "/cts.json";
    if (read_file(path).empty()) {
        GTEST_SKIP() << "jsonpath-compliance-test-suite not fetched (" << dir << ")";
    }
    ComplStats stats;
    run_compliance_suite(path, &stats);
    EXPECT_EQ(stats.failed, 0) << stats.failed << " of " << stats.total << " failed";
    EXPECT_EQ(stats.total, 753);
    EXPECT_EQ(stats.valid, 483);
    EXPECT_EQ(stats.invalid, 270);
    EXPECT_EQ(stats.passed, 753);
}

// ---- single-pass behavior on a large projection --------------------------

TEST(JsonPath, LargeProjectionSinglePass) {
    std::string doc = "{\"items\":[";
    const int n = 20000;
    for (int i = 0; i < n; i++) {
        if (i != 0) {
            doc += ",";
        }
        doc += "{\"v\":" + std::to_string(i) + "}";
    }
    doc += "]}";
    ExprGuard g;
    ASSERT_EQ(compile_into("$.items[?@.v >= 10000].v", g), YEPTRIS_OK);
    // tape route
    {
        TapeGuard tp;
        ASSERT_EQ(yeptris_parse_json_tape(doc.data(), doc.size(), &tp.t), YEPTRIS_OK);
        ResGuard r;
        ASSERT_EQ(yeptris_tape_jsonpath_eval(&tp.t, g.e, &r.r), YEPTRIS_OK);
        ASSERT_EQ(yeptris_jsonpath_result_count(r.r), 10000u);
        YeptrisJsonPathValue v{};
        ASSERT_EQ(yeptris_jsonpath_value(r.r, yeptris_jsonpath_result_at(r.r, 0), &v), YEPTRIS_OK);
        EXPECT_EQ(v.i64, 10000);
        ASSERT_EQ(yeptris_jsonpath_value(r.r, yeptris_jsonpath_result_at(r.r, 9999), &v),
                  YEPTRIS_OK);
        EXPECT_EQ(v.i64, 19999);
    }
    // the lazy JSON document answers on its tape without materialization
    {
        DocGuard dg;
        dg.parse_json(doc);
        ResGuard r;
        ASSERT_EQ(yeptris_document_jsonpath_eval(dg.d, g.e, &r.r), YEPTRIS_OK);
        ASSERT_EQ(yeptris_jsonpath_result_count(r.r), 10000u);
        YeptrisJsonPathValue v{};
        ASSERT_EQ(yeptris_jsonpath_value(r.r, yeptris_jsonpath_result_at(r.r, 0), &v), YEPTRIS_OK);
        EXPECT_EQ(v.i64, 10000);
    }
    // a descendant sweep stays linear over the tape
    ExprGuard g2;
    ASSERT_EQ(compile_into("$..v", g2), YEPTRIS_OK);
    {
        TapeGuard tp;
        ASSERT_EQ(yeptris_parse_json_tape(doc.data(), doc.size(), &tp.t), YEPTRIS_OK);
        ResGuard r;
        ASSERT_EQ(yeptris_tape_jsonpath_eval(&tp.t, g2.e, &r.r), YEPTRIS_OK);
        ASSERT_EQ(yeptris_jsonpath_result_count(r.r), 20000u);
        YeptrisJsonPathValue v{};
        ASSERT_EQ(yeptris_jsonpath_value(r.r, yeptris_jsonpath_result_at(r.r, 19999), &v),
                  YEPTRIS_OK);
        EXPECT_EQ(v.i64, 19999);
    }
}

} // namespace
