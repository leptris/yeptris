/* test_mutate.cpp — from-scratch construction (TODO.impl/11 phase 3).
 *
 * The contract: synthesized documents behave exactly like parsed ones
 * (queries, typing, serialization), links reject double-parents,
 * duplicates, cross-document misuse, and depth overflow, and teardown
 * is clean (ASAN). */

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/values.h>

#include "encoding/encoding.h" /* yep_printable_validate (#1888's SSOT pin) */
#include "scan/scan.h"         /* yep_scan_prop_end (#1888's SSOT pin) */

namespace {

std::string ser(YeptrisDocument doc) {
    size_t len = 0;
    char* out = yeptris_serialize(doc, &len);
    EXPECT_NE(out, nullptr);
    std::string s(out ? out : "", len);
    free(out);
    return s;
}

std::string ser_json(YeptrisDocument doc) {
    size_t len = 0;
    char* out = yeptris_serialize_json(doc, &len);
    EXPECT_NE(out, nullptr);
    std::string s(out ? out : "", len);
    free(out);
    return s;
}

} // namespace

TEST(Mutate, BuildMapSerializeRoundtrip) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_NE(root, nullptr);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);

    YeptrisNode name = yeptris_node_new_scalar(doc, "yeptris", 7, YEPTRIS_STYLE_PLAIN);
    YeptrisNode ver = yeptris_node_new_scalar(doc, "1.0", 3, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add(root, "name", 4, name), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_map_add(root, "version", 7, ver), YEPTRIS_OK);

    /* queries work unchanged */
    EXPECT_EQ(yeptris_document_count(doc), 1u);
    YeptrisNode got = yeptris_node_map_get(root, "name", 4);
    ASSERT_NE(got, nullptr);
    size_t len = 0;
    const char* v = yeptris_node_value(got, &len);
    EXPECT_EQ(std::string(v ? v : "", len), "yeptris");

    /* serialize -> parse -> same structure (the emitter round-trip) */
    std::string yaml = ser(doc);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(yaml.data(), yaml.size(), &st);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    YeptrisNode r2 = yeptris_document_root(back, 0);
    YeptrisNode n2 = yeptris_node_map_get(r2, "name", 4);
    ASSERT_NE(n2, nullptr);
    v = yeptris_node_value(n2, &len);
    EXPECT_EQ(std::string(v ? v : "", len), "yeptris");
    yeptris_document_free(back);
    yeptris_document_free(doc);
}

TEST(Mutate, NestedTreeAndTypingSSOT) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);

    YeptrisNode list = yeptris_node_new_sequence(doc);
    ASSERT_EQ(yeptris_node_map_add(root, "list", 4, list), YEPTRIS_OK);
    YeptrisNode one = yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_seq_add(list, one), YEPTRIS_OK);
    /* quoted "2" stays a string: the resolver is the typing SSOT */
    YeptrisNode two = yeptris_node_new_scalar(doc, "2", 1, YEPTRIS_STYLE_DOUBLE_QUOTED);
    ASSERT_EQ(yeptris_node_seq_add(list, two), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_seq_count(list), 2u);

    int64_t i = 0;
    EXPECT_EQ(yeptris_node_int(yeptris_node_seq_at(list, 0), &i), YEPTRIS_OK);
    EXPECT_EQ(i, 1);
    EXPECT_NE(yeptris_node_int(yeptris_node_seq_at(list, 1), &i), YEPTRIS_OK);
    size_t len = 0;
    const char* s = yeptris_node_value(yeptris_node_seq_at(list, 1), &len);
    EXPECT_EQ(std::string(s ? s : "", len), "2");

    double d = 0;
    YeptrisNode f = yeptris_node_new_scalar(doc, "2.5e3", 5, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add(root, "f", 1, f), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_float(f, &d), YEPTRIS_OK);
    EXPECT_DOUBLE_EQ(d, 2500.0);

    yeptris_document_free(doc);
}

TEST(Mutate, DuplicateKeyRejectedSetReplaces) {
    YeptrisDocument doc = yeptris_document_new();
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode a = yeptris_node_new_scalar(doc, "a", 1, YEPTRIS_STYLE_PLAIN);
    YeptrisNode b = yeptris_node_new_scalar(doc, "b", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add(root, "k", 1, a), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_map_add(root, "k", 1, b), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(yeptris_node_map_count(root), 1u);
    /* set replaces in place: count stable, position kept */
    YeptrisNode c = yeptris_node_new_scalar(doc, "c", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add(root, "z", 1, c), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_map_set(root, "k", 1, b), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_map_count(root), 2u);
    size_t len = 0;
    const char* v = yeptris_node_value(yeptris_node_map_get(root, "k", 1), &len);
    EXPECT_EQ(std::string(v ? v : "", len), "b");
    /* k is still pair 0 */
    YeptrisNode kk, kv;
    ASSERT_EQ(yeptris_node_map_at(root, 0, &kk, &kv), 0);
    v = yeptris_node_value(kv, &len);
    EXPECT_EQ(std::string(v ? v : "", len), "b");
    yeptris_document_free(doc);
}

TEST(Mutate, DeletesUnlinkSubtree) {
    YeptrisDocument doc = yeptris_document_new();
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode seq = yeptris_node_new_sequence(doc);
    ASSERT_EQ(yeptris_node_map_add(root, "arr", 3, seq), YEPTRIS_OK);
    for (int i = 0; i < 3; i++) {
        char buf[2] = {(char)('0' + i), 0};
        ASSERT_EQ(
            yeptris_node_seq_add(seq, yeptris_node_new_scalar(doc, buf, 1, YEPTRIS_STYLE_PLAIN)),
            YEPTRIS_OK);
    }
    ASSERT_EQ(yeptris_node_seq_del(seq, 1), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_seq_count(seq), 2u);
    size_t len = 0;
    const char* v = yeptris_node_value(yeptris_node_seq_at(seq, 1), &len);
    EXPECT_EQ(std::string(v ? v : "", len), "2");

    ASSERT_EQ(yeptris_node_map_del(root, "arr", 3), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_map_count(root), 0u);
    EXPECT_EQ(yeptris_node_map_get(root, "arr", 3), nullptr);
    /* double delete fails */
    EXPECT_NE(yeptris_node_map_del(root, "arr", 3), YEPTRIS_OK);
    yeptris_document_free(doc);
}

TEST(Mutate, RejectsDoubleAttachCrossDocAndRootReuse) {
    YeptrisDocument doc = yeptris_document_new();
    YeptrisDocument other = yeptris_document_new();
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode seq = yeptris_node_new_sequence(doc);
    ASSERT_EQ(yeptris_node_map_add(root, "s", 1, seq), YEPTRIS_OK);

    /* a node with a parent cannot take a second parent */
    YeptrisNode m = yeptris_node_new_mapping(doc);
    EXPECT_EQ(yeptris_node_seq_add(seq, m), YEPTRIS_OK);
    EXPECT_NE(yeptris_node_seq_add(seq, m), YEPTRIS_OK);

    /* cross-document links are invalid */
    YeptrisNode foreign = yeptris_node_new_scalar(other, "x", 1, YEPTRIS_STYLE_PLAIN);
    EXPECT_EQ(yeptris_node_seq_add(seq, foreign), YEPTRIS_ERROR_ARG);

    /* the root is attached: cannot re-root it */
    EXPECT_NE(yeptris_document_set_root(doc, root), YEPTRIS_OK);

    yeptris_document_free(doc);
    yeptris_document_free(other);
}

TEST(Mutate, DepthCapIsEnforced) {
    YeptrisDocument doc = yeptris_document_new();
    YeptrisNode root = yeptris_node_new_sequence(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    /* chain sequences until the cap rejects: never a crash */
    YeptrisNode cur = root;
    int levels = 0;
    for (;;) {
        YeptrisNode next = yeptris_node_new_sequence(doc);
        ASSERT_NE(next, nullptr);
        if (yeptris_node_seq_add(cur, next) != YEPTRIS_OK) {
            break;
        }
        cur = next;
        levels++;
        ASSERT_LT(levels, 2000) << "depth cap never fired";
    }
    EXPECT_GT(levels, 900);
    /* the document still serializes (bounded recursion) */
    EXPECT_FALSE(ser(doc).empty());
    yeptris_document_free(doc);
}

TEST(Mutate, JsonOutputOfBuiltTree) {
    YeptrisDocument doc = yeptris_document_new();
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode inner = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_node_map_add(root, "inner", 5, inner), YEPTRIS_OK);
    YeptrisNode n = yeptris_node_new_scalar(doc, "42", 2, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add(inner, "n", 1, n), YEPTRIS_OK);
    YeptrisNode q = yeptris_node_new_scalar(doc, "07", 2, YEPTRIS_STYLE_DOUBLE_QUOTED);
    ASSERT_EQ(yeptris_node_map_add(inner, "q", 1, q), YEPTRIS_OK);
    /* the public JSON serializer keeps its spaced single-line form;
     * compact output is the json-c compat entry's contract (JsonCBuild) */
    std::string j = ser_json(doc);
    EXPECT_EQ(j, "{\"inner\": {\"n\": 42, \"q\": \"07\"}}\n");
    yeptris_document_free(doc);
}

TEST(Mutate, EmptyScalarsAndEmptyKeys) {
    YeptrisDocument doc = yeptris_document_new();
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode empty = yeptris_node_new_scalar(doc, nullptr, 0, YEPTRIS_STYLE_PLAIN);
    ASSERT_NE(empty, nullptr);
    ASSERT_EQ(yeptris_node_map_add(root, "", 0, empty), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_map_count(root), 1u);
    EXPECT_NE(yeptris_node_map_get(root, "", 0), nullptr);
    /* an empty plain scalar resolves null, like at parse */
    int b = 1;
    EXPECT_NE(yeptris_node_bool(empty, &b), YEPTRIS_OK);
    yeptris_document_free(doc);
}

/* ---- bulk build ------------------------------------------------------- */

namespace {

struct Entry {
    uint8_t op;
    uint8_t style;
    uint32_t off;
    uint32_t len;
};

std::string build_dump(const std::vector<Entry>& entries, const std::string& blob,
                       YeptrisStatus* st) {
    std::vector<YeptrisBuildEntry> flat;
    flat.reserve(entries.size());
    for (const Entry& e : entries) {
        flat.push_back({e.op, e.style, 0, e.off, e.len});
    }
    YeptrisDocument doc = yeptris_document_new();
    *st = yeptris_document_build(doc, flat.data(), flat.size(), blob.data(), blob.size());
    if (*st != YEPTRIS_OK) {
        yeptris_document_free(doc);
        return "";
    }
    size_t len = 0;
    char* out = yeptris_serialize(doc, &len);
    std::string text(out ? out : "", out ? len : 0);
    free(out);
    yeptris_document_free(doc);
    return text;
}

} // namespace

/* #300: a TAG entry applies the blob's tag bytes to the
 * last-placed node — the nil mapping key's Psych form `! ''`. */
TEST(BulkBuild, TagAppliesToLastPlacedNode) {
    /* {! '': nilkey} — scalar '' single-quoted, tag "!", value */
    std::vector<Entry> es = {
        {3, 0, 0, 0}, // MAP
        {1, 2, 0, 0}, // '' (empty, single-quoted)
        {5, 0, 0, 1}, // TAG "!"
        {1, 1, 1, 6}, // nilkey
        {4, 0, 0, 0}, // END
    };
    std::string blob = std::string("!") + "nilkey";
    YeptrisStatus st = YEPTRIS_OK;
    std::string out = build_dump(es, blob, &st);
    ASSERT_EQ(st, YEPTRIS_OK) << "tag build failed";
    EXPECT_EQ(out, "! '': nilkey\n");

    /* TAG before anything placed is a parse error */
    std::vector<Entry> bad = {{5, 0, 0, 1}};
    std::string out2 = build_dump(bad, "!", &st);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    (void)out2;
}

TEST(BulkBuild, NestedDocument) {
    /* {a: [1, 2], b: {c: x}} in document order:
     * MAP, k=a, SEQ, 1, 2, END, k=b, MAP, k=c, x, END, END */
    std::vector<Entry> es = {
        {3, 0, 0, 0},  // MAP
        {1, 1, 0, 1},  // a
        {2, 0, 0, 0},  // SEQ
        {1, 1, 2, 1},  // 1
        {1, 1, 4, 1},  // 2
        {4, 0, 0, 0},  // END seq
        {1, 1, 6, 1},  // b
        {3, 0, 0, 0},  // MAP
        {1, 1, 8, 1},  // c
        {1, 1, 10, 1}, // x
        {4, 0, 0, 0},  // END inner map
        {4, 0, 0, 0},  // END root
    };
    std::string blob = "a12bcx";
    /* offsets above: a=0,1=2,2=4,b=6,c=8,x=10 */
    blob = "a\x001\x002\x00b\x00c\x00x\x00"; /* not used; simple offsets below */
    blob = "a12bcx";
    es[1] = {1, 1, 0, 1}; /* a */
    es[3] = {1, 1, 1, 1}; /* 1 */
    es[4] = {1, 1, 2, 1}; /* 2 */
    es[6] = {1, 1, 3, 1}; /* b */
    es[8] = {1, 1, 4, 1}; /* c */
    es[9] = {1, 1, 5, 1}; /* x */
    YeptrisStatus st = YEPTRIS_OK;
    std::string out = build_dump(es, blob, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(out, "a:\n- 1\n- 2\nb:\n  c: x\n");
}

TEST(BulkBuild, ScalarRoot) {
    std::vector<Entry> es = {{1, 1, 0, 5}};
    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(build_dump(es, "hello", &st), "hello\n");
    ASSERT_EQ(st, YEPTRIS_OK);
}

/* #168: a closed scalar root admits EXACTLY ONE trailing TAG —
 * psych's binary root is `--- !binary |-` (the dump side); a second
 * tag or any further op still rejects ("the document ended"). */
TEST(BulkBuild, RootScalarTrailingTag) {
    /* SCALAR(lit,"YbBimGM=") + TAG("!binary") at offset 8 */
    std::vector<Entry> es = {{1, 4, 0, 8}, {5, 0, 8, 7}};
    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(build_dump(es, "YbBimGM=!binary", &st), "!binary |-\n  YbBimGM=\n");
    ASSERT_EQ(st, YEPTRIS_OK);
}

TEST(BulkBuild, RootScalarSecondTagRejected) {
    std::vector<Entry> es = {{1, 4, 0, 8}, {5, 0, 8, 7}, {5, 0, 15, 3}};
    YeptrisStatus st = YEPTRIS_OK;
    build_dump(es, "YbBimGM=!binaryfoo", &st);
    ASSERT_EQ(st, YEPTRIS_ERROR_PARSE);
}

TEST(BulkBuild, RootScalarOpAfterTagRejected) {
    std::vector<Entry> es = {{1, 4, 0, 8}, {5, 0, 8, 7}, {1, 1, 15, 1}};
    YeptrisStatus st = YEPTRIS_OK;
    build_dump(es, "YbBimGM=!binaryz", &st);
    ASSERT_EQ(st, YEPTRIS_ERROR_PARSE);
}

/* #168: the compat schema resolves psych's LOCAL !binary shorthand
 * to the core BINARY tag id (stdlib to_ruby accepts both spellings);
 * core12 keeps it CUSTOM (a local tag is a local tag). */
TEST(ValueStream, BinaryShorthandCompat) {
    const char* y = "--- !binary |-\n  YbBimGM=\n";
    YeptrisValue* vals = NULL;
    size_t n = 0;
    char* arena = NULL;
    size_t alen = 0;
    ASSERT_EQ(yeptris_value_drain(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, &vals, &n, &arena, &alen),
              YEPTRIS_OK);
    ASSERT_GE(n, 2u);
    EXPECT_EQ(vals[n - 1].kind, YEP_V_STR);
    EXPECT_EQ(vals[n - 1].tag_id, 8u); /* YEPTRIS_TAG_BINARY */
    yeptris_value_free(vals, arena);
}

TEST(ValueStream, BinaryShorthandCoreStaysCustom) {
    const char* y = "--- !binary |-\n  YbBimGM=\n";
    YeptrisValue* vals = NULL;
    size_t n = 0;
    char* arena = NULL;
    size_t alen = 0;
    ASSERT_EQ(yeptris_value_drain(y, strlen(y), YEPTRIS_SCHEMA_12_CORE, &vals, &n, &arena, &alen),
              YEPTRIS_OK);
    ASSERT_GE(n, 2u);
    EXPECT_EQ(vals[n - 1].tag_id, 11u); /* CUSTOM: not a core-schema tag */
    yeptris_value_free(vals, arena);
}

TEST(BulkBuild, QuotedStyle) {
    std::vector<Entry> es = {{1, 3, 0, 3}}; /* double-quoted "yes" */
    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(build_dump(es, "yes", &st), "\"yes\"\n");
    ASSERT_EQ(st, YEPTRIS_OK);
}

TEST(BulkBuild, ImbalanceRejected) {
    YeptrisStatus st = YEPTRIS_OK;
    /* END with nothing open */
    EXPECT_EQ(build_dump({{4, 0, 0, 0}}, "", &st), "");
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    /* entries after the root closed */
    st = YEPTRIS_OK;
    EXPECT_EQ(build_dump({{1, 1, 0, 1}, {1, 1, 1, 1}}, "ab", &st), "");
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    /* an unclosed container */
    st = YEPTRIS_OK;
    EXPECT_EQ(build_dump({{2, 0, 0, 0}}, "", &st), "");
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    /* a key without its value */
    st = YEPTRIS_OK;
    EXPECT_EQ(build_dump({{3, 0, 0, 0}, {1, 1, 0, 1}, {4, 0, 0, 0}}, "k", &st), "");
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    /* duplicate keys: kept like the parser keeps them (both pairs
     * serialize; map_get stays first-wins) — the check-free pairing
     * exists because map_add's linear dup scan was O(n^2) on wide
     * maps */
    st = YEPTRIS_OK;
    EXPECT_EQ(
        build_dump(
            {{3, 0, 0, 0}, {1, 1, 0, 1}, {1, 1, 1, 1}, {1, 1, 0, 1}, {1, 1, 1, 1}, {4, 0, 0, 0}},
            "k12", &st),
        "k: 1\nk: 1\n");
    EXPECT_EQ(st, YEPTRIS_OK);
    /* out-of-range slice */
    st = YEPTRIS_OK;
    EXPECT_EQ(build_dump({{1, 1, 2, 5}}, "ab", &st), "");
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    /* unknown op */
    st = YEPTRIS_OK;
    EXPECT_EQ(build_dump({{9, 0, 0, 0}}, "", &st), "");
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
}

TEST(BulkBuild, EmptyContainersAndDeepNesting) {
    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(build_dump({{2, 0, 0, 0}, {4, 0, 0, 0}}, "", &st), "[]\n");
    ASSERT_EQ(st, YEPTRIS_OK);
    st = YEPTRIS_OK;
    EXPECT_EQ(build_dump({{3, 0, 0, 0}, {4, 0, 0, 0}}, "", &st), "{}\n");
    ASSERT_EQ(st, YEPTRIS_OK);

    /* depth: 999 nested sequences must build, 1001 must reject */
    std::vector<Entry> deep;
    for (int i = 0; i < 999; i++) {
        deep.push_back({2, 0, 0, 0});
    }
    deep.push_back({1, 1, 0, 1});
    for (int i = 0; i < 999; i++) {
        deep.push_back({4, 0, 0, 0});
    }
    st = YEPTRIS_OK;
    std::string out = build_dump(deep, "x", &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    EXPECT_NE(out.find("x"), std::string::npos);

    std::vector<Entry> over;
    for (int i = 0; i < 1001; i++) {
        over.push_back({2, 0, 0, 0});
    }
    st = YEPTRIS_OK;
    build_dump(over, "", &st);
    EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
}

TEST(ValueStream, TypedDrainMatchesNodeAccessors) {
    /* the value stream and the DOM typed accessors must agree —
     * they ride the same number kernels */
    const char* y = "i: 42\nf: 1.5\nb: on\nn: ~\ns: text\nhex: 0x1F\noct: 010\n"
                    "sex: 190:20:30\nneg: -7\nbig: 9223372036854775807\nz: &a x\nr: *a\n";
    YeptrisValue* vals = NULL;
    size_t n = 0;
    char* arena = NULL;
    size_t alen = 0;
    ASSERT_EQ(yeptris_value_drain(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, &vals, &n, &arena, &alen),
              YEPTRIS_OK);
    /* collect by key text */
    std::map<std::string, const YeptrisValue*> by;
    const YeptrisValue* key = nullptr;
    for (size_t i = 0; i < n; i++) {
        const YeptrisValue* v = &vals[i];
        if (v->is_key) {
            key = v;
        } else if (key != nullptr && v->kind != YEP_V_CLOSE && v->kind != YEP_V_ANCHOR &&
                   v->kind != YEP_V_MAP_OPEN) {
            by[std::string(arena + key->off, key->len)] = v;
            key = nullptr;
        }
    }
    EXPECT_EQ(by["i"]->kind, YEP_V_INT);
    EXPECT_EQ((int64_t)by["i"]->p, 42);
    EXPECT_EQ(by["f"]->kind, YEP_V_FLOAT);
    double fd = 0.0;
    memcpy(&fd, &by["f"]->p, sizeof(fd));
    EXPECT_DOUBLE_EQ(fd, 1.5);
    EXPECT_EQ(by["b"]->kind, YEP_V_BOOL);
    EXPECT_EQ(by["b"]->b, 1);
    EXPECT_EQ(by["n"]->kind, YEP_V_NULL);
    EXPECT_EQ(by["s"]->kind, YEP_V_STR);
    EXPECT_EQ(std::string(arena + by["s"]->off, by["s"]->len), "text");
    EXPECT_EQ((int64_t)by["hex"]->p, 31);
    EXPECT_EQ((int64_t)by["oct"]->p, 8);
    EXPECT_EQ((int64_t)by["sex"]->p, 685230);
    EXPECT_EQ((int64_t)by["neg"]->p, -7);
    EXPECT_EQ((int64_t)by["big"]->p, INT64_MAX);
    /* quirk layer: raw text always present */
    EXPECT_EQ(std::string(arena + by["b"]->off, by["b"]->len), "on");
    /* anchor + alias identity */
    EXPECT_EQ(by["z"]->kind, YEP_V_STR);
    yeptris_value_free(vals, arena);
}

TEST(ValueStream, ColumnarDrainMatchesRecords) {
    /* the columnar projection is byte-faithful to the record stream:
     * same kinds, same payloads, same arena — column i == record i */
    const char* y = "i: 42\nf: 1.5\nb: on\nn: ~\ns: text\nseq:\n  - 1\n  - two\nz: &a x\n"
                    "r: *a\n";
    YeptrisValue* vals = NULL;
    size_t n = 0;
    char* arena = NULL;
    size_t alen = 0;
    ASSERT_EQ(yeptris_value_drain(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, &vals, &n, &arena, &alen),
              YEPTRIS_OK);
    YeptrisValueColumns cols;
    ASSERT_EQ(yeptris_value_drain_columns(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, &cols),
              YEPTRIS_OK);
    ASSERT_EQ(cols.count, n);
    ASSERT_EQ(cols.arena_len, alen);
    EXPECT_TRUE(memcmp(cols.arena, arena, alen) == 0);
    for (size_t i = 0; i < n; i++) {
        EXPECT_EQ(cols.kinds[i], vals[i].kind) << i;
        EXPECT_EQ(cols.tags[i], vals[i].tag_id) << i;
        EXPECT_EQ(cols.is_keys[i], vals[i].is_key) << i;
        EXPECT_EQ(cols.bools[i], vals[i].b) << i;
        EXPECT_EQ(cols.offs[i], vals[i].off) << i;
        EXPECT_EQ(cols.lens[i], vals[i].len) << i;
        EXPECT_EQ((uint64_t)cols.payloads[i], vals[i].p) << i;
    }
    yeptris_value_free(vals, arena);
    yeptris_value_free_columns(&cols);

    /* empty stream: zero entries, free-safe */
    YeptrisValueColumns e;
    ASSERT_EQ(yeptris_value_drain_columns("", 0, YEPTRIS_SCHEMA_11_COMPAT, &e), YEPTRIS_OK);
    EXPECT_EQ(e.count, 0u);
    yeptris_value_free_columns(&e);
}

TEST(ValueStream, CollectionTagTextRidesTheOpens) {
    /* py#166: an explicitly-tagged collection carries its tag TEXT on
     * the open's off/len (an arena slice) in the struct drain — the
     * py loader constructs !!set as a Python set and !!omap as pairs
     * from the drained stream alone. Untagged containers keep off/len
     * 0, so the hot path pays no arena write. */
    const char* set_doc = "!!set {a, b}\n";
    YeptrisValue* vals = NULL;
    size_t n = 0;
    char* arena = NULL;
    size_t alen = 0;
    ASSERT_EQ(yeptris_value_drain(set_doc, strlen(set_doc), YEPTRIS_SCHEMA_11_COMPAT, &vals, &n,
                                  &arena, &alen),
              YEPTRIS_OK);
    ASSERT_GE(n, 2u);
    ASSERT_EQ(vals[1].kind, YEP_V_MAP_OPEN);
    ASSERT_EQ(vals[1].len, strlen("tag:yaml.org,2002:set"));
    EXPECT_EQ(memcmp(arena + vals[1].off, "tag:yaml.org,2002:set", vals[1].len), 0);
    yeptris_value_free(vals, arena);

    /* the omap tag rides the SEQ_OPEN; the inner single-pair maps and
     * the outer map stay untagged (block form, under a key) */
    const char* omap_doc = "k: !!omap\n  - p: 1\n";
    vals = NULL;
    arena = NULL;
    ASSERT_EQ(yeptris_value_drain(omap_doc, strlen(omap_doc), YEPTRIS_SCHEMA_11_COMPAT, &vals, &n,
                                  &arena, &alen),
              YEPTRIS_OK);
    int seq_opens = 0;
    for (size_t i = 0; i < n; i++) {
        if (vals[i].kind == YEP_V_SEQ_OPEN) {
            seq_opens++;
            ASSERT_EQ(vals[i].len, strlen("tag:yaml.org,2002:omap"));
            EXPECT_EQ(memcmp(arena + vals[i].off, "tag:yaml.org,2002:omap", vals[i].len), 0);
        } else if (vals[i].kind == YEP_V_MAP_OPEN) {
            EXPECT_EQ(vals[i].len, 0u) << i;
        }
    }
    EXPECT_EQ(seq_opens, 1);
    yeptris_value_free(vals, arena);

    /* untagged containers keep the zeros — including a flow span big
     * enough to route past the fused kernel */
    std::string wide = "s: [";
    for (int i = 0; i < 12; i++) {
        wide += "word, ";
    }
    wide += "end]\n";
    vals = NULL;
    arena = NULL;
    ASSERT_EQ(yeptris_value_drain(wide.data(), wide.size(), YEPTRIS_SCHEMA_11_COMPAT, &vals, &n,
                                  &arena, &alen),
              YEPTRIS_OK);
    for (size_t i = 0; i < n; i++) {
        if (vals[i].kind == YEP_V_SEQ_OPEN || vals[i].kind == YEP_V_MAP_OPEN) {
            EXPECT_EQ(vals[i].off, 0u) << i;
            EXPECT_EQ(vals[i].len, 0u) << i;
        }
    }
    yeptris_value_free(vals, arena);
}

TEST(ValueStream, ColumnarTagTextMatchesRecords) {
    /* the columnar projection keeps the opens' tag spans faithful to
     * the record stream (column i == record i, spans included) */
    const char* y = "!!set {a, b}\n";
    YeptrisValue* vals = NULL;
    size_t n = 0;
    char* arena = NULL;
    size_t alen = 0;
    ASSERT_EQ(yeptris_value_drain(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, &vals, &n, &arena, &alen),
              YEPTRIS_OK);
    YeptrisValueColumns cols;
    ASSERT_EQ(yeptris_value_drain_columns(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, &cols),
              YEPTRIS_OK);
    ASSERT_EQ(cols.count, n);
    ASSERT_EQ(cols.arena_len, alen);
    EXPECT_TRUE(memcmp(cols.arena, arena, alen) == 0);
    for (size_t i = 0; i < n; i++) {
        EXPECT_EQ(cols.offs[i], vals[i].off) << i;
        EXPECT_EQ(cols.lens[i], vals[i].len) << i;
        if (vals[i].kind == YEP_V_MAP_OPEN) {
            ASSERT_EQ(cols.lens[i], strlen("tag:yaml.org,2002:set"));
            EXPECT_EQ(memcmp(cols.arena + cols.offs[i], "tag:yaml.org,2002:set", cols.lens[i]), 0);
        }
    }
    yeptris_value_free(vals, arena);
    yeptris_value_free_columns(&cols);
}

TEST(Mutate, AnchorGrowthKeepsTheMutationTables) {
    /* audit 2026-10-31: dom_anchor_set's growth path freed mut_att /
     * mut_depth - tables it does NOT own (dom_mut_grow allocates,
     * copies and frees them together with the cap that tracks their
     * size). Harmless today only because the mutation tables cannot
     * exist during a parse - the frees were no-ops - but the
     * ownership must not rely on that accident. 65+ anchors force
     * the growth; a mutation entry then exercises the tables; the
     * ASan build pins the whole path. */
    std::string y;
    for (int i = 0; i < 70; i++) {
        y += "- &a" + std::to_string(i) + " v" + std::to_string(i) + "\n";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_seq_count(root), 70u);
    /* a mutation entry exercises the mut tables past the growth */
    YeptrisNode extra = yeptris_node_new_scalar(doc, "x", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_NE(extra, nullptr);
    EXPECT_EQ(yeptris_node_seq_add(root, extra), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_seq_count(root), 71u);
    yeptris_document_free(doc);
}

/* ---- #1882: the builder refuses ill-formed UTF-8 at the boundary --------- */

namespace {

/* Bytes from code-point-free hex, so no escape sequence can swallow the
 * byte that follows it. */
std::string bytes(std::initializer_list<int> xs) {
    std::string s;
    for (int x : xs) {
        s += (char)(unsigned char)x;
    }
    return s;
}

/* Every ill-formed class of the validator's DFA, with the range edges of
 * each. Each entry is the content handed to the builder — the ill-formed
 * sequence sits INSIDE printable ASCII so the rejection cannot be a
 * head-or-tail accident. */
const struct {
    const char* name;
    std::string v;
} kIllFormed[] = {
    {"overlong 2-byte (C0 80)", bytes({0x61, 0xC0, 0x80, 0x62})},
    {"overlong 2-byte (C1 BF)", bytes({0x61, 0xC1, 0xBF, 0x62})},
    {"overlong 3-byte (E0 80 80)", bytes({0x61, 0xE0, 0x80, 0x80, 0x62})},
    {"overlong 3-byte (E0 9F BF)", bytes({0x61, 0xE0, 0x9F, 0xBF, 0x62})},
    {"overlong 4-byte (F0 80 80 80)", bytes({0x61, 0xF0, 0x80, 0x80, 0x80, 0x62})},
    {"overlong 4-byte (F0 8F BF BF)", bytes({0x61, 0xF0, 0x8F, 0xBF, 0xBF, 0x62})},
    {"lone continuation (80)", bytes({0x61, 0x80, 0x62})},
    {"lone continuation (BF)", bytes({0x61, 0xBF, 0x62})},
    {"truncated 2-byte at the tail", bytes({0x61, 0xC2})},
    {"truncated 3-byte at the tail", bytes({0x61, 0xE2, 0x82})},
    {"truncated 4-byte at the tail", bytes({0x61, 0xF0, 0x9F, 0x98})},
    {"a continuation where ASCII sits", bytes({0x61, 0xE2, 0x28, 0xA1, 0x62})},
    {"a surrogate (ED A0 80 = U+D800)", bytes({0x61, 0xED, 0xA0, 0x80, 0x62})},
    {"a surrogate (ED AF BF = U+DBFF)", bytes({0x61, 0xED, 0xAF, 0xBF, 0x62})},
    {"a surrogate (ED B0 80 = U+DC00)", bytes({0x61, 0xED, 0xB0, 0x80, 0x62})},
    {"a surrogate (ED BF BF = U+DFFF)", bytes({0x61, 0xED, 0xBF, 0xBF, 0x62})},
    {"above U+10FFFF (F4 90 80 80)", bytes({0x61, 0xF4, 0x90, 0x80, 0x80, 0x62})},
    {"above U+10FFFF (F5 80 80 80)", bytes({0x61, 0xF5, 0x80, 0x80, 0x80, 0x62})},
    {"above U+10FFFF (F7 BF BF BF)", bytes({0x61, 0xF7, 0xBF, 0xBF, 0xBF, 0x62})},
    {"a raw FE", bytes({0x61, 0xFE, 0x62})},
    {"a raw FF", bytes({0x61, 0xFF, 0x62})},
    {"a lead byte FE at the head", bytes({0xFE, 0x62})},
    {"a lead byte FF at the tail", bytes({0x61, 0xFF})},
};

/* The valid neighbours: well-formed, so the builder must ACCEPT them —
 * including the code points OUTSIDE c-printable (DEL, the C0/C1 controls,
 * the noncharacters), which are the emitter's to escape (#1877), and NEL
 * and a mid-content BOM, which the emitter has stable spellings for. */
const struct {
    const char* name;
    std::string v;
} kWellFormed[] = {
    {"ASCII", bytes({0x61, 0x62})},
    {"an astral code point (U+1F600)", bytes({0x61, 0xF0, 0x9F, 0x98, 0x80, 0x62})},
    {"a 4-byte emoji (U+1F389)", bytes({0xF0, 0x9F, 0x8E, 0x89})},
    {"NEL (U+0085)", bytes({0x61, 0xC2, 0x85, 0x62})},
    {"a BOM inside content", bytes({0x61, 0xEF, 0xBB, 0xBF, 0x62})},
    {"NBSP (U+00A0)", bytes({0x61, 0xC2, 0xA0, 0x62})},
    {"the 2-byte maximum (U+07FF)", bytes({0xDF, 0xBF})},
    {"the 3-byte minimum (U+0800)", bytes({0xE0, 0xA0, 0x80})},
    {"U+FFFD", bytes({0xEF, 0xBF, 0xBD})},
    {"the maximum code point (U+10FFFF)", bytes({0xF4, 0x8F, 0xBF, 0xBF})},
    {"DEL (well-formed, not c-printable)", bytes({0x61, 0x7F, 0x62})},
    {"a C0 control (well-formed, not c-printable)", bytes({0x61, 0x01, 0x62})},
    {"a C1 control (well-formed, not c-printable)", bytes({0x61, 0xC2, 0x81, 0x62})},
    {"a noncharacter (U+FFFE)", bytes({0xEF, 0xBF, 0xBE})},
    {"a noncharacter (U+FFFF)", bytes({0xEF, 0xBF, 0xBF})},
    {"CR and LF and TAB", bytes({0x61, 0x0D, 0x0A, 0x09, 0x62})},
    {"the empty value", std::string()},
};

const struct {
    YeptrisScalarStyle style;
    const char* name;
} kBuildStyles[] = {
    {YEPTRIS_STYLE_PLAIN, "plain"},          {YEPTRIS_STYLE_SINGLE_QUOTED, "single"},
    {YEPTRIS_STYLE_DOUBLE_QUOTED, "double"}, {YEPTRIS_STYLE_LITERAL, "literal"},
    {YEPTRIS_STYLE_FOLDED, "folded"},
};

/* One bulk-build attempt over a blob: the entry list is a mapping whose
 * single value slice IS the whole blob. Returns the status; *out receives
 * the document's serialization ("" when the build refused). */
YeptrisStatus build_value(const std::string& blob, uint8_t style, std::string* out) {
    std::vector<YeptrisBuildEntry> es;
    es.push_back({YEPTRIS_BUILD_MAP, 0, 0, 0, 0});
    es.push_back({YEPTRIS_BUILD_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 0, 1}); /* key "k" */
    es.push_back({YEPTRIS_BUILD_SCALAR, style, 0, 1, (uint32_t)blob.size()});
    es.push_back({YEPTRIS_BUILD_END, 0, 0, 0, 0});
    std::string full = std::string("k") + blob;
    YeptrisDocument doc = yeptris_document_new();
    YeptrisStatus st = yeptris_document_build(doc, es.data(), es.size(), full.data(), full.size());
    if (st == YEPTRIS_OK) {
        size_t len = 0;
        char* s = yeptris_serialize(doc, &len);
        out->assign(s ? s : "", s ? len : 0);
        free(s);
    } else {
        out->clear();
    }
    yeptris_document_free(doc);
    return st;
}

} // namespace

/* The scalar constructor: no style can spell bytes that are not characters,
 * so every requested style refuses them. */
TEST(Build, IllFormedUtf8ScalarIsRejectedInEveryStyle) {
    for (size_t c = 0; c < sizeof kIllFormed / sizeof kIllFormed[0]; c++) {
        for (size_t s = 0; s < sizeof kBuildStyles / sizeof kBuildStyles[0]; s++) {
            YeptrisDocument doc = yeptris_document_new();
            ASSERT_NE(doc, nullptr);
            YeptrisNode n = yeptris_node_new_scalar(doc, kIllFormed[c].v.data(),
                                                    kIllFormed[c].v.size(), kBuildStyles[s].style);
            /* nothing was created: the document is still empty */
            const size_t count = yeptris_document_count(doc);
            yeptris_document_free(doc);
            EXPECT_EQ(n, nullptr) << kIllFormed[c].name << " / " << kBuildStyles[s].name;
            EXPECT_EQ(count, 0u) << kIllFormed[c].name << " / " << kBuildStyles[s].name;
        }
    }
}

/* The error channel carries the reason, with the offending byte. */
TEST(Build, IllFormedUtf8ReasonRidesTheErrorChannel) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    /* a lone continuation byte: the offending byte IS the ill-formed one
     * (a truncated sequence reports the byte that broke it, one further) */
    const std::string v = bytes({0x61, 0x80, 0x62});
    YeptrisNode n = yeptris_node_new_scalar(doc, v.data(), v.size(), YEPTRIS_STYLE_PLAIN);
    uint32_t line = 99;
    uint32_t col = 99;
    const char* msg = yeptris_last_error(&line, &col);
    const std::string m = msg ? msg : "";
    yeptris_document_free(doc);
    EXPECT_EQ(n, nullptr);
    EXPECT_NE(m.find("ill-formed UTF-8"), std::string::npos) << "channel says [" << m << "]";
    EXPECT_NE(m.find("byte 1"), std::string::npos) << "channel says [" << m << "]";
}

/* The insertion calls: an ill-formed KEY is the documented argument error,
 * and the mapping is left exactly as it was. */
TEST(Build, IllFormedUtf8KeyIsRejectedAndTheMapIsUnchanged) {
    for (size_t c = 0; c < sizeof kIllFormed / sizeof kIllFormed[0]; c++) {
        YeptrisDocument doc = yeptris_document_new();
        ASSERT_NE(doc, nullptr);
        YeptrisNode root = yeptris_node_new_mapping(doc);
        ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
        YeptrisNode v = yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN);
        ASSERT_EQ(yeptris_node_map_add(root, "kept", 4, v), YEPTRIS_OK);
        const std::string before = ser(doc);

        const int add =
            yeptris_node_map_add(root, kIllFormed[c].v.data(), kIllFormed[c].v.size(), v);
        const int set =
            yeptris_node_map_set(root, kIllFormed[c].v.data(), kIllFormed[c].v.size(), v);
        const size_t pairs = yeptris_node_map_count(root);
        const std::string after = ser(doc);
        yeptris_document_free(doc);

        EXPECT_EQ(add, YEPTRIS_ERROR_ARG) << kIllFormed[c].name;
        EXPECT_EQ(set, YEPTRIS_ERROR_ARG) << kIllFormed[c].name;
        EXPECT_EQ(pairs, 1u) << kIllFormed[c].name;
        EXPECT_EQ(after, before) << kIllFormed[c].name;
    }
}

/* The bulk builder: an ill-formed slice rejects the whole build with
 * ERROR_ENCODING, in the value, key and tag positions, and the document is
 * exactly as it was before the call. */
TEST(Build, IllFormedUtf8SliceRejectsTheBulkBuild) {
    for (size_t c = 0; c < sizeof kIllFormed / sizeof kIllFormed[0]; c++) {
        const std::string v = kIllFormed[c].v;
        /* (a) as the VALUE slice, in every style */
        for (size_t s = 0; s < sizeof kBuildStyles / sizeof kBuildStyles[0]; s++) {
            std::string out;
            const YeptrisStatus st = build_value(v, (uint8_t)kBuildStyles[s].style, &out);
            EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING)
                << kIllFormed[c].name << " / " << kBuildStyles[s].name;
            EXPECT_TRUE(out.empty()) << kIllFormed[c].name << " / " << kBuildStyles[s].name;
        }
        /* (b) as the KEY slice */
        std::vector<YeptrisBuildEntry> key_shape = {
            {YEPTRIS_BUILD_MAP, 0, 0, 0, 0},
            {YEPTRIS_BUILD_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 0, (uint32_t)v.size()},
            {YEPTRIS_BUILD_SCALAR, YEPTRIS_STYLE_PLAIN, 0, (uint32_t)v.size(), 1},
            {YEPTRIS_BUILD_END, 0, 0, 0, 0},
        };
        const std::string blob = v + std::string("x");
        YeptrisDocument empty = yeptris_document_new();
        ASSERT_NE(empty, nullptr);
        const YeptrisStatus st = yeptris_document_build(empty, key_shape.data(), key_shape.size(),
                                                        blob.data(), blob.size());
        const size_t count = yeptris_document_count(empty);
        YeptrisNode root = count > 0 ? yeptris_document_root(empty, 0) : nullptr;
        yeptris_document_free(empty);
        EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING) << kIllFormed[c].name;
        EXPECT_EQ(count, 0u) << kIllFormed[c].name;
        EXPECT_EQ(root, nullptr) << kIllFormed[c].name;
    }
}

/* The gate is for CONTENT — the bytes the emitter must spell back inside the
 * document. A TAG is not content: the emitter writes it in the verbatim form
 * and percent-escapes what is not a URI byte, so an ill-formed tag slice
 * builds a document yeptris itself reads back. Pinning that it is NOT
 * rejected keeps the boundary of the contract visible, and keeps a later
 * "fix" from breaking the dump face's tag path. */
TEST(Build, AnIllFormedTagSliceIsContentFreeAndStillBuilds) {
    const std::string bad = bytes({0xFF});
    std::vector<YeptrisBuildEntry> es = {
        {YEPTRIS_BUILD_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 1, 1}, /* "x" */
        {YEPTRIS_BUILD_TAG, 0, 0, 0, 1},                      /* the ill-formed byte */
    };
    const std::string blob = bad + std::string("x");
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    const YeptrisStatus st =
        yeptris_document_build(doc, es.data(), es.size(), blob.data(), blob.size());
    size_t len = 0;
    char* out = st == YEPTRIS_OK ? yeptris_serialize(doc, &len) : nullptr;
    const std::string text(out ? out : "", out ? len : 0);
    YeptrisStatus rst = YEPTRIS_OK;
    YeptrisDocument back = out ? yeptris_parse(out, len, &rst) : nullptr;
    const bool parsed = back != nullptr;
    yeptris_document_free(back);
    free(out);
    yeptris_document_free(doc);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_FALSE(text.empty());
    EXPECT_TRUE(parsed) << "[" << text << "]";
    /* the verbatim spelling, with the byte percent-escaped */
    EXPECT_NE(text.find("!<%FF>"), std::string::npos) << "[" << text << "]";
}

/* The "document exactly as it was" guarantee, on a document that already
 * holds a tree: a rejected build leaves the root, the pairs and the bytes
 * untouched. */
TEST(Build, RejectedBulkBuildLeavesTheDocumentAsItWas) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_map_add(root, "a", 1,
                                   yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN)),
              YEPTRIS_OK);
    const std::string before = ser(doc);
    const size_t count_before = yeptris_document_count(doc);

    /* a well-formed first entry, then the ill-formed slice: the nodes the
     * walk placed before the failure must not reach the document */
    std::vector<YeptrisBuildEntry> es = {
        {YEPTRIS_BUILD_SEQ, 0, 0, 0, 0},
        {YEPTRIS_BUILD_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 0, 2},
        {YEPTRIS_BUILD_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 2, 3},
        {YEPTRIS_BUILD_END, 0, 0, 0, 0},
    };
    const std::string blob = std::string("ok") + bytes({0xF0, 0x9F, 0x98});
    const YeptrisStatus st =
        yeptris_document_build(doc, es.data(), es.size(), blob.data(), blob.size());
    const std::string after = ser(doc);
    const size_t count_after = yeptris_document_count(doc);
    yeptris_document_free(doc);

    EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING);
    EXPECT_EQ(count_after, count_before);
    EXPECT_EQ(after, before);
}

/* The valid side: everything well-formed is accepted, in every style, and
 * the document it builds re-parses to the same bytes. This is the guard
 * against "fixing" the gate with the printable validator: DEL, the C0/C1
 * controls and the noncharacters are NOT c-printable, and they are legal
 * here — the emitter escapes them (#1877). */
TEST(Build, WellFormedUtf8IsStillAccepted) {
    for (size_t c = 0; c < sizeof kWellFormed / sizeof kWellFormed[0]; c++) {
        for (size_t s = 0; s < sizeof kBuildStyles / sizeof kBuildStyles[0]; s++) {
            YeptrisDocument doc = yeptris_document_new();
            ASSERT_NE(doc, nullptr);
            YeptrisNode n = yeptris_node_new_scalar(doc, kWellFormed[c].v.data(),
                                                    kWellFormed[c].v.size(), kBuildStyles[s].style);
            EXPECT_NE(n, nullptr) << kWellFormed[c].name << " / " << kBuildStyles[s].name;
            yeptris_document_free(doc);

            std::string out;
            const YeptrisStatus st =
                build_value(kWellFormed[c].v, (uint8_t)kBuildStyles[s].style, &out);
            EXPECT_EQ(st, YEPTRIS_OK) << kWellFormed[c].name << " / " << kBuildStyles[s].name;
            /* the built document is one yeptris itself accepts, and the
             * value comes back byte-exact */
            YeptrisStatus rst = YEPTRIS_OK;
            YeptrisDocument back =
                out.empty() ? nullptr : yeptris_parse(out.data(), out.size(), &rst);
            std::string got;
            if (back != nullptr) {
                YeptrisNode broot = yeptris_document_root(back, 0);
                YeptrisNode v = broot ? yeptris_node_map_get(broot, "k", 1) : nullptr;
                size_t glen = 0;
                const char* gp = v ? yeptris_node_value(v, &glen) : nullptr;
                if (gp != nullptr) {
                    got.assign(gp, glen);
                }
            }
            yeptris_document_free(back);
            EXPECT_TRUE(back != nullptr || out.empty())
                << kWellFormed[c].name << " / " << kBuildStyles[s].name << " [" << out << "]";
            EXPECT_EQ(got, kWellFormed[c].v)
                << kWellFormed[c].name << " / " << kBuildStyles[s].name << " [" << out << "]";
        }
    }
}

/* ---- #1888: the anchor and alias NAME boundary ---------------------------- */

namespace {

/* Why a name is refused. ENDS_EARLY: the parser's own name scan stops
 * before the last byte (a blank, a break, a flow indicator, ',' or '#');
 * ILL_FORMED / NOT_PRINTABLE: the byte sequence is not something a name
 * can carry (a name has no escape syntax, so the INPUT charset applies). */
enum NameClass { NAME_ENDS_EARLY = 0, NAME_ILL_FORMED = 1, NAME_NOT_PRINTABLE = 2 };

struct BadName {
    const char* label;
    std::string name;
    int cls;
    size_t at; /* the byte the reason names; SIZE_MAX when not pinned */
};

/* The fixed cells; `at` is the offset of the byte that cannot ride. */
const BadName kBadNames[] = {
    /* every flow indicator (YAML 1.2.2 §5.3 [23]) */
    {"a '[' inside", bytes({0x61, 0x5B, 0x62}), NAME_ENDS_EARLY, 1},
    {"a ']' inside", bytes({0x61, 0x5D, 0x62}), NAME_ENDS_EARLY, 1},
    {"a '{' inside", bytes({0x61, 0x7B, 0x62}), NAME_ENDS_EARLY, 1},
    {"a '}' inside", bytes({0x61, 0x7D, 0x62}), NAME_ENDS_EARLY, 1},
    {"a ',' inside", bytes({0x61, 0x2C, 0x62}), NAME_ENDS_EARLY, 1},
    {"a '#' inside", bytes({0x61, 0x23, 0x62}), NAME_ENDS_EARLY, 1},
    {"a leading '#'", bytes({0x23, 0x61, 0x62}), NAME_ENDS_EARLY, 0},
    {"a trailing '#'", bytes({0x61, 0x62, 0x23}), NAME_ENDS_EARLY, 2},
    {"only a '['", bytes({0x5B}), NAME_ENDS_EARLY, 0},
    {"only a ','", bytes({0x2C}), NAME_ENDS_EARLY, 0},
    {"only a '#'", bytes({0x23}), NAME_ENDS_EARLY, 0},
    /* blanks — the class that never failed, it silently changed the tree */
    {"a space inside (the silent tree change)", bytes({0x61, 0x20, 0x62}), NAME_ENDS_EARLY, 1},
    {"a leading space", bytes({0x20, 0x61, 0x62}), NAME_ENDS_EARLY, 0},
    {"a trailing space", bytes({0x61, 0x62, 0x20}), NAME_ENDS_EARLY, 2},
    {"a tab inside", bytes({0x61, 0x09, 0x62}), NAME_ENDS_EARLY, 1},
    {"a leading tab", bytes({0x09, 0x61, 0x62}), NAME_ENDS_EARLY, 0},
    {"a trailing tab", bytes({0x61, 0x62, 0x09}), NAME_ENDS_EARLY, 2},
    {"only a space", bytes({0x20}), NAME_ENDS_EARLY, 0},
    {"only a tab", bytes({0x09}), NAME_ENDS_EARLY, 0},
    /* breaks, and the non-ASCII breaks the name scan also stops at */
    {"an LF inside", bytes({0x61, 0x0A, 0x62}), NAME_ENDS_EARLY, 1},
    {"a CR inside", bytes({0x61, 0x0D, 0x62}), NAME_ENDS_EARLY, 1},
    {"a CRLF inside", bytes({0x61, 0x0D, 0x0A, 0x62}), NAME_ENDS_EARLY, 1},
    {"NEL (U+0085) inside", bytes({0x61, 0xC2, 0x85, 0x62}), NAME_ENDS_EARLY, 1},
    {"LS (U+2028) inside", bytes({0x61, 0xE2, 0x80, 0xA8, 0x62}), NAME_ENDS_EARLY, 1},
    {"PS (U+2029) inside", bytes({0x61, 0xE2, 0x80, 0xA9, 0x62}), NAME_ENDS_EARLY, 1},
    /* well-formed, but a name has no escape for these (they are not
     * c-printable [1], so the parser refuses them as input) */
    {"a C0 control inside", bytes({0x61, 0x01, 0x62}), NAME_NOT_PRINTABLE, 1},
    {"DEL inside", bytes({0x61, 0x7F, 0x62}), NAME_NOT_PRINTABLE, 1},
    {"a C1 control (U+0080) inside", bytes({0x61, 0xC2, 0x80, 0x62}), NAME_NOT_PRINTABLE, 1},
    {"a C1 control (U+009F) inside", bytes({0x61, 0xC2, 0x9F, 0x62}), NAME_NOT_PRINTABLE, 1},
    {"U+FFFE inside", bytes({0x61, 0xEF, 0xBF, 0xBE, 0x62}), NAME_NOT_PRINTABLE, 1},
    {"U+FFFF inside", bytes({0x61, 0xEF, 0xBF, 0xBF, 0x62}), NAME_NOT_PRINTABLE, 1},
    /* ill-formed: three representatives here; the whole DFA matrix rides
     * kIllFormed (#1882's table) in all_bad_names() */
    {"a raw FF inside", bytes({0x61, 0xFF, 0x62}), NAME_ILL_FORMED, 1},
    {"a lone continuation byte inside", bytes({0x61, 0x80, 0x62}), NAME_ILL_FORMED, 1},
    {"a raw FF at the tail", bytes({0x61, 0xFF}), NAME_ILL_FORMED, 1},
};

/* The whole refuse matrix: the fixed cells, a bad byte at positions 7, 8 and
 * 15 of a 16-byte name (where a word-wise gate's seams would sit), a long
 * name whose bad byte is its last, and every ill-formed class of the
 * validator's DFA. */
std::vector<BadName> all_bad_names() {
    std::vector<BadName> v(kBadNames, kBadNames + sizeof kBadNames / sizeof kBadNames[0]);
    {
        std::string n(16, 'x');
        n[7] = ' ';
        v.push_back({"a space at byte 7 of 16", n, NAME_ENDS_EARLY, 7});
    }
    {
        std::string n(16, 'x');
        n[8] = ' ';
        v.push_back({"a space at byte 8 of 16", n, NAME_ENDS_EARLY, 8});
    }
    {
        std::string n(16, 'x');
        n[15] = '[';
        v.push_back({"a '[' at byte 15 of 16", n, NAME_ENDS_EARLY, 15});
    }
    {
        std::string n(300, 'x'); /* 37 words + a 4-byte tail */
        n.push_back(' ');
        v.push_back({"a trailing space on a 300-byte name", n, NAME_ENDS_EARLY, 300});
    }
    {
        std::string n(300, 'x');
        n[299] = '\t';
        v.push_back({"a tab at byte 299", n, NAME_ENDS_EARLY, 299});
    }
    for (size_t c = 0; c < sizeof kIllFormed / sizeof kIllFormed[0]; c++) {
        v.push_back({kIllFormed[c].name, kIllFormed[c].v, NAME_ILL_FORMED, SIZE_MAX});
    }
    return v;
}

/* The names the builder must ACCEPT: ns-anchor-char throughout, c-printable,
 * multibyte and astral included. Every one of them round-trips. */
const struct {
    const char* label;
    std::string name;
} kGoodNames[] = {
    {"one ASCII byte", std::string("a")},
    {"ASCII", std::string("abc")},
    {"word punctuation", std::string("a-b_c.d")},
    {"digits and hex", std::string("0123456789abcdefABCDEF")},
    {"'=' '~' '+' ';' '/' '\\'", std::string("a=b~c+d;e/f\\g")},
    {"a ':' inside", std::string("a:b")},
    {"a leading ':'", std::string(":ab")},
    {"'?'", std::string("a?b")},
    {"'*'", std::string("a*b")},
    {"'&'", std::string("a&b")},
    {"'!'", std::string("a!b")},
    {"'%'", std::string("a%b")},
    {"'@'", std::string("a@b")},
    {"'`'", std::string("a`b")},
    {"single quotes", std::string("a'b")},
    {"double quotes", std::string("a\"b")},
    {"'|'", std::string("a|b")},
    {"'>'", std::string("a>b")},
    {"'-' '~'", std::string("-~")},
    {"e-acute (U+00E9)", bytes({0x61, 0xC3, 0xA9, 0x62})},
    {"CJK (U+4E2D U+6587)", bytes({0xE4, 0xB8, 0xAD, 0xE6, 0x96, 0x87})},
    {"an astral code point (U+1F600)", bytes({0x61, 0xF0, 0x9F, 0x98, 0x80, 0x62})},
    {"the maximum code point (U+10FFFF)", bytes({0x61, 0xF4, 0x8F, 0xBF, 0xBF, 0x62})},
    {"the 2-byte maximum (U+07FF)", bytes({0xDF, 0xBF})},
    {"the 3-byte minimum (U+0800)", bytes({0xE0, 0xA0, 0x80})},
    {"U+FFFD", bytes({0xEF, 0xBF, 0xBD})},
    {"NBSP (U+00A0)", bytes({0x61, 0xC2, 0xA0, 0x62})},
    {"a BOM inside the name", bytes({0x61, 0xEF, 0xBB, 0xBF, 0x62})},
    {"a zero-width space (U+200B)", bytes({0x61, 0xE2, 0x80, 0x8B, 0x62})},
    {"U+FDD0", bytes({0x61, 0xEF, 0xB7, 0x90, 0x62})},
    {"U+1FFFE", bytes({0x61, 0xF0, 0x9F, 0xBF, 0xBE, 0x62})},
};

/* Where the node carrying the name sits in the document. */
enum Slot { SLOT_SEQ0, SLOT_MAP_VALUE0, SLOT_MAP_KEY0 };

/* What the node carrying the name is. */
enum Shape { SHAPE_SCALAR, SHAPE_SEQ, SHAPE_MAP };

const struct {
    Shape shape;
    const char* label;
    YeptrisNodeKind kind;
    size_t children; /* yeptris_node_children: a mapping's pairs count twice */
} kShapes[] = {
    {SHAPE_SCALAR, "scalar", YEPTRIS_NODE_SCALAR, 0},
    {SHAPE_SEQ, "sequence", YEPTRIS_NODE_SEQUENCE, 2},
    {SHAPE_MAP, "mapping", YEPTRIS_NODE_MAPPING, 2},
};

YeptrisNode make_shape(YeptrisDocument doc, Shape shape) {
    if (shape == SHAPE_SCALAR) {
        return yeptris_node_new_scalar(doc, "v", 1, YEPTRIS_STYLE_PLAIN);
    }
    if (shape == SHAPE_SEQ) {
        YeptrisNode s = yeptris_node_new_sequence(doc);
        yeptris_node_seq_add(s, yeptris_node_new_scalar(doc, "a", 1, YEPTRIS_STYLE_PLAIN));
        yeptris_node_seq_add(s, yeptris_node_new_scalar(doc, "b", 1, YEPTRIS_STYLE_PLAIN));
        return s;
    }
    YeptrisNode m = yeptris_node_new_mapping(doc);
    yeptris_node_map_add(m, "k", 1, yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN));
    return m;
}

/* One built document: the named node X at `slot`, and — when `with_alias`
 * — an alias to X right after it (a sequence's second entry, or the
 * mapping's "a" value). The name goes on X through yeptris_node_set_anchor
 * (*arc) and on the alias through yeptris_node_new_alias. */
struct Built {
    YeptrisDocument doc;
    YeptrisNode x;
    YeptrisNode alias; /* NULL when none was asked for or the builder refused */
    int arc;
};

Built build_named(const std::string& name, Shape shape, Slot slot, bool with_alias) {
    Built b;
    b.doc = yeptris_document_new();
    b.x = NULL;
    b.alias = NULL;
    b.arc = -1;
    if (b.doc == NULL) {
        return b;
    }
    b.x = make_shape(b.doc, shape);
    b.arc = yeptris_node_set_anchor(b.x, name.data(), name.size());
    YeptrisNode root;
    const int is_seq = (slot == SLOT_SEQ0);
    root = is_seq ? yeptris_node_new_sequence(b.doc) : yeptris_node_new_mapping(b.doc);
    if (is_seq) {
        yeptris_node_seq_add(root, b.x);
    } else if (slot == SLOT_MAP_KEY0) {
        yeptris_node_map_add_node(root, b.x,
                                  yeptris_node_new_scalar(b.doc, "1", 1, YEPTRIS_STYLE_PLAIN));
    } else {
        yeptris_node_map_add(root, "k", 1, b.x);
    }
    if (with_alias) {
        b.alias = yeptris_node_new_alias(b.doc, b.x, name.data(), name.size());
        if (b.alias != NULL) {
            if (is_seq) {
                yeptris_node_seq_add(root, b.alias);
            } else {
                yeptris_node_map_add(root, "a", 1, b.alias);
            }
        }
    }
    yeptris_document_set_root(b.doc, root);
    return b;
}

/* What the round-trip says: the emitted bytes, the re-parse status, the
 * twin of the named node in the re-parsed tree, the alias, and the
 * re-parsed document's own serialization (the byte-stability pin). */
struct NameRead {
    std::string text; /* "" when the serialize refused */
    YeptrisStatus st;
    bool parsed;
    bool has_anchor;
    std::string anchor;
    YeptrisNodeKind kind;
    std::string value;
    size_t children;
    bool alias_read;     /* an alias node sits where the caller put one */
    bool alias_resolves; /* ... and its target IS the re-parsed named node */
    std::string again;
};

NameRead read_back(const Built& b, Slot slot, bool with_alias) {
    NameRead r;
    r.st = YEPTRIS_OK;
    r.parsed = false;
    r.has_anchor = false;
    r.kind = YEPTRIS_NODE_SCALAR;
    r.children = 0;
    r.alias_read = false;
    r.alias_resolves = false;
    size_t len = 0;
    char* out = yeptris_serialize(b.doc, &len);
    if (out == NULL) {
        return r; /* unserializable: text stays empty */
    }
    r.text.assign(out, len);
    free(out);
    YeptrisDocument back = yeptris_parse(r.text.data(), r.text.size(), &r.st);
    if (back == NULL) {
        return r;
    }
    r.parsed = true;
    YeptrisNode root = yeptris_document_root(back, 0);
    YeptrisNode node = NULL;
    YeptrisNode alias = NULL;
    if (slot == SLOT_SEQ0) {
        node = yeptris_node_seq_at(root, 0);
        alias = with_alias ? yeptris_node_seq_at(root, 1) : NULL;
    } else {
        YeptrisNode k = NULL;
        YeptrisNode v = NULL;
        yeptris_node_map_at(root, 0, &k, &v);
        node = (slot == SLOT_MAP_KEY0) ? k : v;
        alias = with_alias ? yeptris_node_map_get(root, "a", 1) : NULL;
    }
    if (node != NULL) {
        size_t alen = 0;
        const char* ap = yeptris_node_anchor(node, &alen);
        r.has_anchor = ap != NULL;
        if (ap != NULL) {
            r.anchor.assign(ap, alen);
        }
        r.kind = yeptris_node_kind(node);
        size_t vlen = 0;
        const char* vp = yeptris_node_value(node, &vlen);
        if (vp != NULL) {
            r.value.assign(vp, vlen);
        }
        r.children = yeptris_node_children(node, NULL, 0);
    }
    if (with_alias) {
        YeptrisNode t = (alias != NULL && yeptris_node_kind(alias) == YEPTRIS_NODE_ALIAS)
                            ? yeptris_node_alias_target(alias)
                            : NULL;
        r.alias_read = t != NULL;
        r.alias_resolves = t != NULL && node != NULL && yeptris_node_id(t) == yeptris_node_id(node);
    }
    len = 0;
    out = yeptris_serialize(back, &len);
    r.again.assign(out ? out : "", out ? len : 0);
    free(out);
    yeptris_document_free(back);
    return r;
}

/* The reason on the channel names the class, the byte and the entry
 * point. */
void expect_reason(const BadName& b, const std::string& m, const char* what) {
    char at[48];
    snprintf(at, sizeof at, "at byte %zu", b.at);
    const std::string who = std::string("an ") + what + " name handed to the builder";
    EXPECT_NE(m.find(who), std::string::npos) << b.label << " [" << m << "]";
    if (b.cls == NAME_ENDS_EARLY) {
        EXPECT_NE(m.find(who + " ends at byte"), std::string::npos) << b.label << " [" << m << "]";
    } else if (b.cls == NAME_ILL_FORMED) {
        EXPECT_NE(m.find("ill-formed UTF-8 at byte"), std::string::npos)
            << b.label << " [" << m << "]";
    } else {
        EXPECT_NE(m.find("a code point outside c-printable at byte"), std::string::npos)
            << b.label << " [" << m << "]";
    }
    if (b.at != SIZE_MAX) {
        EXPECT_NE(m.find(at), std::string::npos) << b.label << " [" << m << "]";
    }
}

} // namespace

/* The anchor: a name the parser would not read WHOLE is refused with
 * ERROR_ARG, and the node keeps the anchor it had and the document its
 * bytes — nothing was replaced, nothing was written. */
TEST(Build, ANameTheParserWouldNotReadWholeIsRefusedAsAnAnchor) {
    const std::vector<BadName> bad = all_bad_names();
    for (size_t c = 0; c < bad.size(); c++) {
        YeptrisDocument doc = yeptris_document_new();
        ASSERT_NE(doc, nullptr) << bad[c].label;
        YeptrisNode root = yeptris_node_new_mapping(doc);
        YeptrisNode v = yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN);
        ASSERT_EQ(yeptris_node_set_anchor(v, "kept", 4), YEPTRIS_OK) << bad[c].label;
        ASSERT_EQ(yeptris_node_map_add(root, "k", 1, v), YEPTRIS_OK) << bad[c].label;
        ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK) << bad[c].label;
        const std::string before = ser(doc);

        const int rc = yeptris_node_set_anchor(v, bad[c].name.data(), bad[c].name.size());
        uint32_t line = 0;
        uint32_t col = 0;
        const char* msg = yeptris_last_error(&line, &col);
        const std::string m = msg ? msg : "";
        size_t alen = 999;
        const char* ap = yeptris_node_anchor(v, &alen);
        const std::string kept = ap ? std::string(ap, alen) : std::string();
        const std::string after = ser(doc);
        yeptris_document_free(doc);

        EXPECT_EQ(rc, YEPTRIS_ERROR_ARG) << bad[c].label;
        EXPECT_EQ(kept, std::string("kept")) << bad[c].label;
        EXPECT_EQ(alen, 4u) << bad[c].label;
        EXPECT_EQ(after, before) << bad[c].label;
        expect_reason(bad[c], m, "anchor");
    }
}

/* The alias: the same names create no node at all — NULL comes back, the
 * sequence is as long as it was and the document keeps its bytes. */
TEST(Build, ANameTheParserWouldNotReadWholeIsRefusedAsAnAlias) {
    const std::vector<BadName> bad = all_bad_names();
    for (size_t c = 0; c < bad.size(); c++) {
        YeptrisDocument doc = yeptris_document_new();
        ASSERT_NE(doc, nullptr) << bad[c].label;
        YeptrisNode root = yeptris_node_new_sequence(doc);
        YeptrisNode v = yeptris_node_new_scalar(doc, "v", 1, YEPTRIS_STYLE_PLAIN);
        ASSERT_EQ(yeptris_node_set_anchor(v, "kept", 4), YEPTRIS_OK) << bad[c].label;
        ASSERT_EQ(yeptris_node_seq_add(root, v), YEPTRIS_OK) << bad[c].label;
        ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK) << bad[c].label;
        const std::string before = ser(doc);

        YeptrisNode a = yeptris_node_new_alias(doc, v, bad[c].name.data(), bad[c].name.size());
        uint32_t line = 0;
        uint32_t col = 0;
        const char* msg = yeptris_last_error(&line, &col);
        const std::string m = msg ? msg : "";
        const size_t count = yeptris_node_seq_count(root);
        const std::string after = ser(doc);
        yeptris_document_free(doc);

        EXPECT_EQ(a, nullptr) << bad[c].label;
        EXPECT_EQ(count, 1u) << bad[c].label;
        EXPECT_EQ(after, before) << bad[c].label;
        expect_reason(bad[c], m, "alias");
    }
}

/* The reason, pinned: the three classes, with the offending byte, for both
 * entry points. */
TEST(Build, NameReasonRidesTheErrorChannelWithTheByte) {
    const BadName cells[] = {
        {"space", bytes({0x61, 0x20, 0x62}), NAME_ENDS_EARLY, 1},
        {"ill-formed", bytes({0x61, 0x80, 0x62}), NAME_ILL_FORMED, 1},
        {"not printable", bytes({0x61, 0x7F, 0x62}), NAME_NOT_PRINTABLE, 1},
    };
    for (size_t c = 0; c < sizeof cells / sizeof cells[0]; c++) {
        Built b = build_named(std::string("kept"), SHAPE_SCALAR, SLOT_SEQ0, false);
        ASSERT_NE(b.doc, nullptr);

        const int arc = yeptris_node_set_anchor(b.x, cells[c].name.data(), cells[c].name.size());
        uint32_t line = 0;
        uint32_t col = 0;
        const char* amsg = yeptris_last_error(&line, &col);
        const std::string am = amsg ? amsg : "";
        YeptrisNode alias =
            yeptris_node_new_alias(b.doc, b.x, cells[c].name.data(), cells[c].name.size());
        const char* lmsg = yeptris_last_error(&line, &col);
        const std::string lm = lmsg ? lmsg : "";
        yeptris_document_free(b.doc);

        EXPECT_EQ(arc, YEPTRIS_ERROR_ARG) << cells[c].label;
        EXPECT_EQ(alias, nullptr) << cells[c].label;
        expect_reason(cells[c], am, "anchor");
        expect_reason(cells[c], lm, "alias");
    }
}

/* The valid side, through the full build -> serialize -> parse round-trip:
 * every ns-anchor-char name reads back under the SAME name, the node's
 * content is unchanged, the alias RESOLVES to the anchored node, and the
 * re-parsed document serializes to the same bytes. */
TEST(Build, EveryAnchorCharNameRoundTripsWithItsAlias) {
    for (size_t c = 0; c < sizeof kGoodNames / sizeof kGoodNames[0]; c++) {
        const std::string& name = kGoodNames[c].name;
        for (size_t s = 0; s < sizeof kShapes / sizeof kShapes[0]; s++) {
            /* (a) the anchor on X, X the root sequence's first entry */
            Built a = build_named(name, kShapes[s].shape, SLOT_SEQ0, false);
            ASSERT_NE(a.doc, nullptr) << kGoodNames[c].label;
            const NameRead ar = read_back(a, SLOT_SEQ0, false);
            yeptris_document_free(a.doc);
            /* (b) the same, plus an alias to X */
            Built b = build_named(name, kShapes[s].shape, SLOT_SEQ0, true);
            ASSERT_NE(b.doc, nullptr) << kGoodNames[c].label;
            const NameRead br = read_back(b, SLOT_SEQ0, true);
            const bool alias_built = b.alias != NULL;
            yeptris_document_free(b.doc);
            /* (c) the anchor as a mapping value, the alias as the next value */
            Built m = build_named(name, kShapes[s].shape, SLOT_MAP_VALUE0, true);
            ASSERT_NE(m.doc, nullptr) << kGoodNames[c].label;
            const NameRead mr = read_back(m, SLOT_MAP_VALUE0, true);
            const bool alias_built_m = m.alias != NULL;
            yeptris_document_free(m.doc);

            const std::string tag = std::string(kGoodNames[c].label) + " / " + kShapes[s].label;
            const NameRead* rs[3] = {&ar, &br, &mr};
            const bool als[3] = {false, true, true};
            for (int i = 0; i < 3; i++) {
                const NameRead& r = *rs[i];
                EXPECT_EQ(i == 0 ? a.arc : (i == 1 ? b.arc : m.arc), YEPTRIS_OK) << tag;
                EXPECT_FALSE(r.text.empty()) << tag;
                EXPECT_TRUE(r.parsed) << tag << " [" << r.text << "]";
                EXPECT_TRUE(r.has_anchor) << tag << " [" << r.text << "]";
                EXPECT_EQ(r.anchor, name) << tag << " [" << r.text << "]";
                EXPECT_EQ(r.kind, kShapes[s].kind) << tag << " [" << r.text << "]";
                EXPECT_EQ(r.children, kShapes[s].children) << tag << " [" << r.text << "]";
                if (kShapes[s].shape == SHAPE_SCALAR) {
                    EXPECT_EQ(r.value, std::string("v")) << tag;
                }
                if (als[i]) {
                    EXPECT_TRUE(alias_built && alias_built_m) << tag;
                    EXPECT_TRUE(r.alias_read) << tag << " [" << r.text << "]";
                    EXPECT_TRUE(r.alias_resolves) << tag << " [" << r.text << "]";
                }
                EXPECT_EQ(r.again, r.text) << tag;
            }
        }
    }
}

/* The anchor on a collection used as a mapping KEY rides the explicit-key
 * spell ("? &name [..]"); the names below are the ones that spell in every
 * position (an indicator byte or a trailing ':' on a collection key is the
 * emitter's own loud refusal — wr_anchor_check / anchor_name_unspellable —
 * and is not this gate's). */
TEST(Build, AnAnchorCharNameRoundTripsAsACollectionKey) {
    /* kGoodNames indexes: ASCII, punctuation, ':' inside and leading, and
     * every multibyte name (astral and the code-point edges included) */
    const size_t keys[] = {0, 1, 2, 3, 4, 5, 6, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30};
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        const std::string& name = kGoodNames[keys[i]].name;
        const std::string label = kGoodNames[keys[i]].label;
        for (size_t s = 1; s < sizeof kShapes / sizeof kShapes[0]; s++) {
            Built k = build_named(name, kShapes[s].shape, SLOT_MAP_KEY0, false);
            ASSERT_NE(k.doc, nullptr) << label;
            const NameRead kr = read_back(k, SLOT_MAP_KEY0, false);
            const int arc = k.arc;
            yeptris_document_free(k.doc);

            const std::string tag = label + " / " + kShapes[s].label + " key";
            EXPECT_EQ(arc, YEPTRIS_OK) << tag;
            EXPECT_FALSE(kr.text.empty()) << tag;
            EXPECT_TRUE(kr.parsed) << tag << " [" << kr.text << "]";
            EXPECT_TRUE(kr.has_anchor) << tag << " [" << kr.text << "]";
            EXPECT_EQ(kr.anchor, name) << tag << " [" << kr.text << "]";
            EXPECT_EQ(kr.kind, kShapes[s].kind) << tag << " [" << kr.text << "]";
            EXPECT_EQ(kr.children, kShapes[s].children) << tag << " [" << kr.text << "]";
            EXPECT_EQ(kr.again, kr.text) << tag;
        }
    }
}

/* An empty name is the no-anchor state for the anchor (it clears the
 * property and nothing is written), and is refused for the alias: "*" alone
 * is not a node. */
TEST(Build, AnEmptyNameClearsTheAnchorAndIsRefusedForAnAlias) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    YeptrisNode v = yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add(root, "k", 1, v), YEPTRIS_OK);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);

    const int set = yeptris_node_set_anchor(v, "", 0);
    size_t alen0 = 99;
    const char* ap0 = yeptris_node_anchor(v, &alen0);
    const std::string bare = ser(doc);
    ASSERT_EQ(yeptris_node_set_anchor(v, "x", 1), YEPTRIS_OK);
    const std::string anchored = ser(doc);
    const int clear = yeptris_node_set_anchor(v, "", 0);
    size_t alen1 = 99;
    const char* ap1 = yeptris_node_anchor(v, &alen1);
    const std::string cleared = ser(doc);
    YeptrisNode a = yeptris_node_new_alias(doc, v, "", 0);
    uint32_t line = 0;
    uint32_t col = 0;
    const char* msg = yeptris_last_error(&line, &col);
    const std::string m = msg ? msg : "";
    const size_t children = yeptris_node_children(root, NULL, 0);
    yeptris_document_free(doc);

    EXPECT_EQ(set, YEPTRIS_OK);
    EXPECT_EQ(ap0, nullptr);
    EXPECT_EQ(alen0, 0u);
    EXPECT_EQ(bare, std::string("k: 1\n"));
    EXPECT_EQ(anchored, std::string("k: &x 1\n"));
    EXPECT_EQ(clear, YEPTRIS_OK);
    EXPECT_EQ(ap1, nullptr);
    EXPECT_EQ(alen1, 0u);
    EXPECT_EQ(cleared, bare);
    EXPECT_EQ(a, nullptr);
    EXPECT_NE(m.find("empty"), std::string::npos) << "[" << m << "]";
    EXPECT_NE(m.find("an alias name handed to the builder"), std::string::npos) << "[" << m << "]";
    EXPECT_EQ(children, 2u);
}

/* The length boundaries: around the emitter's implicit-key limit and the
 * 16-bit line-fact width, and a name far past both. A distinct first and
 * last byte, so a narrowed or clipped length cannot pass as faithful. */
TEST(Build, AnchorAndAliasNamesAtTheLengthBoundariesRoundTrip) {
    const size_t lens[] = {1,   2,    7,    8,    9,     15,    16,    17,      255,
                           256, 1023, 1024, 1025, 65535, 65536, 65537, 1u << 20};
    for (size_t i = 0; i < sizeof lens / sizeof lens[0]; i++) {
        std::string name(lens[i], 'n');
        name[0] = 'a';
        if (lens[i] > 1) {
            name[lens[i] - 1] = 'z';
        }
        const std::string label = "len " + std::to_string(lens[i]);
        Built b = build_named(name, SHAPE_SCALAR, SLOT_SEQ0, true);
        ASSERT_NE(b.doc, nullptr) << label;
        const NameRead r = read_back(b, SLOT_SEQ0, true);
        const int arc = b.arc;
        const bool alias_built = b.alias != NULL;
        yeptris_document_free(b.doc);

        EXPECT_EQ(arc, YEPTRIS_OK) << label;
        EXPECT_TRUE(alias_built) << label;
        EXPECT_TRUE(r.parsed) << label;
        EXPECT_EQ(r.anchor, name) << label;
        EXPECT_EQ(r.value, std::string("v")) << label;
        EXPECT_TRUE(r.alias_resolves) << label;
        EXPECT_EQ(r.again, r.text) << label;
    }
}

/* The boundary of the gate itself: a name is NOT content that can be
 * escaped, but a TAG is not a name — yeptris_node_set_tag takes the very
 * bytes the name gate refuses, the emitter percent-escapes them, and the
 * document reads back with the tag byte-exact. Pinning it keeps a later
 * "fix" from gating the tag path (#1882 pinned the bulk builder's slice). */
TEST(Build, ATagIsNotANameAndStillTakesTheBytesTheNameGateRefuses) {
    const std::string tags[] = {
        bytes({0x61, 0xFF, 0x62}), /* ill-formed */
        bytes({0x61, 0x20, 0x62}), /* a space */
        bytes({0x61, 0x5B, 0x62}), /* a flow indicator */
        bytes({0x61, 0x23, 0x62}), /* a '#' */
        bytes({0x61, 0x7F, 0x62}), /* DEL: not c-printable */
        bytes({0x61, 0x0A, 0x62}), /* a break */
    };
    for (size_t i = 0; i < sizeof tags / sizeof tags[0]; i++) {
        YeptrisDocument doc = yeptris_document_new();
        ASSERT_NE(doc, nullptr);
        YeptrisNode root = yeptris_node_new_mapping(doc);
        YeptrisNode v = yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN);
        const int rc = yeptris_node_set_tag(v, tags[i].data(), tags[i].size());
        ASSERT_EQ(yeptris_node_map_add(root, "k", 1, v), YEPTRIS_OK);
        ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
        const std::string text = ser(doc);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument back =
            text.empty() ? nullptr : yeptris_parse(text.data(), text.size(), &st);
        std::string got;
        const bool parsed = back != nullptr;
        if (back != nullptr) {
            YeptrisNode r = yeptris_document_root(back, 0);
            YeptrisNode kv = r ? yeptris_node_map_get(r, "k", 1) : nullptr;
            size_t tlen = 0;
            const char* tp = kv ? yeptris_node_tag(kv, &tlen) : nullptr;
            if (tp != nullptr) {
                got.assign(tp, tlen);
            }
        }
        yeptris_document_free(back);
        yeptris_document_free(doc);

        EXPECT_EQ(rc, YEPTRIS_OK) << i;
        EXPECT_TRUE(parsed) << i << " [" << text << "]";
        EXPECT_EQ(got, tags[i]) << i << " [" << text << "]";
    }
}

/* The SSOT pin: the builder's verdict IS the two owners' own. For every
 * byte, every pair over a terminator/edge alphabet and every triple over a
 * narrower one, the name gate's answer must equal
 *
 *   yep_printable_validate(name)  &&  yep_scan_prop_end(name) == len
 *
 * — the parser's input charset and its name scan, nothing else. This is
 * what keeps the gate's ASCII fast pass honest: it may skip the two walks,
 * it can never disagree with them. (The empty name is the one documented
 * exception: the no-anchor state for the anchor, refused for the alias.) */
TEST(Build, TheNameGateIsTheScannerAndTheValidator) {
    static const unsigned char pair_alpha[] = {
        0x01, 0x09, 0x0A, 0x0D, 0x20, 0x21, 0x22, 0x23, 0x27, 0x2C, 0x2D, 0x30, 0x3A, 0x3F,
        0x40, 0x5B, 0x5D, 0x5E, 0x60, 0x61, 0x7B, 0x7D, 0x7E, 0x7F, 0x80, 0x85, 0xA0, 0xA9,
        0xB7, 0xBB, 0xBF, 0xC2, 0xC3, 0xE2, 0xED, 0xEF, 0xF0, 0xF4, 0xFE, 0xFF};
    static const unsigned char triple_alpha[] = {0x01, 0x20, 0x23, 0x2C, 0x3A, 0x5B, 0x61, 0x7F,
                                                 0x80, 0xC2, 0x85, 0xC3, 0xA9, 0xE2, 0xEF, 0xFF};
    const size_t np = sizeof pair_alpha / sizeof pair_alpha[0];
    const size_t nt = sizeof triple_alpha / sizeof triple_alpha[0];
    size_t cells = 0;
    size_t accepted = 0;
    size_t anchor_mismatch = 0;
    size_t alias_mismatch = 0;
    std::string first;

    /* one cell: the owners' verdict beside the builder's, nothing asserted
     * until the document is freed */
    struct Verdict {
        bool owners;       /* printable AND read whole */
        bool anchor_taken; /* set_anchor returned YEPTRIS_OK */
        bool alias_taken;  /* new_alias returned a node */
    };
    auto probe = [&](const unsigned char* p, size_t n) {
        Verdict v;
        v.owners =
            yep_printable_validate(p, n, NULL) != 0 && yep_scan_prop_end((const char*)p, n, 0) == n;
        YeptrisDocument doc = yeptris_document_new();
        YeptrisNode x = yeptris_node_new_scalar(doc, "v", 1, YEPTRIS_STYLE_PLAIN);
        v.anchor_taken = yeptris_node_set_anchor(x, (const char*)p, n) == YEPTRIS_OK;
        v.alias_taken = yeptris_node_new_alias(doc, x, (const char*)p, n) != NULL;
        yeptris_document_free(doc);
        cells++;
        const bool anchor_expect = n == 0 || v.owners;
        const bool alias_expect = n != 0 && v.owners;
        if (v.anchor_taken != anchor_expect || v.alias_taken != alias_expect) {
            if (v.anchor_taken != anchor_expect) {
                anchor_mismatch++;
            }
            if (v.alias_taken != alias_expect) {
                alias_mismatch++;
            }
            if (first.empty()) {
                char hex[16];
                for (size_t i = 0; i < n; i++) {
                    snprintf(hex, sizeof hex, "%02X ", p[i]);
                    first += hex;
                }
                /* sized for the whole line: CI's compilers treat a snprintf
                 * that must truncate as an error (-Wformat-truncation) */
                char tail[48];
                snprintf(tail, sizeof tail, "(owners=%d anchor=%d alias=%d)", (int)v.owners,
                         (int)v.anchor_taken, (int)v.alias_taken);
                first += tail;
            }
        }
        if (v.anchor_taken) {
            accepted++;
        }
    };

    for (unsigned b = 0; b < 256; b++) {
        const unsigned char one[1] = {(unsigned char)b};
        probe(one, 1);
    }
    for (size_t i = 0; i < np; i++) {
        for (size_t j = 0; j < np; j++) {
            const unsigned char two[2] = {pair_alpha[i], pair_alpha[j]};
            probe(two, 2);
        }
    }
    for (size_t i = 0; i < nt; i++) {
        for (size_t j = 0; j < nt; j++) {
            for (size_t k = 0; k < nt; k++) {
                const unsigned char three[3] = {triple_alpha[i], triple_alpha[j], triple_alpha[k]};
                probe(three, 3);
            }
        }
    }
    const size_t total = 256 + np * np + nt * nt * nt;
    EXPECT_EQ(cells, total);
    EXPECT_GT(accepted, 100u);  /* the matrix holds both sides of the gate */
    EXPECT_LT(accepted, cells); /* ... and is not all-accepting */
    EXPECT_EQ(anchor_mismatch, 0u) << "first mismatch: " << first;
    EXPECT_EQ(alias_mismatch, 0u) << "first mismatch: " << first;
}

/* ---- #1952: in-place editing (set/insert/remove/detach + re-emit) ---- */

namespace {

std::string node_text(YeptrisNode n) {
    size_t len = 0;
    const char* p = yeptris_node_value(n, &len);
    return std::string(p ? p : "", len);
}

} // namespace

TEST(Edit, SetScalarInPlaceRetainsIdentityAndRetypes) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_NE(root, nullptr);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode v = yeptris_node_new_scalar(doc, "old", 3, YEPTRIS_STYLE_PLAIN);
    ASSERT_NE(v, nullptr);
    ASSERT_EQ(yeptris_node_map_add(root, "k", 1, v), YEPTRIS_OK);
    uint32_t id = yeptris_node_id(v);

    /* plain "42" types through the resolver (the typing SSOT) */
    ASSERT_EQ(yeptris_node_set_scalar(v, "42", 2, YEPTRIS_STYLE_PLAIN), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_id(v), id);
    EXPECT_EQ(node_text(v), "42");
    EXPECT_EQ(yeptris_node_style(v), YEPTRIS_STYLE_PLAIN);
    int64_t iv = 0;
    EXPECT_EQ(yeptris_node_int(v, &iv), YEPTRIS_OK);
    EXPECT_EQ(iv, 42);

    /* quoted "42" forces string */
    ASSERT_EQ(yeptris_node_set_scalar(v, "42", 2, YEPTRIS_STYLE_DOUBLE_QUOTED), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_id(v), id);
    EXPECT_EQ(yeptris_node_style(v), YEPTRIS_STYLE_DOUBLE_QUOTED);
    EXPECT_NE(yeptris_node_int(v, &iv), YEPTRIS_OK);
    EXPECT_EQ(node_text(v), "42");

    /* the position in the mapping is unchanged */
    YeptrisNode got = yeptris_node_map_get(root, "k", 1);
    ASSERT_NE(got, nullptr);
    EXPECT_EQ(yeptris_node_id(got), id);
    EXPECT_EQ(node_text(got), "42");

    /* re-emit keeps the recorded (new) style and round-trips */
    std::string y = ser(doc);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    YeptrisNode r2 = yeptris_document_root(back, 0);
    YeptrisNode v2 = yeptris_node_map_get(r2, "k", 1);
    ASSERT_NE(v2, nullptr);
    EXPECT_EQ(node_text(v2), "42");
    EXPECT_EQ(yeptris_node_style(v2), YEPTRIS_STYLE_DOUBLE_QUOTED);
    yeptris_document_free(back);
    yeptris_document_free(doc);
}

TEST(Edit, SetScalarRejectsNonScalarsBadStyleAndIllFormedBytes) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode seq = yeptris_node_new_sequence(doc);
    ASSERT_EQ(yeptris_node_map_add(root, "s", 1, seq), YEPTRIS_OK);
    YeptrisNode v = yeptris_node_new_scalar(doc, "ok", 2, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_seq_add(seq, v), YEPTRIS_OK);
    YeptrisNode anchor_target = yeptris_node_new_scalar(doc, "t", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add(root, "t", 1, anchor_target), YEPTRIS_OK);
    YeptrisNode al = yeptris_node_new_alias(doc, anchor_target, "t", 1);
    ASSERT_NE(al, nullptr);

    /* collections and aliases are not scalars */
    EXPECT_EQ(yeptris_node_set_scalar(root, "x", 1, YEPTRIS_STYLE_PLAIN), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_node_set_scalar(seq, "x", 1, YEPTRIS_STYLE_PLAIN), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_node_set_scalar(al, "x", 1, YEPTRIS_STYLE_PLAIN), YEPTRIS_ERROR_ARG);
    /* style out of range (ANY is not a settable style) */
    EXPECT_EQ(yeptris_node_set_scalar(v, "x", 1, YEPTRIS_STYLE_ANY), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_node_set_scalar(v, "x", 1, (YeptrisScalarStyle)99), YEPTRIS_ERROR_ARG);

    /* the #1882 encoding gate: ill-formed UTF-8 refused in every style,
     * node untouched */
    for (size_t c = 0; c < sizeof kIllFormed / sizeof kIllFormed[0]; c++) {
        for (size_t k = 0; k < sizeof kBuildStyles / sizeof kBuildStyles[0]; k++) {
            EXPECT_EQ(yeptris_node_set_scalar(v, kIllFormed[c].v.data(), kIllFormed[c].v.size(),
                                              kBuildStyles[k].style),
                      YEPTRIS_ERROR_ARG)
                << kIllFormed[c].name << " / " << kBuildStyles[k].name;
        }
    }
    EXPECT_EQ(node_text(v), "ok");
    EXPECT_EQ(yeptris_node_style(v), YEPTRIS_STYLE_PLAIN);

    /* a NULL handle is an argument error */
    EXPECT_EQ(yeptris_node_set_scalar(nullptr, "x", 1, YEPTRIS_STYLE_PLAIN), YEPTRIS_ERROR_ARG);
    yeptris_document_free(doc);
}

TEST(Edit, SeqInsertAndRemoveKeepOrder) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_sequence(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode a = yeptris_node_new_scalar(doc, "a", 1, YEPTRIS_STYLE_PLAIN);
    YeptrisNode c = yeptris_node_new_scalar(doc, "c", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_seq_add(root, a), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_seq_add(root, c), YEPTRIS_OK);

    /* insert before 1 → a b c */
    YeptrisNode b = yeptris_node_new_scalar(doc, "b", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_seq_insert(root, 1, b), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_seq_count(root), 3u);
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 0)), "a");
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 1)), "b");
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 2)), "c");

    /* insert at the head */
    YeptrisNode z = yeptris_node_new_scalar(doc, "z", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_seq_insert(root, 0, z), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_seq_count(root), 4u);
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 0)), "z");
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 3)), "c");

    /* index == count appends */
    YeptrisNode e = yeptris_node_new_scalar(doc, "e", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_seq_insert(root, 4, e), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_seq_count(root), 5u);
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 4)), "e");

    /* out-of-range index refused; an attached node refused as a second link */
    YeptrisNode x = yeptris_node_new_scalar(doc, "x", 1, YEPTRIS_STYLE_PLAIN);
    EXPECT_EQ(yeptris_node_seq_insert(root, 6, x), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_node_seq_insert(root, 1, b), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(yeptris_node_seq_count(root), 5u);
    /* cross-document value refused */
    YeptrisDocument other = yeptris_document_new();
    YeptrisNode foreign = yeptris_node_new_scalar(other, "f", 1, YEPTRIS_STYLE_PLAIN);
    EXPECT_EQ(yeptris_node_seq_insert(root, 1, foreign), YEPTRIS_ERROR_ARG);
    /* a mapping is not a sequence */
    YeptrisNode map = yeptris_node_new_mapping(doc);
    EXPECT_EQ(yeptris_node_seq_insert(map, 0, x), YEPTRIS_ERROR_ARG);

    /* remove middle (b) → z a c e */
    ASSERT_EQ(yeptris_node_seq_remove(root, 2), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_seq_count(root), 4u);
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 0)), "z");
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 1)), "a");
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 2)), "c");
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 3)), "e");
    EXPECT_EQ(yeptris_node_seq_remove(root, 4), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_node_seq_remove(map, 0), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_node_seq_remove(nullptr, 0), YEPTRIS_ERROR_ARG);

    /* the removed node is detached: it can be inserted again */
    ASSERT_EQ(yeptris_node_seq_insert(root, 0, b), YEPTRIS_OK);
    EXPECT_EQ(node_text(yeptris_node_seq_at(root, 0)), "b");

    /* round-trip */
    std::string y = ser(doc);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(back, nullptr);
    YeptrisNode r2 = yeptris_document_root(back, 0);
    ASSERT_NE(r2, nullptr);
    EXPECT_EQ(yeptris_node_seq_count(r2), 5u);
    EXPECT_EQ(node_text(yeptris_node_seq_at(r2, 0)), "b");
    EXPECT_EQ(node_text(yeptris_node_seq_at(r2, 4)), "e");
    yeptris_document_free(back);
    yeptris_document_free(other);
    yeptris_document_free(doc);
}

TEST(Edit, DetachSequenceEntryAndMappingPair) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode seq = yeptris_node_new_sequence(doc);
    ASSERT_EQ(yeptris_node_map_add(root, "items", 5, seq), YEPTRIS_OK);
    YeptrisNode e0 = yeptris_node_new_scalar(doc, "e0", 2, YEPTRIS_STYLE_PLAIN);
    YeptrisNode e1 = yeptris_node_new_scalar(doc, "e1", 2, YEPTRIS_STYLE_PLAIN);
    YeptrisNode e2 = yeptris_node_new_scalar(doc, "e2", 2, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_seq_add(seq, e0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_seq_add(seq, e1), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_seq_add(seq, e2), YEPTRIS_OK);
    YeptrisNode sk = nullptr, sv = nullptr;
    ASSERT_EQ(yeptris_node_map_at(root, 0, &sk, &sv), 0);

    /* detach a sequence entry: the siblings stay, the node is free */
    ASSERT_EQ(yeptris_node_detach(e1), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_seq_count(seq), 2u);
    EXPECT_EQ(node_text(yeptris_node_seq_at(seq, 0)), "e0");
    EXPECT_EQ(node_text(yeptris_node_seq_at(seq, 1)), "e2");
    EXPECT_EQ(yeptris_node_detach(e1), YEPTRIS_ERROR_ARG); /* already detached */
    ASSERT_EQ(yeptris_node_seq_insert(seq, 1, e1), YEPTRIS_OK);
    EXPECT_EQ(node_text(yeptris_node_seq_at(seq, 1)), "e1");

    /* detach a mapping member: the PAIR leaves (both nodes unattached) */
    ASSERT_EQ(yeptris_node_detach(sv), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_map_count(root), 0u);
    EXPECT_EQ(yeptris_node_map_get(root, "items", 5), nullptr);
    EXPECT_EQ(yeptris_node_detach(sk), YEPTRIS_ERROR_ARG); /* detached with the pair */
    /* the detached pair re-attaches elsewhere under a pre-built key */
    YeptrisNode key2 = yeptris_node_new_scalar(doc, "again", 5, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add_node(root, key2, sv), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_map_count(root), 1u);
    EXPECT_NE(yeptris_node_map_get(root, "again", 5), nullptr);

    /* detach by KEY also removes the pair */
    YeptrisNode k3 = nullptr, v3 = nullptr;
    ASSERT_EQ(yeptris_node_map_at(root, 0, &k3, &v3), 0);
    ASSERT_EQ(yeptris_node_detach(k3), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_map_count(root), 0u);
    EXPECT_EQ(yeptris_node_map_get(root, "again", 5), nullptr);

    /* a document root has no parent; a never-attached node neither */
    EXPECT_EQ(yeptris_node_detach(root), YEPTRIS_ERROR_ARG);
    YeptrisNode loose = yeptris_node_new_scalar(doc, "loose", 5, YEPTRIS_STYLE_PLAIN);
    EXPECT_EQ(yeptris_node_detach(loose), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_node_detach(nullptr), YEPTRIS_ERROR_ARG);

    yeptris_document_free(doc);
}

TEST(Edit, ParsedLazyYamlEditsAndRoundTrips) {
    const std::string y = "name: alpha\n"
                          "items:\n"
                          "  - one\n"
                          "  - two\n"
                          "n: 1\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);

    /* materialize-on-edit: a builder call on the still-lazy parsed
     * document materializes its tree first */
    YeptrisNode extra = yeptris_node_new_scalar(doc, "9", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_NE(extra, nullptr);

    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);

    /* map_set: replace an existing key (same position), then append one */
    YeptrisNode beta = yeptris_node_new_scalar(doc, "beta", 4, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_set(root, "name", 4, beta), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_map_add(root, "extra", 5, extra), YEPTRIS_OK);

    /* set_scalar on a parsed scalar retypes it via the resolver */
    YeptrisNode nv = yeptris_node_map_get(root, "n", 1);
    ASSERT_NE(nv, nullptr);
    ASSERT_EQ(yeptris_node_set_scalar(nv, "7", 1, YEPTRIS_STYLE_PLAIN), YEPTRIS_OK);
    int64_t iv = 0;
    EXPECT_EQ(yeptris_node_int(nv, &iv), YEPTRIS_OK);
    EXPECT_EQ(iv, 7);

    /* seq_insert / seq_remove / detach on the parsed sequence */
    YeptrisNode items = yeptris_node_map_get(root, "items", 5);
    ASSERT_NE(items, nullptr);
    ASSERT_EQ(yeptris_node_seq_count(items), 2u);
    YeptrisNode zero = yeptris_node_new_scalar(doc, "zero", 4, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_seq_insert(items, 0, zero), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_seq_remove(items, 2), YEPTRIS_OK); /* drop "two" */
    YeptrisNode one = yeptris_node_seq_at(items, 1);
    ASSERT_NE(one, nullptr);
    ASSERT_EQ(yeptris_node_detach(one), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_seq_add(items, one), YEPTRIS_OK); /* move to the tail */

    /* the parsed node already in the tree is refused as a second link */
    YeptrisNode e0 = yeptris_node_seq_at(items, 0);
    ASSERT_NE(e0, nullptr);
    EXPECT_EQ(yeptris_node_seq_add(items, e0), YEPTRIS_ERROR_PARSE);

    /* re-emit keeps recorded styles and re-parses to the edited tree */
    std::string out = ser(doc);
    YeptrisStatus rst = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(out.data(), out.size(), &rst);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(rst, YEPTRIS_OK);
    YeptrisNode r2 = yeptris_document_root(back, 0);
    ASSERT_NE(r2, nullptr);
    EXPECT_EQ(node_text(yeptris_node_map_get(r2, "name", 4)), "beta");
    EXPECT_EQ(node_text(yeptris_node_map_get(r2, "extra", 5)), "9");
    EXPECT_EQ(yeptris_node_int(yeptris_node_map_get(r2, "n", 1), &iv), YEPTRIS_OK);
    EXPECT_EQ(iv, 7);
    YeptrisNode it2 = yeptris_node_map_get(r2, "items", 5);
    ASSERT_NE(it2, nullptr);
    ASSERT_EQ(yeptris_node_seq_count(it2), 2u);
    EXPECT_EQ(node_text(yeptris_node_seq_at(it2, 0)), "zero");
    EXPECT_EQ(node_text(yeptris_node_seq_at(it2, 1)), "one");
    yeptris_document_free(back);
    yeptris_document_free(doc);
}

TEST(Edit, ParsedLazyJsonDocEditsAndReserializes) {
    const std::string j = "{\"a\":1,\"b\":[1,2],\"c\":\"x\"}";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_json(j.data(), j.size(), &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);

    /* editing the lazy JSON-tape document materializes on first touch */
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    YeptrisNode a = yeptris_node_map_get(root, "a", 1);
    ASSERT_NE(a, nullptr);
    ASSERT_EQ(yeptris_node_set_scalar(a, "42", 2, YEPTRIS_STYLE_PLAIN), YEPTRIS_OK);
    YeptrisNode c = yeptris_node_map_get(root, "c", 1);
    ASSERT_NE(c, nullptr);
    ASSERT_EQ(yeptris_node_set_scalar(c, "y", 1, YEPTRIS_STYLE_DOUBLE_QUOTED), YEPTRIS_OK);
    YeptrisNode b = yeptris_node_map_get(root, "b", 1);
    ASSERT_NE(b, nullptr);
    YeptrisNode five = yeptris_node_new_scalar(doc, "5", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_seq_insert(b, 1, five), YEPTRIS_OK);
    YeptrisNode added = yeptris_node_new_scalar(doc, "true", 4, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add(root, "d", 1, added), YEPTRIS_OK);

    std::string out = ser_json(doc);
    YeptrisStatus rst = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse_json(out.data(), out.size(), &rst);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(rst, YEPTRIS_OK);
    YeptrisNode r2 = yeptris_document_root(back, 0);
    ASSERT_NE(r2, nullptr);
    int64_t iv = 0;
    EXPECT_EQ(yeptris_node_int(yeptris_node_map_get(r2, "a", 1), &iv), YEPTRIS_OK);
    EXPECT_EQ(iv, 42);
    EXPECT_EQ(node_text(yeptris_node_map_get(r2, "c", 1)), "y");
    YeptrisNode b2 = yeptris_node_map_get(r2, "b", 1);
    ASSERT_NE(b2, nullptr);
    ASSERT_EQ(yeptris_node_seq_count(b2), 3u);
    EXPECT_EQ(yeptris_node_int(yeptris_node_seq_at(b2, 1), &iv), YEPTRIS_OK);
    EXPECT_EQ(iv, 5);
    int bl = 0;
    EXPECT_EQ(yeptris_node_bool(yeptris_node_map_get(r2, "d", 1), &bl), YEPTRIS_OK);
    EXPECT_EQ(bl, 1);
    yeptris_document_free(back);
    yeptris_document_free(doc);
}

TEST(Edit, ParsedAnchorsAndAliasesSurviveEdits) {
    const std::string y = "a: &anchor value\n"
                          "b: *anchor\n"
                          "other: keep\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    YeptrisNode av = yeptris_node_map_get(root, "a", 1);
    YeptrisNode bv = yeptris_node_map_get(root, "b", 1);
    ASSERT_NE(av, nullptr);
    ASSERT_NE(bv, nullptr);
    ASSERT_EQ(yeptris_node_kind(bv), YEPTRIS_NODE_ALIAS);
    YeptrisNode target = yeptris_node_alias_target(bv);
    ASSERT_NE(target, nullptr);
    EXPECT_EQ(yeptris_node_id(target), yeptris_node_id(av));

    /* editing the anchored scalar keeps the anchor on the same node id
     * and the alias pointing at it */
    ASSERT_EQ(yeptris_node_set_scalar(av, "changed", 7, YEPTRIS_STYLE_PLAIN), YEPTRIS_OK);
    size_t alen = 0;
    const char* an = yeptris_node_anchor(av, &alen);
    ASSERT_NE(an, nullptr);
    EXPECT_EQ(std::string(an, alen), "anchor");
    YeptrisNode target2 = yeptris_node_alias_target(bv);
    ASSERT_NE(target2, nullptr);
    EXPECT_EQ(yeptris_node_id(target2), yeptris_node_id(av));
    EXPECT_EQ(node_text(target2), "changed");

    /* detach + re-attach the anchored pair under a new key: the anchor
     * rides the node and the alias stays valid in the emitted YAML
     * (the anchored pair re-enters before the alias pair — an alias
     * must follow its anchor in document order) */
    YeptrisNode key_a = nullptr, val_a = nullptr;
    ASSERT_EQ(yeptris_node_map_at(root, 0, &key_a, &val_a), 0);
    EXPECT_EQ(yeptris_node_id(val_a), yeptris_node_id(av));
    YeptrisNode key_b = nullptr, val_b = nullptr;
    ASSERT_EQ(yeptris_node_map_at(root, 1, &key_b, &val_b), 0);
    EXPECT_EQ(yeptris_node_id(val_b), yeptris_node_id(bv));
    ASSERT_EQ(yeptris_node_detach(val_a), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_detach(val_b), YEPTRIS_OK);
    YeptrisNode key_c = yeptris_node_new_scalar(doc, "c", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add_node(root, key_c, val_a), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_map_add_node(root, key_b, val_b), YEPTRIS_OK);

    std::string out = ser(doc);
    YeptrisStatus rst = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(out.data(), out.size(), &rst);
    ASSERT_NE(back, nullptr) << out;
    EXPECT_EQ(rst, YEPTRIS_OK);
    YeptrisNode r2 = yeptris_document_root(back, 0);
    ASSERT_NE(r2, nullptr);
    YeptrisNode c2 = yeptris_node_map_get(r2, "c", 1);
    ASSERT_NE(c2, nullptr);
    EXPECT_EQ(node_text(c2), "changed");
    size_t alen2 = 0;
    const char* an2 = yeptris_node_anchor(c2, &alen2);
    ASSERT_NE(an2, nullptr);
    EXPECT_EQ(std::string(an2, alen2), "anchor");
    YeptrisNode b2 = yeptris_node_map_get(r2, "b", 1);
    ASSERT_NE(b2, nullptr);
    EXPECT_EQ(yeptris_node_kind(b2), YEPTRIS_NODE_ALIAS);
    YeptrisNode target3 = yeptris_node_alias_target(b2);
    ASSERT_NE(target3, nullptr);
    EXPECT_EQ(yeptris_node_id(target3), yeptris_node_id(c2));
    yeptris_document_free(back);
    yeptris_document_free(doc);
}
