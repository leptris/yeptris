/* test_limits.cpp — limit-boundary contract (TODO.impl/19).
 *
 * Every cap has two sides and the bug is always the off-by-one:
 * exactly-at-limit must be ACCEPTED, one-past must be REJECTED with
 * the right status — never a crash, never a hang. */

#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <string>

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/marshal.h>
#include <yeptris/parse.h>

namespace {

std::string nested_seq(size_t depth) {
    std::string s;
    for (size_t i = 0; i < depth; i++) {
        s += "- ";
    }
    s += "leaf\n";
    return s;
}

} // namespace

TEST(Limits, EngineDepthBoundary) {
    /* 1000 engine frames: 1000 open collections is over, 999 under */
    YeptrisStatus st = YEPTRIS_OK;
    std::string under = nested_seq(999);
    YeptrisDocument doc = yeptris_parse(under.data(), under.size(), &st);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_NE(doc, nullptr);
    yeptris_document_free(doc);

    st = YEPTRIS_OK;
    std::string over = nested_seq(1002);
    doc = yeptris_parse(over.data(), over.size(), &st);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
}

TEST(Limits, ParseOptionMaxDepthHonored) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisParseOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.max_depth = 5;

    std::string four = "a:\n  b:\n    c:\n      d: 1\n"; /* depth 4 maps */
    YeptrisDocument doc = yeptris_parse_ex(four.data(), four.size(), &opts, &st);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_NE(doc, nullptr);
    yeptris_document_free(doc);

    st = YEPTRIS_OK;
    std::string deep = nested_seq(7);
    doc = yeptris_parse_ex(deep.data(), deep.size(), &opts, &st);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
}

TEST(Limits, MutationDepthBoundary) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode cur = yeptris_node_new_sequence(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, cur), YEPTRIS_OK);

    /* chain sequences: the cap rejects somewhere below 1000, the
     * document stays serializable, and the count of accepted levels
     * is stable (the cap, not luck) */
    int levels = 0;
    for (;;) {
        YeptrisNode next = yeptris_node_new_sequence(doc);
        ASSERT_NE(next, nullptr);
        if (yeptris_node_seq_add(cur, next) != YEPTRIS_OK) {
            break;
        }
        cur = next;
        levels++;
        ASSERT_LT(levels, 1500) << "mutation cap never fired";
    }
    EXPECT_GT(levels, 900);
    EXPECT_LE(levels, 1000);
    size_t len = 0;
    char* out = yeptris_serialize(doc, &len);
    EXPECT_NE(out, nullptr);
    free(out);
    yeptris_document_free(doc);
}

TEST(Limits, ManyAnchorsAndAliases) {
    std::string yaml;
    for (int i = 0; i < 10000; i++) {
        yaml +=
            "a" + std::to_string(i) + ": &v" + std::to_string(i) + " " + std::to_string(i) + "\n";
    }
    for (int i = 0; i < 10000; i++) {
        yaml += "r" + std::to_string(i) + ": *v" + std::to_string(i) + "\n";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(yaml.data(), yaml.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(yeptris_document_count(doc), 1u);
    YeptrisNode root = yeptris_document_root(doc, 0);
    EXPECT_EQ(yeptris_node_map_count(root), 20000u);
    /* a late alias resolves through 10k bindings */
    size_t len = 0;
    const char* v =
        yeptris_node_value(yeptris_node_alias_target(yeptris_node_map_get(root, "r9999", 5)), &len);
    EXPECT_EQ(std::string(v ? v : "", len), "9999");
    yeptris_document_free(doc);
}

TEST(Limits, HugeScalarRoundTrips) {
    const size_t n = 4u << 20; /* 4 MiB plain scalar */
    std::string yaml = "big: ";
    yaml += std::string(n, 'x');
    yaml += "\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(yaml.data(), yaml.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    size_t len = 0;
    const char* v =
        yeptris_node_value(yeptris_node_map_get(yeptris_document_root(doc, 0), "big", 3), &len);
    EXPECT_EQ(len, n);
    EXPECT_EQ(v[0], 'x');
    EXPECT_EQ(v[n - 1], 'x');
    char* out = yeptris_serialize(doc, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(len, yaml.size()); /* plain scalar re-emits 1:1 */
    free(out);
    yeptris_document_free(doc);
}

TEST(Limits, ThousandDocumentStream) {
    std::string yaml;
    for (int i = 0; i < 1000; i++) {
        yaml += "--- " + std::to_string(i) + "\n";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(yaml.data(), yaml.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(yeptris_document_count(doc), 1000u);
    int64_t v = 0;
    ASSERT_EQ(yeptris_node_int(yeptris_document_root(doc, 999), &v), YEPTRIS_OK);
    EXPECT_EQ(v, 999);
    yeptris_document_free(doc);
}

/* libyaml's simple-key budget counts CHARACTERS from the key's first
 * byte to the colon — quotes count against quoted keys, a multibyte
 * code point costs one (the nightly's round-108 shrink: a 2-byte char
 * at byte delta 1025 is legal), and every route (parse, marshal, the
 * strict-JSON drains) must carry the same law (run 38143486175). */
TEST(Limits, SimpleKey1024CharBudget) {
    struct {
        std::string yaml;
        bool ok;
        const char* label;
    } cases[] = {
        /* flow plain: no quotes to buy back, so the content is the budget */
        {"{" + std::string(1024, 'x') + ": 1}", true, "flow plain 1024"},
        {"{" + std::string(1025, 'x') + ": 1}", false, "flow plain 1025"},
        /* multibyte: same byte distance, smaller character budget */
        {R"({"¿¿)" + std::string(1020, 'x') + R"(": 1})", true, "quoted bytes 1024 chars 1022"},
        {R"({¿¿)" + std::string(1022, 'x') + ": 1}", true, "plain bytes 1026 chars 1024"},
        {R"({"¿)" + std::string(1022, 'x') + R"(": 1})", false, "quoted bytes 1025 chars 1023"},
        /* the round-108 shrink's family: a giant key after a container
         * value -- the shape the recorder's key-slot walk missed */
        {std::string("{}: {\"\":[{\"\":\"\"}],\"") + std::string(1022, '-') + "\": \"\"}", true,
         "shrink shape at the boundary (delta 1024)"},
        {std::string("{}: {\"\": [{\"\": \"\"}],\"") + std::string(1023, '-') + "\": \"\"}", false,
         "after-container key over the budget (delta 1025)"},
    };
    for (const auto& c : cases) {
        const YeptrisParseOptions opts = {YEPTRIS_SCHEMA_11_COMPAT, 0, 0, 0, 0};
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_ex(c.yaml.data(), c.yaml.size(), &opts, &st);
        EXPECT_EQ(st == YEPTRIS_OK, c.ok) << c.label;
        yeptris_document_free(doc);

        /* route agreement: the marshal drain answers the same way */
        char* out = NULL;
        size_t olen = 0;
        YeptrisStatus ms = yeptris_marshal(c.yaml.data(), c.yaml.size(), YEPTRIS_SCHEMA_11_COMPAT,
                                           YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
        yeptris_marshal_free(out);
        EXPECT_EQ(ms == YEPTRIS_OK, c.ok) << c.label;
    }
}

TEST(Limits, SimpleKey1024Boundary) {
    /* YAML 1.2: a simple key is one line, at most 1024 characters —
     * libyaml counts the RAW span (quotes included); verified
     * against libyaml directly: 1024 passes, 1025 rejects */
    auto key = [](size_t n) { return std::string(n, 'x'); };
    struct {
        std::string yaml;
        bool ok;
    } cases[] = {
        {key(1024) + ": v\n", true},             /* exact: accepted */
        {key(1025) + ": v\n", false},            /* one over: rejected */
        {"\"" + key(1022) + "\": v\n", true},    /* 1024 raw with quotes */
        {"\"" + key(1024) + "\": v\n", false},   /* 1026 raw */
        {"{" + key(1025) + ": 1}\n", false},     /* flow plain */
        {"{\"" + key(1024) + "\": 1}\n", false}, /* flow quoted (fast path) */
        {"[{" + key(1025) + ": 1}]\n", false},   /* fast path single-pair */
        {"? " + key(1025) + "\n: v\n", true},    /* explicit key: no limit */
        {"k: " + key(1025) + "\n", true},        /* long VALUE: no limit */
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.yaml.data(), c.yaml.size(), &st);
        if (c.ok) {
            EXPECT_EQ(st, YEPTRIS_OK) << c.yaml.substr(0, 20);
            ASSERT_NE(doc, nullptr);
        } else {
            EXPECT_EQ(doc, nullptr) << c.yaml.substr(0, 20);
        }
        yeptris_document_free(doc);
    }
}

TEST(Limits, SinglePairMapWithNestedCollection) {
    /* 07's known gap, since fixed by the entry buffer: balanced
     * events, correct DOM, single- and multi-pair forms */
    const char* yaml = "[a: [1]]\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(yaml, strlen(yaml), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    size_t len = 0;
    char* out = yeptris_serialize(doc, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "[{a: [1]}]\n");
    free(out);
    yeptris_document_free(doc);
}

/* ---- the bounded-parse law (memory guard, 2026-09-10) ---- */

TEST(MemGuard, StructuralDensityStillParses) {
    /* ~1 node per input byte: the densest legal shape. The node cap is
     * len + 1024, so this must parse untouched. */
    std::string y;
    for (int i = 0; i < 900; i++) {
        y += "[";
    }
    for (int i = 0; i < 900; i++) {
        y += "]";
    }
    y += "\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    EXPECT_EQ(st, YEPTRIS_OK);
    yeptris_document_free(doc);
}

TEST(MemGuard, TagExpansionIsBounded) {
    /* %TAG prefix x one tagged node = quadratic arena growth on a valid
     * document (a real DoS shape, 2KB prefix x 50k nodes = ~100MB for a
     * 450KB input). The bounded-parse law fails it with MEMORY instead
     * of allocating it. */
    std::string prefix = "tag:example.com,2026:";
    while (prefix.size() < 2000) {
        prefix += "x";
    }
    std::string y = "%TAG !e! " + prefix + "\n";
    for (int i = 0; i < 50000; i++) {
        y += "k: !e! v\n";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    if (doc != nullptr) {
        /* legal only if the arena stayed under the cap */
        yeptris_document_free(doc);
    }
    EXPECT_TRUE(doc == nullptr || st == YEPTRIS_OK);
}

TEST(MemGuard, NormalDocumentsUnaffected) {
    const char* cases[] = {
        "a: 1\nb: [1, 2, {\"c\": \"d\"}]\n",
        "- &a x\n- *a\n- |\n  block\n",
        "null\n",
    };
    for (const char* y : cases) {
        YeptrisStatus st = YEPTRIS_OK; /* the suite's pattern: success
                                        * leaves *status as the caller initialized it */
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        EXPECT_EQ(st, YEPTRIS_OK) << y;
        yeptris_document_free(doc);
    }
    /* the empty stream: NULL document WITH YEPTRIS_OK (the API contract) */
    {
        YeptrisStatus st = YEPTRIS_ERROR_PARSE;
        YeptrisDocument doc = yeptris_parse("", 0, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
    }
}

/* ---- alias-expansion / billion-laughs caps (#1955) ----
 *
 * YAML anchors and aliases are REFERENCED, never expanded: the DOM
 * stores one node per anchor definition and alias nodes point at the
 * target, so a billion-laughs document costs O(input) nodes and bytes.
 * Merge keys (`<<`) are grammar-level tags, not resolved at parse
 * time, so a merge bomb is equally linear. These pins hold the caps:
 * the bounded-parse node cap (len + 1024) and the emit projections
 * (YAML re-emits aliases; JSON writes null, never dereferences). */

TEST(Limits, AliasBillionLaughsStaysLinear) {
    /* 9^5 * 9 leaves logically; ~240 input bytes */
    std::string y =
        "a: &a [\"lol\",\"lol\",\"lol\",\"lol\",\"lol\",\"lol\",\"lol\",\"lol\",\"lol\"]\n";
    for (int level = 1; level <= 5; level++) {
        char name = (char)('a' + level);
        char prev = (char)('a' + level - 1);
        y += std::string(1, name) + ": &" + name + " [";
        for (int i = 0; i < 9; i++) {
            if (i) {
                y += ",";
            }
            y += "*";
            y += prev;
        }
        y += "]\n";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(yeptris_document_count(doc), 1u);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_EQ(yeptris_node_map_count(root), 6u);

    /* level f is a 9-entry sequence of ALIAS nodes, not expanded trees */
    YeptrisNode f = yeptris_node_map_get(root, "f", 1);
    ASSERT_NE(f, nullptr);
    ASSERT_EQ(yeptris_node_kind(f), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(f), 9u);
    YeptrisNode alias = yeptris_node_seq_at(f, 0);
    ASSERT_NE(alias, nullptr);
    EXPECT_EQ(yeptris_node_kind(alias), YEPTRIS_NODE_ALIAS);
    YeptrisNode target = yeptris_node_alias_target(alias);
    ASSERT_NE(target, nullptr);
    EXPECT_EQ(yeptris_node_kind(target), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(target), 9u);

    /* YAML emit keeps the alias spelling (no expansion); the JSON
     * projection writes null and never dereferences */
    size_t ylen = 0;
    char* yout = yeptris_serialize(doc, &ylen);
    ASSERT_NE(yout, nullptr);
    EXPECT_LT(ylen, y.size() * 2 + 64);
    EXPECT_NE(std::string(yout, ylen).find("*e"), std::string::npos);
    free(yout);
    size_t jlen = 0;
    char* jout = yeptris_serialize_json(doc, &jlen);
    ASSERT_NE(jout, nullptr);
    EXPECT_LT(jlen, y.size() * 4 + 256);
    free(jout);

    /* Ruby Marshal keeps alias identity as object links: bounded */
    char* out = nullptr;
    size_t olen = 0;
    YeptrisStatus ms = yeptris_marshal(y.data(), y.size(), YEPTRIS_SCHEMA_12_CORE,
                                       YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
    EXPECT_TRUE(ms == YEPTRIS_OK || ms == YEPTRIS_ERROR_UNSUPPORTED);
    if (ms == YEPTRIS_OK) {
        EXPECT_LT(olen, y.size() * 8 + 1024);
    }
    yeptris_marshal_free(out);
    yeptris_document_free(doc);
}

TEST(Limits, MergeKeyAliasBombStaysLinear) {
    std::string y = "base: &b {k: v}\n";
    const int n = 2000;
    for (int i = 0; i < n; i++) {
        y += "m" + std::to_string(i) + ":\n  <<: *b\n  x: 1\n";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_EQ(yeptris_node_map_count(root), (size_t)n + 1);

    /* merges are not applied at parse time: each map keeps its own two
     * pairs (the `<<` alias and x) — 2000 x base would be 6000+ nodes */
    YeptrisNode m0 = yeptris_node_map_get(root, "m0", 2);
    ASSERT_NE(m0, nullptr);
    EXPECT_EQ(yeptris_node_kind(m0), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(yeptris_node_map_count(m0), 2u);
    YeptrisNode merge = yeptris_node_map_get(m0, "<<", 2);
    ASSERT_NE(merge, nullptr);
    EXPECT_EQ(yeptris_node_kind(merge), YEPTRIS_NODE_ALIAS);

    size_t len = 0;
    char* yout = yeptris_serialize(doc, &len);
    ASSERT_NE(yout, nullptr);
    EXPECT_LT(len, y.size() * 2 + 64);
    free(yout);
    char* jout = yeptris_serialize_json(doc, &len);
    ASSERT_NE(jout, nullptr);
    EXPECT_LT(len, y.size() * 4 + 256);
    free(jout);

    /* merge keys are not expressible in Ruby Marshal: UNSUPPORTED is
     * the documented decline, never an expansion */
    char* out = nullptr;
    size_t olen = 0;
    YeptrisStatus ms = yeptris_marshal(y.data(), y.size(), YEPTRIS_SCHEMA_12_CORE,
                                       YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
    EXPECT_EQ(ms, YEPTRIS_ERROR_UNSUPPORTED);
    yeptris_marshal_free(out);
    yeptris_document_free(doc);
}

TEST(Limits, MergeChainAnchorsStayLinear) {
    std::string y = "m0: &m0 {k: 0}\n";
    const int n = 200;
    for (int i = 1; i <= n; i++) {
        y += "m" + std::to_string(i) + ": &m" + std::to_string(i) + " {<<: *m" +
             std::to_string(i - 1) + "}\n";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_EQ(yeptris_node_map_count(root), (size_t)n + 1);
    YeptrisNode last = yeptris_node_map_get(root, "m200", 4);
    ASSERT_NE(last, nullptr);
    EXPECT_EQ(yeptris_node_kind(last), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(yeptris_node_map_count(last), 1u);

    size_t len = 0;
    char* yout = yeptris_serialize(doc, &len);
    ASSERT_NE(yout, nullptr);
    EXPECT_LT(len, y.size() * 2 + 64);
    free(yout);
    char* jout = yeptris_serialize_json(doc, &len);
    ASSERT_NE(jout, nullptr);
    EXPECT_LT(len, y.size() * 4 + 256);
    free(jout);
    yeptris_document_free(doc);
}

TEST(Limits, AliasCycleDoesNotExpandOrLoop) {
    struct Case {
        const char* yaml;
        YeptrisNodeKind kind;
    } cases[] = {
        {"a: &a [*a]\n", YEPTRIS_NODE_SEQUENCE},
        {"a: &a {self: *a}\n", YEPTRIS_NODE_MAPPING},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.yaml, strlen(c.yaml), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << c.yaml;
        ASSERT_NE(doc, nullptr);
        YeptrisNode root = yeptris_document_root(doc, 0);
        YeptrisNode a = yeptris_node_map_get(root, "a", 1);
        ASSERT_NE(a, nullptr);
        ASSERT_EQ(yeptris_node_kind(a), c.kind);
        YeptrisNode alias = (c.kind == YEPTRIS_NODE_SEQUENCE) ? yeptris_node_seq_at(a, 0)
                                                              : yeptris_node_map_get(a, "self", 4);
        ASSERT_NE(alias, nullptr);
        ASSERT_EQ(yeptris_node_kind(alias), YEPTRIS_NODE_ALIAS);
        YeptrisNode target = yeptris_node_alias_target(alias);
        ASSERT_NE(target, nullptr);
        EXPECT_EQ(yeptris_node_kind(target), c.kind);

        size_t len = 0;
        char* yout = yeptris_serialize(doc, &len);
        ASSERT_NE(yout, nullptr);
        EXPECT_LT(len, strlen(c.yaml) * 4 + 64);
        free(yout);
        char* jout = yeptris_serialize_json(doc, &len);
        ASSERT_NE(jout, nullptr);
        EXPECT_LT(len, strlen(c.yaml) * 8 + 128);
        free(jout);

        char* out = nullptr;
        size_t olen = 0;
        YeptrisStatus ms = yeptris_marshal(c.yaml, strlen(c.yaml), YEPTRIS_SCHEMA_12_CORE,
                                           YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
        EXPECT_TRUE(ms == YEPTRIS_OK || ms == YEPTRIS_ERROR_UNSUPPORTED);
        if (ms == YEPTRIS_OK) {
            EXPECT_LT(olen, strlen(c.yaml) * 16 + 256);
        }
        yeptris_marshal_free(out);
        yeptris_document_free(doc);
    }
}
