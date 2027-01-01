/* test_emit.cpp — emitter contracts (TODO.impl/13): exact sizing
 * (serialize_into with NULL/short buffers), canonical shapes, roundtrip
 * stability on hand vectors. The corpus-wide gate is
 * test_emit_roundtrip. */

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include <yeptris.h>

#include <yeptris/json.h>

#include "scan/scan.h" /* the emit-side fact predicates (#1881's SSOT pin) */

namespace {

std::string ser(YeptrisDocument d) {
    size_t len = 0;
    char* s = yeptris_serialize(d, &len);
    std::string out(s ? s : "", s ? len : 0);
    free(s);
    return out;
}

std::string roundtrip(const char* in) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(in, strlen(in), &st);
    EXPECT_EQ(st, YEPTRIS_OK);
    if (d == nullptr) {
        return "(parse-failed)";
    }
    std::string s1 = ser(d);
    yeptris_document_free(d);
    return s1;
}

} // namespace

TEST(Emit, BlockShapes) {
    EXPECT_EQ(roundtrip("a: 1\nb: two\n"), "a: 1\nb: two\n");
    EXPECT_EQ(roundtrip("- x\n- y\n"), "- x\n- y\n");
    EXPECT_EQ(roundtrip("k:\n  nested: v\n"), "k:\n  nested: v\n");
    EXPECT_EQ(roundtrip("- a: 1\n  b: 2\n"), "- a: 1\n  b: 2\n");
    EXPECT_EQ(roundtrip("a:\n  - 1\n  - 2\n"), "a:\n- 1\n- 2\n");
    EXPECT_EQ(roundtrip("empty: {}\nlist: []\n"), "empty: {}\nlist: []\n");
}

TEST(Emit, ExplicitDocStartOption) {
    YeptrisStatus st = YEPTRIS_OK; /* parse leaves st untouched on success */
    YeptrisDocument doc = yeptris_parse("version: 1.2.3\n", 15, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);

    /* default (fidelity mode): a single document is bare */
    size_t len = 0;
    char* out = yeptris_serialize(doc, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "version: 1.2.3\n");
    free(out);

    /* the option carries the leading marker (Psych implicit=false) */
    yeptris_emit_options opts = {sizeof(opts), 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "---\nversion: 1.2.3\n");
    free(out);
    yeptris_document_free(doc);

    /* libyaml parity: a scalar root rides the marker line */
    st = YEPTRIS_OK;
    doc = yeptris_parse("42\n", 3, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "--- 42\n");
    free(out);
    yeptris_document_free(doc);

    /* size-versioned: a caller with the OLD struct size keeps the
     * implicit behavior even with garbage past its fields */
    st = YEPTRIS_OK;
    doc = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    yeptris_emit_options old_shape = {
        4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}; /* too small: the option fields are unread */
    out = yeptris_serialize_ex(doc, &old_shape, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "a: 1\n");
    free(out);
    yeptris_document_free(doc);
}

TEST(Emit, OldStructFieldsStayLive) {
    /* the #909 lesson, pinned: EVERY option field reads behind its own
     * offsetof gate — never the whole struct's sizeof. When best_indent
     * /block_fold grew the struct to 24 bytes, a `size >= sizeof` gate
     * orphaned the ORIGINAL fields for 16-byte callers (the Ruby
     * binding): best_width fell back to 80 and canonical fell off. */
    YeptrisStatus st = YEPTRIS_OK;
    std::string src = "a: [";
    for (int i = 0; i < 30; i++) {
        src += i == 0 ? "1" : ", 1";
    }
    src += "]\n";
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);

    /* the pre-#909 struct: size covers only size/canonical/best_width/
     * explicit_doc_start — best_width=30 MUST still fold the flow */
    yeptris_emit_options old_shape = {16, 0, 30, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    size_t len = 0;
    char* out = yeptris_serialize_ex(doc, &old_shape, &len);
    ASSERT_NE(out, nullptr);
    {
        const std::string text(out, len);
        size_t longest = 0, start = 0;
        for (size_t i = 0; i <= text.size(); i++) {
            if (i == text.size() || text[i] == '\n') {
                longest = longest > i - start ? longest : i - start;
                start = i + 1;
            }
        }
        EXPECT_LT(longest, 40u) << text; /* folded at ~30, not the 80 default */
    }
    free(out);

    /* the full struct still folds (the versioned fields ride too) */
    yeptris_emit_options full = {sizeof(yeptris_emit_options), 0, 30, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0};
    out = yeptris_serialize_ex(doc, &full, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_NE(std::string(out, len).find("\n    1"), std::string::npos);
    free(out);
    yeptris_document_free(doc);
}

TEST(Emit, FlowPreserved) {
    EXPECT_EQ(roundtrip("a: [1, 2, 3]\n"), "a: [1, 2, 3]\n");
    EXPECT_EQ(roundtrip("m: {x: 1, y: 2}\n"), "m: {x: 1, y: 2}\n");
}

TEST(Emit, QuotedAndEscapes) {
    EXPECT_EQ(roundtrip("a: \"dq\"\n"), "a: \"dq\"\n");
    EXPECT_EQ(roundtrip("a: 'sq'\n"), "a: 'sq'\n");
    EXPECT_EQ(roundtrip("a: \"tab\\there\"\n"), "a: \"tab\\there\"\n");
    EXPECT_EQ(roundtrip("a: 'it''s'\n"), "a: 'it''s'\n");
}

TEST(Emit, NelEscapesAsBackslashN) {
    /* the nightly fuzz_roundtrip byte-instability trap (2026-10-08),
     * input "\"1 \\N\"": U+0085 (NEL) is a BREAK in YAML — emitted raw,
     * every re-parse folded it and each round drifted. The emitter
     * escapes it as \\N (byte-length-equal to the UTF-8 pair, so the
     * one-pass sizing stays exact), plain-safe rejects it, and
     * literal/folded route to double-quoted. Byte parity with Psych
     * (Psych.dump("a\u{85}b") == "--- \"a\\Nb\"\n"). */
    const char* in[] = {"\"1 \\N\"\n", "\"\\N\"\n", "\"a\\Nb\"\n"};
    for (const char* y : in) {
        EXPECT_EQ(roundtrip(y), y) << y;
    }
    /* the lone \\x85 spelling canonicalizes to \\N */
    EXPECT_EQ(roundtrip("\"\\x85\"\n"), "\"\\N\"\n");
    /* a plain NEL value never goes plain or block */
    const char* raw = "a: \"b\\Nc\"\n";
    EXPECT_EQ(roundtrip(raw), raw);
}

TEST(Emit, LsPsEscapeAsBackslashLP) {
    /* the nightly fuzz_roundtrip byte-instability catch (2026-10-08,
     * input ";\\P"): U+2028/U+2029 are libyaml breaks — raw, every
     * re-parse folds them. The emitter escapes them as \\L/\\P
     * (byte parity with Psych). */
    EXPECT_EQ(roundtrip("\";\\P\"\n"), "\";\\P\"\n");
    EXPECT_EQ(roundtrip("\"a\\Lb\"\n"), "\"a\\Lb\"\n");
    EXPECT_EQ(roundtrip("\"\\P\"\n"), "\"\\P\"\n");
    EXPECT_EQ(roundtrip("\"\\L\"\n"), "\"\\L\"\n");
}

TEST(Emit, LiteralBlocks) {
    /* libyaml's indicator rules (#290 family 4): the explicit indent
     * only when the first body line starts with a space or is blank */
    EXPECT_EQ(roundtrip("a: |\n  one\n  two\n"), "a: |\n  one\n  two\n");
    EXPECT_EQ(roundtrip("a: |-\n  strip\n"), "a: strip\n");
    EXPECT_EQ(roundtrip("a: |+\n  keep\n\n"), "a: |+\n  keep\n\n");
    EXPECT_EQ(roundtrip("a: |\n  one\n\n  two\n"), "a: |\n  one\n\n  two\n");
    EXPECT_EQ(roundtrip("a: |2\n   deep\n  flat\n"), "a: |2\n   deep\n  flat\n");
}

TEST(Emit, BuiltNullsRideBare) {
    /* libyaml's null rendering (#290): an empty plain scalar value
     * rides the key with no trailing space; a null seq item is a
     * bare dash; an explicitly-empty block scalar stays "" */
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_map_add(root, "z", 1,
                                   yeptris_node_new_scalar(doc, "", 0, YEPTRIS_STYLE_PLAIN)),
              YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_map_add(root, "s", 1,
                                   yeptris_node_new_scalar(doc, "", 0, YEPTRIS_STYLE_LITERAL)),
              YEPTRIS_OK);
    size_t len = 0;
    char* out = yeptris_serialize(doc, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "z:\ns: \"\"\n");
    free(out);
    yeptris_document_free(doc);

    doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode seq = yeptris_node_new_sequence(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, seq), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_seq_add(seq, yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN)),
              YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_seq_add(seq, yeptris_node_new_scalar(doc, "", 0, YEPTRIS_STYLE_PLAIN)),
              YEPTRIS_OK);
    len = 0;
    out = yeptris_serialize(doc, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "- 1\n-\n");
    free(out);
    yeptris_document_free(doc);
}

TEST(Emit, AnchorsAndAliases) {
    EXPECT_EQ(roundtrip("a: &x 1\nb: *x\n"), "a: &x 1\nb: *x\n");
    EXPECT_EQ(roundtrip("a:\n  &s\n  - 1\n"), "a: &s\n- 1\n");
}

TEST(Emit, MultiDoc) {
    EXPECT_EQ(roundtrip("a: 1\n---\nb: 2\n"), "---\na: 1\n---\nb: 2\n");
}

TEST(Emit, TagsPreserved) {
    EXPECT_EQ(roundtrip("- !!str 5\n"), "- !!str 5\n");
    EXPECT_EQ(roundtrip("!!map\na: 1\n"), "!!map\na: 1\n");
}

TEST(Emit, UnsafePlainFallsBack) {
    EXPECT_EQ(roundtrip("a: \"1: 2\"\n"), "a: \"1: 2\"\n");
    EXPECT_EQ(roundtrip("a: \" leading\"\n"), "a: \" leading\"\n");
}

TEST(Emit, BuiltEmptyCollectionsRideTheKeyLine) {
    /* v0.5.1 regression: an empty built sequence under a mapping key
     * took the seq-at-key-column path and emitted a bare [] on the
     * next line at the mapping's own column — invalid YAML (pyyaml
     * rejects it; yeptris's own loader was lenient). Empty
     * collections ride the key line flow, libyaml's form. */
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_map_add(root, "empty_list", 10, yeptris_node_new_sequence(doc)),
              YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_map_add(root, "empty_map", 9, yeptris_node_new_mapping(doc)),
              YEPTRIS_OK);
    size_t len = 0;
    char* out = yeptris_serialize(doc, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "empty_list: []\nempty_map: {}\n");
    free(out);
    yeptris_document_free(doc);
}

TEST(Emit, SizingIsExact) {
    const char* y = "a: [1, 2, {b: c}]\nlit: |\n  text\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t need = yeptris_serialize_into(d, NULL, 0);
    EXPECT_GT(need, 0u);
    std::string buf(need + 1, '\0');
    size_t wrote = yeptris_serialize_into(d, &buf[0], need);
    EXPECT_EQ(wrote, need);
    EXPECT_EQ(buf[need], '\0');
    /* short buffer: nothing written, need returned */
    EXPECT_EQ(yeptris_serialize_into(d, &buf[0], need - 1), need);
    yeptris_document_free(d);
}

/* #352: the trusted route is ONE pass — bytes identical to the
 * allocating serializer, and an undersized cap reports the exact size
 * the retry needs (the retry writes identical bytes). */
static void trusted_matches_serialize(const char* y) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t ref_len = 0;
    char* ref = yeptris_serialize(d, &ref_len);
    ASSERT_EQ(ref == nullptr, ref_len == 0);
    std::vector<char> buf(ref_len + 2, 'Z');
    size_t wrote = yeptris_serialize_into_trusted(d, NULL, &buf[0], ref_len + 1);
    ASSERT_EQ(wrote, ref_len);
    if (ref != nullptr) {
        EXPECT_EQ(memcmp(&buf[0], ref, ref_len), 0);
    }
    EXPECT_EQ(buf[ref_len + 1], 'Z');
    free(ref);
    yeptris_document_free(d);
}

TEST(Emit, TrustedMatchesSerialize) {
    const char* cases[] = {
        "a: [1, 2, {b: c}]\nlit: |\n  text\n", "a: &x {k: v}\nb: *x\n", "---\na: 1\n---\nb: 2\n",
        "a: >\n  fold me\n  please\n",         "key: h\xc3\xa9llo\n",   "",
    };
    for (const char* y : cases) {
        trusted_matches_serialize(y);
    }
}

TEST(Emit, TrustedOversizeReportsExactNeedAndRetryMatches) {
    const char* y = "a: [1, 2, {b: c}]\nlit: |\n  text\nanchor: &x val\nref: *x\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t ref_len = 0;
    char* ref = yeptris_serialize(d, &ref_len);
    ASSERT_NE(ref, nullptr);
    size_t need = yeptris_serialize_into(d, NULL, 0);
    EXPECT_EQ(need, ref_len);
    /* undersized: ret >= cap reports the exact need. The block is EXACTLY
     * need bytes (#1876): the document needs need + 1 with its terminator,
     * so this cap is undersized by one — under ASan a write at or past
     * buf + cap is a report, which a need + 2 vector could never see. */
    std::vector<char> buf(need + 1, 'Z');
    size_t ret = yeptris_serialize_into_trusted(d, NULL, &buf[0], need);
    EXPECT_EQ(ret, need);
    EXPECT_EQ(buf[need], 'Z'); /* the terminator never lands past cap */
    /* the retry writes identical bytes */
    size_t wrote = yeptris_serialize_into_trusted(d, NULL, &buf[0], ret + 1);
    EXPECT_EQ(wrote, ref_len);
    EXPECT_EQ(memcmp(&buf[0], ref, ref_len), 0);
    EXPECT_EQ(buf[need], '\0');
    free(ref);
    yeptris_document_free(d);
}

/* ---- #1876: the bounded law in EVERY write primitive -------------------- */

/* An EXACT cap-byte heap block, filled with a byte no YAML face emits:
 * under ASan one write at or past its end is a report, and the first
 * sentinel byte left measures how much of the document actually landed
 * (the partial output must be a PREFIX of the whole, never a splice). */
namespace {

struct ExactBuf {
    char* p;
    size_t cap;
    explicit ExactBuf(size_t n) : p((char*)malloc(n)), cap(n) {
        memset(p, 0xAA, n); /* int 170: every byte becomes the sentinel */
    }
    ~ExactBuf() {
        free(p);
    }
    ExactBuf(const ExactBuf&) = delete;
    ExactBuf& operator=(const ExactBuf&) = delete;
    /* the bytes the writer landed: everything before the first sentinel */
    size_t written() const {
        size_t k = 0;
        while (k < cap && (unsigned char)p[k] != 0xAAu) {
            k++;
        }
        return k;
    }
};

const char* const kBoundedDocs[] = {
    /* the flow segment assembler: seg_flush hands the whole line to
     * wr_put_raw — the shape the guard-page probe faulted on */
    "{\"glued\": [1, 2, 3], \"k\": \"v\"}\n",
    "a: [1, 2, {b: c}]\nb: [[x, {y: [z]}]]\n",
    "a: [aaaaaaaaaa, bbbbbbbbbb, cccccccccc, dddddddddd, eeeeeeeeee]\n",
    /* the fused block member and the sequence item line (fused_room) */
    "k: a very long scalar value that the fused member write carries\n",
    "- one\n- two\n- three\n- four\n- five\n- six\n",
    /* the quoted writers: emit_dq / emit_sq through wr_byte and wr_put */
    "k: \"quoted: with, indicators\"\ns: 'single quoted'\n",
    /* block scalars, indent, anchors, aliases, tags, explicit markers */
    "lit: |\n  line one\n  line two\nfold: >\n  folded text\n  runs on\n",
    "anchor: &x value\nref: *x\ntag: !!str tagged\n",
    "---\na: 1\n---\nb: [2, 3]\n",
    /* deep nesting: the indent is most of the output */
    "a:\n  b:\n    c:\n      d:\n        e:\n          f: leaf\n",
    /* the smallest document, and one that fits in a handful of bytes */
    "k: v\n",
};

/* One document through every cap the contract names: the overflow must
 * stop AT cap, report the exact total, leave a prefix behind, and the
 * retry with cap >= ret + 1 must write the one-pass route's bytes. */
void bounded_law_holds(const char* y) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(d, nullptr);
    size_t ref_len = 0;
    char* ref = yeptris_serialize(d, &ref_len);
    ASSERT_NE(ref, nullptr);
    ASSERT_GT(ref_len, 1u);
    size_t need = yeptris_serialize_into(d, nullptr, 0);
    ASSERT_EQ(need, ref_len);

    std::vector<size_t> caps;
    caps.push_back(need / 2);
    caps.push_back(need - 1);
    caps.push_back(need);
    for (size_t c = 1; c <= 8 && c < need + 1; c++) {
        caps.push_back(c);
    }
    for (size_t cap : caps) {
        if (cap == 0 || cap > need) {
            continue;
        }
        ExactBuf b(cap);
        size_t ret = yeptris_serialize_into_trusted(d, nullptr, b.p, cap);
        /* the exact total, and the report that it did not fit */
        EXPECT_EQ(ret, need) << "cap=" << cap << " doc=" << y;
        EXPECT_GE(ret, cap) << "cap=" << cap << " doc=" << y;
        EXPECT_LT(b.written(), cap) << "cap=" << cap << " doc=" << y;
        /* a PREFIX of the full output: the bytes that landed are the
         * reference's own first bytes, in order, and nothing else */
        size_t k = b.written();
        EXPECT_EQ(memcmp(b.p, ref, k), 0) << "cap=" << cap << " doc=" << y;
    }
    /* the retry: cap >= ret + 1 writes the one-pass route's bytes and the
     * terminator at buf[ret] */
    {
        ExactBuf b(need + 1);
        size_t wrote = yeptris_serialize_into_trusted(d, nullptr, b.p, need + 1);
        EXPECT_EQ(wrote, need) << "doc=" << y;
        EXPECT_LT(wrote, need + 1);
        EXPECT_EQ(memcmp(b.p, ref, need), 0) << "doc=" << y;
        EXPECT_EQ(b.p[need], '\0') << "doc=" << y;
    }
    free(ref);
    yeptris_document_free(d);
}

} // namespace

TEST(Emit, TrustedBoundedLawHoldsInEveryPrimitive) {
    for (const char* y : kBoundedDocs) {
        bounded_law_holds(y);
    }
}

/* The builder path reaches the same primitives with no parse in the way:
 * a document built through the API, serialized into an undersized buffer. */
TEST(Emit, TrustedBoundedLawHoldsForBuiltDocuments) {
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode seq = yeptris_node_new_sequence(doc);
    for (int i = 0; i < 12; i++) {
        std::string v = "member number " + std::to_string(i);
        ASSERT_EQ(yeptris_node_seq_add(
                      seq, yeptris_node_new_scalar(doc, v.data(), v.size(), YEPTRIS_STYLE_PLAIN)),
                  YEPTRIS_OK);
    }
    ASSERT_EQ(yeptris_node_map_add_node(
                  root, yeptris_node_new_scalar(doc, "list", 4, YEPTRIS_STYLE_PLAIN), seq),
              YEPTRIS_OK);
    ASSERT_EQ(yeptris_node_map_add(root, "k", 1,
                                   yeptris_node_new_scalar(doc, "v", 1, YEPTRIS_STYLE_PLAIN)),
              YEPTRIS_OK);
    size_t ref_len = 0;
    char* ref = yeptris_serialize(doc, &ref_len);
    ASSERT_NE(ref, nullptr);
    ASSERT_GT(ref_len, 1u);
    size_t need = yeptris_serialize_into(doc, nullptr, 0);
    ASSERT_EQ(need, ref_len);
    for (size_t cap = 1; cap <= need; cap++) {
        ExactBuf b(cap);
        size_t ret = yeptris_serialize_into_trusted(doc, nullptr, b.p, cap);
        EXPECT_EQ(ret, need) << "cap=" << cap;
        EXPECT_EQ(memcmp(b.p, ref, b.written()), 0) << "cap=" << cap;
    }
    free(ref);
    yeptris_document_free(doc);
}

/* The sized-buffer form's own contract (the audit #1876 asked for): a cap
 * too small for the document writes NOTHING and returns the needed size —
 * the route serializes into a document-owned scratch and crosses the
 * bytes only when the caller's buffer holds them. */
TEST(Emit, SerializeIntoNeverTouchesAnUndersizedBuffer) {
    for (const char* y : kBoundedDocs) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(d, nullptr);
        size_t need = yeptris_serialize_into(d, nullptr, 0);
        ASSERT_GT(need, 1u);
        for (size_t cap = 1; cap <= need && cap <= 24; cap++) {
            ExactBuf b(cap);
            size_t ret = yeptris_serialize_into(d, b.p, cap);
            EXPECT_EQ(ret, need) << "cap=" << cap << " doc=" << y;
            EXPECT_EQ(b.written(), 0u) << "cap=" << cap << " doc=" << y;
        }
        /* the fit: cap == need + 1 writes the document and its terminator */
        ExactBuf b(need + 1);
        size_t wrote = yeptris_serialize_into(d, b.p, need + 1);
        EXPECT_EQ(wrote, need) << "doc=" << y;
        EXPECT_EQ(b.p[need], '\0') << "doc=" << y;
        yeptris_document_free(d);
    }
}

/* The streaming route against the same law lives with the other stream
 * contracts (EmitStream.WiderThanTheWindowScalarsChunkInsideIt, below):
 * its window is the writer's own, and a scalar wider than the window
 * must CHUNK (wr_put_raw's window-sized pieces with a flush between)
 * rather than ride past it. */

/* ---- #1877: the printable table is the one source of truth ------------- */

namespace {

/* The UTF-8 spelling of a code point (the builder takes bytes). */
std::string utf8(uint32_t cp) {
    std::string out;
    if (cp < 0x80u) {
        out += (char)cp;
    } else if (cp < 0x800u) {
        out += (char)(0xC0u | (cp >> 6));
        out += (char)(0x80u | (cp & 0x3Fu));
    } else if (cp < 0x10000u) {
        out += (char)(0xE0u | (cp >> 12));
        out += (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out += (char)(0x80u | (cp & 0x3Fu));
    } else {
        out += (char)(0xF0u | (cp >> 18));
        out += (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out += (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out += (char)(0x80u | (cp & 0x3Fu));
    }
    return out;
}

/* Every code point OUTSIDE c-printable (YAML 1.2.2 [1]) that a scalar value
 * can carry as a well-formed UTF-8 sequence, with the boundaries of each
 * excluded range: the C0 controls other than TAB/LF/CR, DEL, and the C1
 * controls other than NEL. */
const uint32_t kNotPrintable[] = {
    0x00, 0x01, 0x08, 0x0B, 0x0C, 0x1F, /* C0 save TAB/LF/CR */
    0x7F,                               /* DEL: outside [#x20-#x7E] */
    0x80, 0x84, 0x86, 0x90, 0x99, 0x9F, /* C1 save NEL */
};

/* The printable neighbours: what the emitter must NOT start quoting.
 * CR is absent ON PURPOSE: c-printable includes it, but it is a line
 * break too (b-break ::= CR | LF | CRLF), so it has its own class — the
 * #1881 matrix below pins that every requested style escapes it. */
const uint32_t kPrintable[] = {
    0x09,    0x0A,    0x20, 0x7E, /* TAB, LF, space, tilde */
    0x85,    0xA0,                /* NEL and NBSP: printable, NEL still escapes */
    0x7FF,   0x800,               /* the 2/3-byte boundary */
    0xFFFD,                       /* the last printable of the BMP */
    0x10000, 0x1F600,             /* astral */
};

const struct {
    YeptrisScalarStyle style;
    const char* name;
} kStyles[] = {
    {YEPTRIS_STYLE_PLAIN, "plain"},          {YEPTRIS_STYLE_SINGLE_QUOTED, "single"},
    {YEPTRIS_STYLE_DOUBLE_QUOTED, "double"}, {YEPTRIS_STYLE_LITERAL, "literal"},
    {YEPTRIS_STYLE_FOLDED, "folded"},
};

/* Build a value carrying `cp` as a scalar, serialize, re-parse through yeptris
 * itself and compare the value that comes back. `shape` places the code point
 * INSIDE the value, at its HEAD and at its TAIL — the tail is its own case:
 * a pair-shaped scan bound stops one byte short of the end, which is exactly
 * where a trailing DEL hides. `as_key` puts it in the key position. */
void built_scalar_roundtrips(uint32_t cp, YeptrisScalarStyle style, int as_key, int shape,
                             std::string* emitted) {
    const std::string e = utf8(cp);
    const std::string v = shape == 0 ? ("a" + e + "b") : (shape == 1 ? (e + "b") : ("a" + e));
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    YeptrisNode s = yeptris_node_new_scalar(doc, v.data(), v.size(), style);
    ASSERT_NE(s, nullptr);
    if (as_key) {
        ASSERT_EQ(yeptris_node_map_add_node(
                      root, s, yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN)),
                  YEPTRIS_OK);
    } else {
        ASSERT_EQ(yeptris_node_map_add(root, "k", 1, s), YEPTRIS_OK);
    }
    size_t len = 0;
    char* out = yeptris_serialize(doc, &len);
    ASSERT_NE(out, nullptr);
    *emitted = std::string(out, len);
    /* the emitted document must be one yeptris itself accepts: the parser is
     * the stricter side, and the emitter may never write what it rejects */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(out, len, &st);
    ASSERT_EQ(st, YEPTRIS_OK) << "U+" << std::hex << cp << std::dec << " shape=" << shape
                              << " re-parse";
    ASSERT_NE(back, nullptr);
    YeptrisNode broot = yeptris_document_root(back, 0);
    ASSERT_NE(broot, nullptr);
    YeptrisNode got = nullptr;
    if (as_key) {
        YeptrisNode val = nullptr;
        ASSERT_EQ(yeptris_node_map_at(broot, 0, &got, &val), 0);
    } else {
        got = yeptris_node_map_get(broot, "k", 1);
        ASSERT_NE(got, nullptr);
    }
    size_t glen = 0;
    const char* gp = yeptris_node_value(got, &glen);
    ASSERT_NE(gp, nullptr);
    EXPECT_EQ(std::string(gp, glen), v)
        << "U+" << std::hex << cp << std::dec << " shape=" << shape << " value";
    yeptris_document_free(back);
    free(out);
    yeptris_document_free(doc);
}

} // namespace

/* The acceptance matrix: for every code point that is not c-printable, a
 * builder-made scalar is emitted in a style that re-parses to the same value
 * — double-quoted with the correct escape, never the raw bytes — for every
 * requested style, in the key position too, and with the code point inside,
 * leading and trailing the value. */
TEST(Emit, NonPrintableBuilderScalarRoundTrips) {
    for (size_t c = 0; c < sizeof kNotPrintable / sizeof kNotPrintable[0]; c++) {
        for (size_t s = 0; s < sizeof kStyles / sizeof kStyles[0]; s++) {
            for (int as_key = 0; as_key <= 1; as_key++) {
                for (int shape = 0; shape <= 2; shape++) {
                    const uint32_t cp = kNotPrintable[c];
                    const std::string e = utf8(cp);
                    const std::string v =
                        shape == 0 ? ("a" + e + "b") : (shape == 1 ? (e + "b") : ("a" + e));
                    std::string out;
                    built_scalar_roundtrips(cp, kStyles[s].style, as_key, shape, &out);
                    ASSERT_FALSE(out.empty());
                    /* the raw code point may not ride the document: only its
                     * double-quoted escape re-parses */
                    EXPECT_EQ(out.find(v), std::string::npos)
                        << "U+" << std::hex << cp << std::dec << " " << kStyles[s].name
                        << (as_key ? " key" : " value") << " shape=" << shape << " emitted [" << out
                        << "]";
                    EXPECT_NE(out.find('"'), std::string::npos)
                        << "U+" << std::hex << cp << std::dec << " " << kStyles[s].name
                        << (as_key ? " key" : " value") << " shape=" << shape << " emitted [" << out
                        << "]";
                }
            }
        }
    }
}

/* The printable side of the table: nothing here may change spelling. */
TEST(Emit, PrintableBuilderScalarRoundTrips) {
    for (size_t c = 0; c < sizeof kPrintable / sizeof kPrintable[0]; c++) {
        for (size_t s = 0; s < sizeof kStyles / sizeof kStyles[0]; s++) {
            for (int as_key = 0; as_key <= 1; as_key++) {
                for (int shape = 0; shape <= 2; shape++) {
                    std::string out;
                    built_scalar_roundtrips(kPrintable[c], kStyles[s].style, as_key, shape, &out);
                    ASSERT_FALSE(out.empty());
                }
            }
        }
    }
}

/* The PARSED side is untouched: a quoted scalar carrying those escapes keeps
 * its recorded style and its bytes through parse -> serialize. */
TEST(Emit, ParsedEscapeScalarsKeepTheirSpelling) {
    const char* cases[] = {
        "\"a\\x7Fb\"\n", "\"a\\x99b\"\n",   "\"a\\x01b\"\n",
        "\"a\\Nb\"\n",   "\"a\\u00A0b\"\n", "\"a\\U0001F600b\"\n",
    };
    for (const char* y : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << y;
        ASSERT_NE(d, nullptr) << y;
        size_t len = 0;
        char* out = yeptris_serialize(d, &len);
        ASSERT_NE(out, nullptr) << y;
        /* a double-quoted scalar stays double-quoted, and the value rides */
        EXPECT_EQ(out[0], '"') << y;
        EXPECT_EQ(std::string(out, len).back(), '\n') << y;
        YeptrisNode root = yeptris_document_root(d, 0);
        ASSERT_NE(root, nullptr);
        size_t vlen = 0;
        const char* vp = yeptris_node_value(root, &vlen);
        ASSERT_NE(vp, nullptr);
        /* re-parse the emitted form: the same value comes back */
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument back = yeptris_parse(out, len, &st2);
        ASSERT_EQ(st2, YEPTRIS_OK) << y;
        ASSERT_NE(back, nullptr) << y;
        YeptrisNode broot = yeptris_document_root(back, 0);
        ASSERT_NE(broot, nullptr);
        size_t blen2 = 0;
        const char* bp = yeptris_node_value(broot, &blen2);
        ASSERT_NE(bp, nullptr);
        EXPECT_EQ(std::string(bp, blen2), std::string(vp, vlen)) << y;
        yeptris_document_free(back);
        free(out);
        yeptris_document_free(d);
    }
}

/* The flow assembler's side of the same law: a parsed flow collection whose
 * values carry ESCAPED non-printables must keep them escaped. The assembler's
 * token classes already decline every such byte (k_flow_tok has 0x7F and the
 * whole high half as no-class), so the members fall to the general walk and
 * its DQ route — this pins that they do. */
TEST(Emit, ParsedFlowNonPrintablesStayEscaped) {
    const char* cases[] = {
        "[\"a\\x7Fb\", \"a\\x99b\"]\n",
        "{k: \"a\\x01b\", j: \"a\\x9Fb\"}\n",
        "[\"a\\Nb\", {inner: \"a\\x0Bb\"}]\n",
    };
    for (const char* y : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << y;
        ASSERT_NE(d, nullptr) << y;
        size_t len = 0;
        char* out = yeptris_serialize(d, &len);
        ASSERT_NE(out, nullptr) << y;
        const std::string s1(out, len);
        /* the escapes survive (the emitter spells each code point its own
         * way — \v for U+000B, \N for NEL, \xNN for the rest), so the
         * document re-parses and the next render is byte-identical */
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument back = yeptris_parse(out, len, &st2);
        ASSERT_EQ(st2, YEPTRIS_OK) << y << " -> [" << s1 << "]";
        ASSERT_NE(back, nullptr) << y;
        size_t len2 = 0;
        char* out2 = yeptris_serialize(back, &len2);
        ASSERT_NE(out2, nullptr) << y;
        EXPECT_EQ(std::string(out2, len2), s1) << y;
        free(out2);
        yeptris_document_free(back);
        free(out);
        yeptris_document_free(d);
    }
}

/* ---- #1881: a content CR forces the double-quoted style ----------------- */

namespace {

/* One build -> serialize -> parse -> compare cell, with every document
 * released BEFORE the caller asserts (the no-parse-in-an-assert law). */
struct CrCell {
    std::string emitted; /* what the builder's document serialized to */
    std::string back;    /* the value/key that came back from the re-parse */
    YeptrisStatus st;    /* the re-parse status (yeptris_parse writes it on
                          * failure alone — the handle is the success fact) */
    bool parsed;
};

/* `v` becomes a scalar's content; `as_key` puts it in the key position,
 * `with_tag` gives the scalar an explicit !!str tag (the tagged block-style
 * arm is its own route in the chooser). */
CrCell build_serial_reparse(const std::string& v, YeptrisScalarStyle style, int as_key,
                            int with_tag) {
    CrCell r;
    r.st = YEPTRIS_OK;
    r.parsed = false;
    YeptrisDocument doc = yeptris_document_new();
    YeptrisNode root = yeptris_node_new_mapping(doc);
    yeptris_document_set_root(doc, root);
    YeptrisNode s = yeptris_node_new_scalar(doc, v.data(), v.size(), style);
    if (s != nullptr && with_tag) {
        yeptris_node_set_tag(s, "!!str", 5);
    }
    if (s != nullptr) {
        if (as_key) {
            yeptris_node_map_add_node(root, s,
                                      yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN));
        } else {
            yeptris_node_map_add(root, "k", 1, s);
        }
    }
    size_t len = 0;
    char* out = s != nullptr ? yeptris_serialize(doc, &len) : nullptr;
    if (out != nullptr) {
        r.emitted.assign(out, len);
        YeptrisDocument reparsed = yeptris_parse(out, len, &r.st);
        r.parsed = reparsed != nullptr;
        if (reparsed != nullptr) {
            YeptrisNode broot = yeptris_document_root(reparsed, 0);
            YeptrisNode got = nullptr;
            if (as_key) {
                YeptrisNode val = nullptr;
                yeptris_node_map_at(broot, 0, &got, &val);
            } else {
                got = yeptris_node_map_get(broot, "k", 1);
            }
            size_t glen = 0;
            const char* gp = got != nullptr ? yeptris_node_value(got, &glen) : nullptr;
            if (gp != nullptr) {
                r.back.assign(gp, glen);
            }
        }
        yeptris_document_free(reparsed);
    }
    free(out);
    yeptris_document_free(doc);
    return r;
}

/* Every content shape that carries a CR: the byte alone, at the head, at
 * the tail, inside a CRLF pair (the pair folds like the lone byte — it is
 * one line break with two spellings, and neither survives a fold), and
 * sharing the value with a line feed. */
const struct {
    const char* name;
    std::string v;
} kCrContent[] = {
    {"cr", std::string("\r", 1)},       {"cr_head", std::string("\ra", 2)},
    {"cr_tail", std::string("a\r", 2)}, {"cr_mid", std::string("a\rb", 3)},
    {"crlf", std::string("a\r\nb", 4)}, {"lf_and_cr", std::string("a\nb\rc", 5)},
};

} // namespace

/* The acceptance matrix (issue #1881): for every requested style, in the
 * value AND the key position, tagged and untagged, a builder-made scalar
 * whose content carries a CR serializes to a document that re-parses to the
 * same bytes — which means the double-quoted \r escape and never the raw
 * byte, because a CR is a line break (b-break ::= CR | LF | CRLF): the
 * single-quoted style folds it to a space (silent data loss as a value) and
 * cannot carry it in a simple key at all (the re-parse used to die), while a
 * block scalar normalizes its line breaks away. */
TEST(Emit, ContentCrBuilderScalarRoundTrips) {
    for (size_t c = 0; c < sizeof kCrContent / sizeof kCrContent[0]; c++) {
        for (size_t s = 0; s < sizeof kStyles / sizeof kStyles[0]; s++) {
            for (int as_key = 0; as_key <= 1; as_key++) {
                for (int with_tag = 0; with_tag <= 1; with_tag++) {
                    const std::string cell = std::string(kCrContent[c].name) + " " +
                                             kStyles[s].name + (as_key ? " key" : " value") +
                                             (with_tag ? " tagged" : "");
                    CrCell r =
                        build_serial_reparse(kCrContent[c].v, kStyles[s].style, as_key, with_tag);
                    ASSERT_FALSE(r.emitted.empty()) << cell;
                    EXPECT_TRUE(r.parsed)
                        << cell << " re-parse status " << (int)r.st << " [" << r.emitted << "]";
                    EXPECT_EQ(r.back, kCrContent[c].v) << cell << " [" << r.emitted << "]";
                    /* the spelling: escaped, never raw */
                    EXPECT_EQ(r.emitted.find(std::string("\r", 1)), std::string::npos)
                        << cell << " a raw CR rode the document [" << r.emitted << "]";
                    EXPECT_NE(r.emitted.find("\\r"), std::string::npos)
                        << cell << " no \\r escape [" << r.emitted << "]";
                }
            }
        }
    }
}

/* The rule is CR's alone: a line feed keeps the spellings that carry it —
 * the single-quoted folded form and the block forms — so the CR law must
 * not reach the other break. */
TEST(Emit, TheCrLawLeavesTheLineFeedSpellingsAlone) {
    const std::string lf = "a\nb";
    CrCell sq = build_serial_reparse(lf, YEPTRIS_STYLE_SINGLE_QUOTED, 0, 0);
    ASSERT_FALSE(sq.emitted.empty());
    EXPECT_TRUE(sq.parsed) << sq.emitted;
    EXPECT_EQ(sq.back, lf);
    EXPECT_EQ(sq.emitted, "k: 'a\n\n  b'\n") << "the folded single-quoted form";
    CrCell lit = build_serial_reparse(lf, YEPTRIS_STYLE_LITERAL, 0, 0);
    ASSERT_FALSE(lit.emitted.empty());
    EXPECT_TRUE(lit.parsed) << lit.emitted;
    EXPECT_EQ(lit.back, lf);
    EXPECT_EQ(lit.emitted, "k: |-\n  a\n  b\n") << "the literal block form";
    /* in a key a line feed demotes to double quotes (a simple key cannot
     * span lines) — unchanged */
    CrCell key = build_serial_reparse(lf, YEPTRIS_STYLE_SINGLE_QUOTED, 1, 0);
    ASSERT_FALSE(key.emitted.empty());
    EXPECT_TRUE(key.parsed) << key.emitted;
    EXPECT_EQ(key.back, lf);
    EXPECT_EQ(key.emitted, "\"a\\nb\": 1\n");
}

/* The PARSED side is untouched: a double-quoted scalar carrying the \r
 * escape keeps its recorded style and its byte through parse -> serialize
 * -> parse, and a block scalar over CRLF source keeps normalizing its line
 * breaks (no CR ever reaches a block scalar's content). */
TEST(Emit, ParsedCrScalarsKeepTheirSpelling) {
    const char* cases[] = {
        "\"a\\rb\"\n", "\"\\ra\"\n", "\"ab\\r\"\n", "\"a\\r\\nb\"\n", "k: \"a\\rb\"\n",
    };
    for (const char* y : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << y;
        ASSERT_NE(d, nullptr) << y;
        size_t len = 0;
        char* out = yeptris_serialize(d, &len);
        ASSERT_NE(out, nullptr) << y;
        const std::string s1(out, len);
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument back = yeptris_parse(out, len, &st2);
        ASSERT_EQ(st2, YEPTRIS_OK) << y;
        ASSERT_NE(back, nullptr) << y;
        size_t len2 = 0;
        char* out2 = yeptris_serialize(back, &len2);
        ASSERT_NE(out2, nullptr) << y;
        const std::string s2(out2, len2);
        yeptris_document_free(back);
        free(out2);
        free(out);
        yeptris_document_free(d);
        EXPECT_EQ(s2, s1) << y;
        EXPECT_EQ(s1.find(std::string("\r", 1)), std::string::npos) << y;
    }
    {
        /* a literal block over CRLF lines: the parser normalizes the breaks
         * to LF, so the re-emit is the LF document — no CR to carry */
        const char y[] = "k: |\r\n  a\r\n  b\r\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse(y, sizeof y - 1, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(d, nullptr);
        YeptrisNode root = yeptris_document_root(d, 0);
        ASSERT_NE(root, nullptr);
        YeptrisNode got = yeptris_node_map_get(root, "k", 1);
        ASSERT_NE(got, nullptr);
        size_t vlen = 0;
        const char* vp = yeptris_node_value(got, &vlen);
        ASSERT_NE(vp, nullptr);
        const std::string v(vp, vlen);
        size_t len = 0;
        char* out = yeptris_serialize(d, &len);
        ASSERT_NE(out, nullptr);
        const std::string s1(out, len);
        free(out);
        yeptris_document_free(d);
        EXPECT_EQ(v, std::string("\na\nb\n"));
        EXPECT_EQ(s1, std::string("k: |2\n  \n  a\n  b\n"));
    }
}

/* The SSOT pin behind that matrix: a content CR is a member of the
 * dq-forced byte set — the ONE predicate the emitter's route check and the
 * DOM's parse-time fact bit both read — and the fused fact walk hands the
 * byte to that verdict instead of answering "no exotic byte" from its
 * all-ASCII early return (a CR is ASCII and c-printable, so only the walk's
 * own break reject keeps that return from hiding it). */
TEST(Emit, ContentCrIsInTheDqForcedSet) {
    struct {
        const char* v;
        uint32_t len;
        int forced;   /* yep_scan_dq_forced */
        int plain_ok; /* the fused walk's plain-safety verdict */
    } cases[] = {
        {"a\rb", 3, 1, 0},
        {"\ra", 2, 1, 0},
        {"ab\r", 3, 1, 0},
        {"\r", 1, 1, 0},
        {"a\r\nb", 4, 1, 0},
        {"a\nb\rc", 5, 1, 0},
        {"ab", 2, 0, 1},
        {"a\xc3"
         "\xa9"
         "b",
         4, 0, 1},
        {"a\nb", 3, 0, 0}, /* a break, but not a forced one */
        {"a\tb", 3, 0, 0}, /* plain-unsafe, stable in every quoted style */
    };
    for (const auto& c : cases) {
        const int forced = yep_scan_dq_forced(c.v, c.len);
        EXPECT_EQ(forced, c.forced) << "[" << c.v << "] len=" << c.len;
        int plain_ok = 1;
        const int no_exotic = yep_scan_scalar_facts(c.v, c.len, &plain_ok);
        /* the fused fact: no_exotic is the dq-forced complement, and the
         * CR — an ASCII, c-printable byte — must reach that verdict rather
         * than ride the walk's all-ASCII early return */
        EXPECT_EQ(no_exotic, c.forced ? 0 : 1) << "[" << c.v << "] len=" << c.len;
        EXPECT_EQ(plain_ok, c.plain_ok) << "[" << c.v << "] len=" << c.len;
    }
    /* the long-span arm of the same predicate: the gate's word loop must
     * stop on a CR past the first word too. (Not `far`: the Windows SDK
     * headers define far/near as empty macros, and MSVC expands the name
     * to nothing.) */
    const std::string far_span = std::string(64, 'x') + "\r" + std::string(64, 'y');
    const int far_forced = yep_scan_dq_forced(far_span.data(), (uint32_t)far_span.size());
    EXPECT_EQ(far_forced, 1);
}

TEST(Emit, ByteStableAcrossRoundtrips) {
    const char* cases[] = {
        "a: 1\nb: [x, y]\nc: \"quoted\"\n", "deep:\n  map:\n    seq:\n      - 1\n      - two\n",
        "lit: |\n  line1\n  line2\n",       "anchored: &a\n  k: v\nref: *a\n",
        "---\nx: 1\n---\ny: 2\n",
    };
    for (const char* y : cases) {
        std::string s1 = roundtrip(y);
        std::string s2 = roundtrip(s1.c_str());
        EXPECT_EQ(s1, s2) << "unstable for: " << y;
    }
}

TEST(Emit, KeyLawLengthBoundaryStaysByteStable) {
    /* the simple-key law's factor-4 estimate skips the byte walk for
     * prop-less keys up to 255 raw bytes (2 + 4*255 = 1022 is under
     * the law): the boundary lengths must serialize byte-stably — 255
     * rides the early-out, 256 still walks, and a >1024 WRITTEN key
     * (quotes double) must take the explicit "? " form (the catch-147
     * family) */
    for (uint32_t n : {254u, 255u, 256u}) {
        std::string y = "k: " + std::string(n, 'x') + "\n";
        std::string s1 = roundtrip(y.c_str());
        std::string s2 = roundtrip(s1.c_str());
        EXPECT_EQ(s1, s2) << "unstable at len " << n;
    }
    {
        /* a >1024 WRITTEN key cannot arrive through parse (the simple
         * key law rejects it on the way IN) — build one through the
         * node API: the emission must take the explicit "? " form
         * (the catch-147 family), and that form re-parses */
        YeptrisDocument doc = yeptris_document_new();
        ASSERT_NE(doc, nullptr);
        YeptrisNode root = yeptris_node_new_mapping(doc);
        ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
        std::string key(1030, 'q');
        ASSERT_EQ(yeptris_node_map_add(root, key.data(), (uint32_t)key.size(),
                                       yeptris_node_new_scalar(doc, "v", 1, YEPTRIS_STYLE_PLAIN)),
                  YEPTRIS_OK);
        size_t len = 0;
        char* out = yeptris_serialize(doc, &len);
        yeptris_document_free(doc);
        ASSERT_NE(out, nullptr);
        std::string s1(out, len);
        free(out);
        EXPECT_NE(s1.find("? "), std::string::npos) << "the >1024 key must ride the explicit form";
        std::string s2 = roundtrip(s1.c_str());
        EXPECT_EQ(s1, s2) << "unstable at the quoted-law length";
    }
}

/* ---- canonical mode (13B) ------------------------------------------- */

static std::string canon(const char* y) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    EXPECT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL) << " [" << y << "]";
    if (doc == nullptr) {
        return "<parse-failed>";
    }
    yeptris_emit_options opts = {sizeof(opts), 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    size_t len = 0;
    char* out = yeptris_serialize_ex(doc, &opts, &len);
    yeptris_document_free(doc);
    if (out == nullptr) {
        return "<emit-failed>";
    }
    std::string r(out, len);
    free(out);
    return r;
}

TEST(EmitCanonical, Basics) {
    EXPECT_EQ(canon("a: 1\nb: 'x'\nc: [1, 2]\n"), "---\n{\"a\": 1, \"b\": \"x\", \"c\": [1, 2]}\n");
    EXPECT_EQ(canon("a: hi\n"), "---\n{\"a\": \"hi\"}\n");
    EXPECT_EQ(canon("- 1\n- 2\n"), "---\n[1, 2]\n");
    EXPECT_EQ(canon("k: plain words here\n"), "---\n{\"k\": \"plain words here\"}\n");
}

TEST(EmitCanonical, TypedWordsAndFloats) {
    EXPECT_EQ(canon("t: true\nf: false\nn: ~\ne: \n"),
              "---\n{\"t\": true, \"f\": false, \"n\": ~, \"e\": ~}\n");
    EXPECT_EQ(canon("x: True\n"), "---\n{\"x\": true}\n");
    EXPECT_EQ(canon("x: 6.8599e+5\n"), "---\n{\"x\": 685990.0}\n");
    EXPECT_EQ(canon("x: 0.1\n"), "---\n{\"x\": 0.1}\n");
    EXPECT_EQ(canon("x: 3.141592653589793\n"), "---\n{\"x\": 3.141592653589793}\n");
    EXPECT_EQ(canon("x: .inf\n"), "---\n{\"x\": .inf}\n");
    EXPECT_EQ(canon("x: 42\n"), "---\n{\"x\": 42}\n");
}

TEST(EmitCanonical, FixedPointFByteStability) {
    const char* cases[] = {
        "a: 1\nb: [x, y]\nc:\n  d: 2\n",     "- - 1\n  - 2\n- k: v\n",
        "text: |\n  line one\n  line two\n", "a: &x 1\nb: *x\n",
        "key with spaces: value\n",          "'quoted key': v\n",
        "nested: {a: {b: [1, {c: 2}]}}\n",   "e: ''\nz:\n",
    };
    for (const char* y : cases) {
        std::string c1 = canon(y);
        /* parse(c1) must re-canonicalize byte-identically */
        EXPECT_EQ(canon(c1.c_str()), c1) << "input [" << y << "] -> [" << c1 << "]";
    }
}

TEST(EmitJson, Pretty) {
    /* the pretty shape is JSON.pretty_generate's (yeptris-ruby#304):
     * one entry per line, ": " after keys, "," + newline + unit
     * indent between entries, empty collections inline, floats in
     * the same fpconv shape as the compact lane. */
    YeptrisStatus st = YEPTRIS_OK;
    const char* in = "a: 1\nb:\n- 1\n- 2\nc:\n  d: ~\n  e: true\nf: []\ng: {}\n";
    YeptrisDocument d = yeptris_parse(in, strlen(in), &st);
    ASSERT_NE(d, nullptr);
    size_t len = 0;
    char* out = yeptris_serialize_json_pretty(d, &len, NULL, 0);
    yeptris_document_free(d);
    ASSERT_NE(out, nullptr);
    EXPECT_STREQ(out, "{\n"
                      "  \"a\": 1,\n"
                      "  \"b\": [\n"
                      "    1,\n"
                      "    2\n"
                      "  ],\n"
                      "  \"c\": {\n"
                      "    \"d\": null,\n"
                      "    \"e\": true\n"
                      "  },\n"
                      "  \"f\": [],\n"
                      "  \"g\": {}\n"
                      "}\n");
    /* the pretty shape is a fixed point: parse(pretty) re-emits it */
    YeptrisDocument d2 = yeptris_parse(out, len, &st);
    ASSERT_NE(d2, nullptr);
    size_t len2 = 0;
    char* out2 = yeptris_serialize_json_pretty(d2, &len2, NULL, 0);
    yeptris_document_free(d2);
    ASSERT_NE(out2, nullptr);
    EXPECT_EQ(std::string(out2, len2), std::string(out, len));
    free(out);
    free(out2);
}

TEST(EmitJson, PrettyCustomIndent) {
    /* the indent unit rides verbatim per depth (tab: the
     * JSON.pretty_generate(obj, indent: "\t") shape) */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse("a:\n- 1\n", 6, &st);
    ASSERT_NE(d, nullptr);
    size_t len = 0;
    char* out = yeptris_serialize_json_pretty(d, &len, "\t", 1);
    yeptris_document_free(d);
    ASSERT_NE(out, nullptr);
    EXPECT_STREQ(out, "{\n"
                      "\t\"a\": [\n"
                      "\t\t1\n"
                      "\t]\n"
                      "}\n");
    free(out);
}

TEST(EmitJson, PrettyLazyDom) {
    /* the pretty entry materializes the lazy DOM itself: jsonc's
     * PRETTY on a never-queried document used to deref NULL
     * (yeptris-ruby#304 probe) */
    YeptrisStatus st = YEPTRIS_OK;
    const char* in = "{\"k\": [1, 2]}";
    YeptrisDocument d = yeptris_parse_json(in, strlen(in), &st);
    ASSERT_NE(d, nullptr);
    size_t len = 0;
    char* out = yeptris_serialize_json_pretty(d, &len, NULL, 0);
    yeptris_document_free(d);
    ASSERT_NE(out, nullptr);
    EXPECT_STREQ(out, "{\n"
                      "  \"k\": [\n"
                      "    1,\n"
                      "    2\n"
                      "  ]\n"
                      "}\n");
    free(out);
}

TEST(EmitJson, FloatByteShape) {
    /* JSON floats carry the json gem's byte shape (fpconv, yeptris#651):
     * shortest-decimal windows, no zero-padded exponent, ".0" on
     * integral floats. */
    struct {
        const char* in;
        const char* want;
    } cases[] = {
        {"x: 1.0e-7\n", "{\"x\": 0.0000001}\n"},
        {"x: 1.0e20\n", "{\"x\": 1e+20}\n"},
        {"x: 1.5e-8\n", "{\"x\": 0.000000015}\n"},
        {"x: 1.0e-6\n", "{\"x\": 0.000001}\n"},
        {"x: 0.1\n", "{\"x\": 0.1}\n"},
        {"x: 100.0\n", "{\"x\": 100.0}\n"},
        {"x: -0.0\n", "{\"x\": -0.0}\n"},
        {"x: 3.14159\n", "{\"x\": 3.14159}\n"},
        {"x: 3.141592653589793\n", "{\"x\": 3.141592653589793}\n"},
        {"x: 6.8599e+5\n", "{\"x\": 685990.0}\n"},
        {"x: -851256.3603292034\n", "{\"x\": -851256.3603292034}\n"},
        {"x: 5e-324\n", "{\"x\": 5e-324}\n"},
        {"x: 1.0e-320\n", "{\"x\": 1e-320}\n"},
        {"x: 2.2250738585072014e-308\n", "{\"x\": 2.2250738585072014e-308}\n"},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse(c.in, strlen(c.in), &st);
        ASSERT_NE(d, nullptr);
        size_t len = 0;
        char* out = yeptris_serialize_json(d, &len);
        yeptris_document_free(d);
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(std::string(out, len), c.want) << "input [" << c.in << "]";
        /* the JSON shape is a fixed point: parse(json) re-emits the bytes */
        YeptrisDocument d2 = yeptris_parse(out, len, &st);
        ASSERT_NE(d2, nullptr);
        size_t len2 = 0;
        char* out2 = yeptris_serialize_json(d2, &len2);
        yeptris_document_free(d2);
        ASSERT_NE(out2, nullptr);
        EXPECT_EQ(std::string(out2, len2), c.want) << "reparse [" << c.in << "]";
        free(out);
        free(out2);
    }
}

TEST(EmitJson, WalkerShapes) {
    /* the #739 JSON walker (emit_json_flow) takes the non-pretty lane:
     * the same bytes the generic emit_node -> emit_flow path wrote */
    struct {
        const char* in;
        const char* want;
        const char* want_compact;
    } cases[] = {
        {"{a: 1, b: [1, 2, {c: d}]}\n", "{\"a\": 1, \"b\": [1, 2, {\"c\": \"d\"}]}\n",
         "{\"a\":1,\"b\":[1,2,{\"c\":\"d\"}]}\n"},
        {"- ~\n- true\n- 1.5\n- \"x\\ny\"\n", "[null, true, 1.5, \"x\\ny\"]\n",
         "[null,true,1.5,\"x\\ny\"]\n"},
        {"a: []\nb: {}\nc: [ [], {} ]\n", "{\"a\": [], \"b\": {}, \"c\": [[], {}]}\n",
         "{\"a\":[],\"b\":{},\"c\":[[],{}]}\n"},
        {"a:\n  b:\n    - k: v\n", "{\"a\": {\"b\": [{\"k\": \"v\"}]}}\n",
         "{\"a\":{\"b\":[{\"k\":\"v\"}]}}\n"},
        {"a: \"h\\u00e9llo\"\n", "{\"a\": \"h\xc3\xa9llo\"}\n", "{\"a\":\"h\xc3\xa9llo\"}\n"},
        {"\"\": v\n? [1]\n: k\n", "{\"\": \"v\", ? [1] : \"k\"}\n", "{\"\":\"v\",? [1] : \"k\"}\n"},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse(c.in, strlen(c.in), &st);
        ASSERT_NE(d, nullptr);
        size_t len = 0;
        char* out = yeptris_serialize_json(d, &len);
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(std::string(out, len), c.want) << "input [" << c.in << "]";
        free(out);
        size_t clen = 0;
        char* cout = yeptris_serialize_json_ex(d, &clen, 1);
        ASSERT_NE(cout, nullptr);
        EXPECT_EQ(std::string(cout, clen), c.want_compact) << "compact [" << c.in << "]";
        free(cout);
        yeptris_document_free(d);
    }
}

TEST(EmitJson, PropertylessProjection) {
    /* JSON has no tags, anchors, or alias references: the projection
     * drops the properties and aliases ride null (bounded — a deref
     * would loop on cycles). The ts probe caught the tag leak
     * ("k: !" -> {"k": ! ""}); anchors and aliases shared the gap. */
    struct {
        const char* in;
        const char* want;
        const char* want_compact;
    } cases[] = {
        {"k: !\n", "{\"k\": \"\"}\n", "{\"k\":\"\"}\n"},
        {"k: !!str v\n", "{\"k\": \"v\"}\n", "{\"k\":\"v\"}\n"},
        {"k: &a 1\n", "{\"k\": 1}\n", "{\"k\":1}\n"},
        {"a: &x {b: 1}\n", "{\"a\": {\"b\": 1}}\n", "{\"a\":{\"b\":1}}\n"},
        {"a: &x 1\nb: *x\n", "{\"a\": 1, \"b\": null}\n", "{\"a\":1,\"b\":null}\n"},
        {"{!!str k: v}\n", "{\"k\": \"v\"}\n", "{\"k\":\"v\"}\n"},
        {"[&a 1, *a]\n", "[1, null]\n", "[1,null]\n"},
        {"a:\n  b: &c\n    d: 1\n", "{\"a\": {\"b\": {\"d\": 1}}}\n",
         "{\"a\":{\"b\":{\"d\":1}}}\n"},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse(c.in, strlen(c.in), &st);
        ASSERT_NE(d, nullptr);
        size_t len = 0;
        char* out = yeptris_serialize_json(d, &len);
        ASSERT_NE(out, nullptr) << "input [" << c.in << "]";
        EXPECT_EQ(std::string(out, len), c.want) << "input [" << c.in << "]";
        free(out);
        size_t clen = 0;
        char* cout = yeptris_serialize_json_ex(d, &clen, 1);
        ASSERT_NE(cout, nullptr) << "compact [" << c.in << "]";
        EXPECT_EQ(std::string(cout, clen), c.want_compact) << "compact [" << c.in << "]";
        free(cout);
        yeptris_document_free(d);
    }
}

TEST(EmitJson, UnserializableCompactStaysNull) {
    /* the unserializable law is entry-wide: a flow-hostile anchor name
     * has no JSON spelling — serialize_json has always failed; the
     * compact/EX entries (two-pass, unchecked) handed back the
     * unspellable bytes instead. Both routes fail now. */
    const char* in = "{k: &a?b v}\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(in, strlen(in), &st);
    ASSERT_NE(d, nullptr);
    size_t len = 7;
    EXPECT_EQ(yeptris_serialize_json(d, &len), nullptr);
    len = 7;
    EXPECT_EQ(yeptris_serialize_json_ex(d, &len, 1), nullptr);
    len = 7;
    EXPECT_EQ(yeptris_serialize_json_ex(d, &len, 0), nullptr);
    yeptris_document_free(d);
}

TEST(EmitJson, TypedValuesAreJsonValid937) {
    /* #937: the canonical JSON arm printed from tag_id + source text —
     * core hex/octal ints kept their source spelling (not a JSON
     * token), compat's 1/3/2-char true-words were length-guessed
     * false, and the inf/nan words rode raw. Every frame the ts/py
     * load doors JSON.parse must be valid JSON and value-true. */
    struct {
        const char* in;
        int schema; /* 0 = 12_CORE, 1 = 11_COMPAT */
        const char* want;
    } cases[] = {
        {"--- 0x1F\n", 0, "31"},
        {"--- -0x10\n", 0, "-16"},
        {"--- 0o7\n", 0, "7"},
        {"--- 0b101\n", 0, "\"0b101\""}, /* 0b is not a core form: a string, quoted */
        {"--- 01\n", 0, "1"},            /* core spells leading-0 decimal */
        {"--- 010\n", 0, "10"},
        {"--- +5\n", 0, "5"}, /* '+' is not a JSON token: decode */
        {"--- 0x1F\n", 1, "31"},
        {"--- 0o7\n", 1, "\"0o7\""}, /* 0o is not a compat form */
        {"--- 0b101\n", 1, "5"},
        {"--- 01\n", 1, "1"}, /* compat spells leading-0 octal */
        {"--- 010\n", 1, "8"},
        {"--- 1_000\n", 1, "1000"},
        {"--- 1,000\n", 1, "1000"},
        {"--- 1:30\n", 1, "90"}, /* sexagesimal */
        {"--- .inf\n", 0, "\".inf\""},
        {"--- -.Inf\n", 0, "\"-.inf\""},
        {"--- .NAN\n", 0, "\".nan\""},
        {"--- y\n", 1, "true"},
        {"--- Y\n", 1, "true"},
        {"--- yes\n", 1, "true"},
        {"--- Yes\n", 1, "true"},
        {"--- on\n", 1, "true"},
        {"--- ON\n", 1, "true"},
        {"--- n\n", 1, "false"},
        {"--- no\n", 1, "false"},
        {"--- off\n", 1, "false"},
        {"--- OFF\n", 1, "false"},
        {"--- true\n", 0, "true"},
        {"--- FALSE\n", 0, "false"},
        {"--- TRUE\n", 1, "true"},
    };
    for (const auto& c : cases) {
        YeptrisParseOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.schema = (YeptrisSchema)c.schema;
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_ex(c.in, strlen(c.in), &opts, &st);
        ASSERT_NE(d, nullptr) << "input [" << c.in << "]";
        size_t len = 0;
        char* out = yeptris_serialize_json(d, &len);
        yeptris_document_free(d);
        ASSERT_NE(out, nullptr) << "input [" << c.in << "]";
        EXPECT_EQ(std::string(out, len), c.want) << "input [" << c.in << "]";
        /* the JSON shape is a fixed point: parse(json) re-emits */
        YeptrisDocument d2 = yeptris_parse(out, len, &st);
        ASSERT_NE(d2, nullptr) << "reparse [" << c.in << "]";
        size_t len2 = 0;
        char* out2 = yeptris_serialize_json(d2, &len2);
        yeptris_document_free(d2);
        ASSERT_NE(out2, nullptr);
        EXPECT_EQ(std::string(out2, len2), c.want) << "reparse [" << c.in << "]";
        free(out);
        free(out2);
    }
}

TEST(EmitCanonical, TypedValuesKeepYamlSpelling937) {
    /* the YAML canonical route keeps its own laws: the bool VALUE is
     * now correct (compat 'y' prints true — it was length-guessed
     * false), while int source text and the inf/nan words stay
     * (stable, lossless YAML spellings) */
    struct {
        const char* in;
        int schema;
        const char* want;
    } cases[] = {
        {"--- y\n", 1, "---\ntrue\n"},   /* was false */
        {"--- yes\n", 1, "---\ntrue\n"}, /* was false */
        {"--- on\n", 1, "---\ntrue\n"},  /* was false */
        {"--- TRUE\n", 1, "---\ntrue\n"}, {"--- off\n", 1, "---\nfalse\n"},
        {"--- 0x1F\n", 0, "---\n0x1F\n"}, /* YAML keeps the source spelling */
        {"--- .inf\n", 0, "---\n.inf\n"}, /* YAML keeps the word */
        {"--- true\n", 0, "---\ntrue\n"},
    };
    for (const auto& c : cases) {
        YeptrisParseOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.schema = (YeptrisSchema)c.schema;
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_ex(c.in, strlen(c.in), &opts, &st);
        ASSERT_NE(d, nullptr) << "input [" << c.in << "]";
        yeptris_emit_options eopts;
        memset(&eopts, 0, sizeof(eopts));
        eopts.size = (uint32_t)sizeof(eopts);
        eopts.canonical = 1;
        size_t len = 0;
        char* out = yeptris_serialize_ex(d, &eopts, &len);
        yeptris_document_free(d);
        ASSERT_NE(out, nullptr) << "input [" << c.in << "]";
        EXPECT_EQ(std::string(out, len), c.want) << "input [" << c.in << "]";
        /* the fixed point holds: canonical re-prints identically */
        YeptrisDocument d2 = yeptris_parse_ex(out, len, &opts, &st);
        ASSERT_NE(d2, nullptr) << "reparse [" << c.in << "]";
        size_t len2 = 0;
        char* out2 = yeptris_serialize_ex(d2, &eopts, &len2);
        yeptris_document_free(d2);
        ASSERT_NE(out2, nullptr);
        EXPECT_EQ(std::string(out2, len2), c.want) << "reparse [" << c.in << "]";
        free(out);
        free(out2);
    }
}

TEST(EmitJson, OverflowDecimalKeepsJsonNumberToken) {
    /* the fuzz_json_patch nightly catch (run 52729254644, crash-da252cf3):
     * a decimal token that overflows to a non-finite double ("2e666…")
     * rode the finite printer as the bare word inf — not JSON. The JSON
     * image keeps the JSON-number source token: strict JSON, a fixed
     * point, and what JSON.parse reads as Infinity (the bindings' JSON
     * doors keep their value parity); canonical YAML spells the word
     * plain (value-true) instead of dropping the value. */
    const char* in = "{\"x\": 2e666666676666666666666666}";
    const char* want = "{\"x\": 2e666666676666666666666666}\n";
    /* the tape-direct route (un-materialized parse_json) */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json(in, strlen(in), &st);
    ASSERT_NE(d, nullptr);
    size_t len = 0;
    char* out = yeptris_serialize_json(d, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), want);
    /* the DOM route (after materialization) is byte-identical */
    ASSERT_NE(yeptris_document_root(d, 0), nullptr);
    size_t len2 = 0;
    char* out2 = yeptris_serialize_json(d, &len2);
    ASSERT_NE(out2, nullptr);
    EXPECT_EQ(std::string(out2, len2), want);
    yeptris_document_free(d);
    /* the fixed point: the token re-parses as the same float */
    YeptrisDocument d2 = yeptris_parse_json(out, len, &st);
    ASSERT_NE(d2, nullptr);
    size_t len3 = 0;
    char* out3 = yeptris_serialize_json(d2, &len3);
    ASSERT_NE(out3, nullptr);
    EXPECT_EQ(std::string(out3, len3), want);
    free(out);
    free(out2);
    free(out3);
    yeptris_document_free(d2);
    /* the sign stays on the token */
    const char* neg = "{\"x\": -2e999}";
    YeptrisDocument dn = yeptris_parse_json(neg, strlen(neg), &st);
    ASSERT_NE(dn, nullptr);
    size_t ln = 0;
    char* on = yeptris_serialize_json(dn, &ln);
    ASSERT_NE(on, nullptr);
    EXPECT_EQ(std::string(on, ln), "{\"x\": -2e999}\n");
    free(on);
    yeptris_document_free(dn);
    /* canonical YAML: the word plain, and the fixed point holds */
    EXPECT_EQ(canon("x: 2e999\n"), "---\n{\"x\": .inf}\n");
    EXPECT_EQ(canon("x: -2e999\n"), "---\n{\"x\": -.inf}\n");
    EXPECT_EQ(canon("---\n{\"x\": .inf}\n"), "---\n{\"x\": .inf}\n");
}

TEST(EmitCanonical, OptionsVersioning) {
    yeptris_emit_options opts = {4, 1, 0, 0, 0, 0, 0,
                                 0, 0, 0, 0, 0, 0}; /* too small: the option fields are unread */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_NE(doc, nullptr);
    size_t len = 0;
    char* out = yeptris_serialize_ex(doc, &opts, &len);
    yeptris_document_free(doc);
    ASSERT_NE(out, nullptr);
    /* fidelity mode: no --- marker */
    EXPECT_EQ(std::string(out, len), "a: 1\n");
    free(out);
}

/* ---- streaming writer (13C) ------------------------------------------ */

#include <yeptris/emit.h>

namespace {
struct SinkAcc {
    std::string out;
    size_t calls = 0;
};
} // namespace

static int sink_append(void* ctx, const char* bytes, size_t len) {
    SinkAcc* a = (SinkAcc*)ctx;
    a->out.append(bytes, len);
    a->calls++;
    return 0;
}

static int sink_abort(void* ctx, const char* bytes, size_t len) {
    (void)ctx;
    (void)bytes;
    (void)len;
    return 7;
}

TEST(EmitStream, IdenticalToBuffered) {
    const char* docs[] = {
        "a: 1\nb: [1, 2, 3]\nc: hello world\n",
        "---\n- one\n- two\n- three\n...\n",
        "text: |\n  a very long literal block\n  spanning several lines\n  to cross the mark\n",
    };
    for (const char* y : docs) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr);
        size_t blen = 0;
        char* buffered = yeptris_serialize(doc, &blen);
        SinkAcc acc;
        size_t slen = yeptris_serialize_stream(doc, nullptr, sink_append, &acc);
        ASSERT_NE(buffered, nullptr);
        EXPECT_EQ(slen, blen);
        EXPECT_EQ(acc.out.size(), blen);
        EXPECT_EQ(memcmp(acc.out.data(), buffered, blen), 0);
        EXPECT_GE(acc.calls, 1u);
        free(buffered);
        yeptris_document_free(doc);
    }
}

/* #1876's audit of the streaming route: its window is the writer's own
 * (2 x the watermark), and a scalar WIDER than the window must chunk —
 * wr_put_raw's window-sized pieces with a flush between — rather than
 * ride past it. Three arms hand wr_put a span the window cannot hold:
 * the plain value, the double-quoted value and a block body. */
TEST(EmitStream, WiderThanTheWindowScalarsChunkInsideIt) {
    std::string huge(300000, 'x');
    std::string y = "plain: " + huge + "\nquoted: \"" + huge + "\"\nlit: |\n";
    for (int i = 0; i < 200; i++) {
        y += "  " + huge.substr(0, 2000) + "\n";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.c_str(), y.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    size_t blen = 0;
    char* buffered = yeptris_serialize(doc, &blen);
    ASSERT_NE(buffered, nullptr);
    SinkAcc acc;
    size_t slen = yeptris_serialize_stream(doc, nullptr, sink_append, &acc);
    EXPECT_EQ(slen, blen);
    EXPECT_EQ(acc.out.size(), blen);
    EXPECT_EQ(memcmp(acc.out.data(), buffered, blen), 0);
    free(buffered);
    yeptris_document_free(doc);
}

TEST(EmitStream, LargeDocumentFlushes) {
    std::string y;
    for (int i = 0; i < 20000; i++) {
        y += "key" + std::to_string(i) + ": value number " + std::to_string(i) + "\n";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.c_str(), y.size(), &st);
    ASSERT_NE(doc, nullptr);
    size_t blen = 0;
    char* buffered = yeptris_serialize(doc, &blen);
    SinkAcc acc;
    size_t slen = yeptris_serialize_stream(doc, nullptr, sink_append, &acc);
    EXPECT_GT(blen, (1u << 16)); /* actually crosses the watermark */
    EXPECT_EQ(slen, blen);
    EXPECT_EQ(acc.out.size(), blen);
    EXPECT_EQ(memcmp(acc.out.data(), buffered, blen), 0);
    EXPECT_GT(acc.calls, 1u); /* flushed multiple times */
    free(buffered);
    yeptris_document_free(doc);
}

TEST(EmitStream, AbortPropagates) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_NE(doc, nullptr);
    SinkAcc acc;
    size_t slen = yeptris_serialize_stream(doc, nullptr, sink_abort, &acc);
    EXPECT_EQ(slen, 0u); /* aborted: reported as nothing written */
    yeptris_document_free(doc);
}

/* ---- width folding (13B) --------------------------------------------- */

TEST(EmitFold, FlowWrapsPastBestWidth) {
    const char* y = "list: [aaaa, bbbb, cccc, dddd, eeee, ffff, gggg, hhhh]\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    yeptris_emit_options opts = {sizeof(opts), 0, 30, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    size_t len = 0;
    char* out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    /* every line must respect the width (indent + content) */
    int over = 0;
    int col = 0;
    for (size_t i = 0; i < len; i++) {
        if (out[i] == '\n') {
            col = 0;
        } else {
            col++;
            if (col > 40) { /* 30 + bracket indent + one value slack */
                over = 1;
            }
        }
    }
    EXPECT_EQ(over, 0);
    /* must have wrapped (multiple lines) */
    EXPECT_NE(memchr(out, '\n', len), nullptr);
    /* and must re-parse to the same content */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(out, len, &st2);
    EXPECT_NE(doc2, nullptr);
    if (doc2 != nullptr) {
        YeptrisNode a = yeptris_document_root(doc2, 0);
        YeptrisNode b = yeptris_document_root(doc, 0);
        YeptrisNode la = yeptris_node_map_get(a, "list", 4);
        YeptrisNode lb = yeptris_node_map_get(b, "list", 4);
        EXPECT_EQ(yeptris_node_seq_count(la), yeptris_node_seq_count(lb));
    }
    yeptris_document_free(doc2);
    free(out);
    yeptris_document_free(doc);
}

TEST(EmitFold, DefaultUnfoldsSmall) {
    const char* y = "a: [1, 2, 3]\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    yeptris_emit_options opts = {sizeof(opts), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    size_t len = 0;
    char* out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "a: [1, 2, 3]\n");
    free(out);
    yeptris_document_free(doc);
}

/* ---- #903: block-side width folding + the indent option --------------
 *
 * Reference bytes below were produced by libyaml 0.2.5's own emitter
 * (yaml_emitter_set_width / best_indent) on the same parsed content.
 * Fold parity is byte-exact (the column counts characters, as in
 * libyaml). The double-quoted fold walk is #1923's (EmitFold1923
 * below): libyaml's write_double_quoted_scalar law on the same width. */

namespace {

/* parse + serialize with explicit options */
std::string ser_opts(const char* y, const yeptris_emit_options& opts) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    EXPECT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL) << " [" << y << "]";
    if (doc == nullptr) {
        return "<parse-failed>";
    }
    size_t len = 0;
    char* out = yeptris_serialize_ex(doc, &opts, &len);
    yeptris_document_free(doc);
    if (out == nullptr) {
        return "<emit-failed>";
    }
    std::string r(out, len);
    free(out);
    return r;
}

} // namespace

/* (pin a) block plain/single-quoted folding at a chosen width matches
 * libyaml's fold on the same input, byte for byte. */
TEST(EmitFold903, BlockPlainMatchesLibyaml) {
    const char* words = "aaa bbb ccc ddd eee fff ggg hhh iii";
    char y[256];
    yeptris_emit_options fold = {sizeof(yeptris_emit_options), 0, 20, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    yeptris_emit_options fold4 = {
        sizeof(yeptris_emit_options), 0, 20, 0, 4, 1, 0, 0, 0, 0, 0, 0, 0};

    /* root scalar: fold column is the scalar's own level (0 + indent) */
    snprintf(y, sizeof(y), "%s\n", words);
    EXPECT_EQ(ser_opts(y, fold), "aaa bbb ccc ddd eee fff\n  ggg hhh iii\n");

    /* map value: fold column is the key's column + indent */
    snprintf(y, sizeof(y), "key: %s\n", words);
    EXPECT_EQ(ser_opts(y, fold), "key: aaa bbb ccc ddd eee\n  fff ggg hhh iii\n");

    /* root single-quoted: same walk over the quoted body */
    snprintf(y, sizeof(y), "'%s'\n", words);
    EXPECT_EQ(ser_opts(y, fold), "'aaa bbb ccc ddd eee fff\n  ggg hhh iii'\n");

    /* single-quoted map value: '' doubling and the fold coexist */
    snprintf(y, sizeof(y), "key: '%s'\n", words);
    EXPECT_EQ(ser_opts(y, fold), "key: 'aaa bbb ccc ddd\n  eee fff ggg hhh iii'\n");

    /* libyaml skips double spaces (adjacent-space guard) */
    EXPECT_EQ(ser_opts("k: aa  bb  cc dd ee ff gg hh\n", fold),
              "k: aa  bb  cc dd ee ff\n  gg hh\n");

    /* nested level: fold column = key column + indent (ind=4: 4 then 8) */
    snprintf(y, sizeof(y), "a:\n    key: %s\n", words);
    EXPECT_EQ(ser_opts(y, fold4), "a:\n    key: aaa bbb ccc ddd\n        eee fff ggg hhh\n"
                                  "        iii\n");

    /* seq item: fold column = dash column + indent */
    snprintf(y, sizeof(y), "- %s\n", words);
    EXPECT_EQ(ser_opts(y, fold), "- aaa bbb ccc ddd eee\n  fff ggg hhh iii\n");
    EXPECT_EQ(ser_opts(y, fold4), "- aaa bbb ccc ddd eee\n    fff ggg hhh iii\n");
}

/* (pin a, acceptance) a 200-char plain scalar folds at width 80 in
 * BLOCK context; the bytes are libyaml's. */
TEST(EmitFold903, BlockPlainFoldsAt80) {
    const char* v = "The quick brown fox jumps over the lazy dog and keeps running through the "
                    "meadow while the sun sets slowly behind the distant hills casting long "
                    "shadows across the quiet valley floor below";
    char y[512];
    snprintf(y, sizeof(y), "key: %s\n", v);
    yeptris_emit_options opts = {sizeof(yeptris_emit_options), 0, 80, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    std::string out = ser_opts(y, opts);
    EXPECT_EQ(out,
              "key: The quick brown fox jumps over the lazy dog and keeps running through the "
              "meadow\n"
              "  while the sun sets slowly behind the distant hills casting long shadows across "
              "the\n"
              "  quiet valley floor below\n");
    /* and it re-parses to the same DATA (the folded form is libyaml's
     * rendering; the engine's default walk of the re-parsed document
     * rides its multiline-upgrade law, so equality is checked on the
     * node value, not the bytes) */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d2 = yeptris_parse(out.data(), out.size(), &st);
    ASSERT_NE(d2, nullptr);
    YeptrisNode root2 = yeptris_document_root(d2, 0);
    YeptrisNode val2 = yeptris_node_map_get(root2, "key", 3);
    ASSERT_NE(val2, nullptr);
    size_t vlen = 0;
    const char* vbytes = yeptris_node_value(val2, &vlen);
    ASSERT_NE(vbytes, nullptr);
    EXPECT_EQ(std::string(vbytes, vlen), std::string(v, strlen(v)));
    yeptris_document_free(d2);
}

/* the #1257 fold-default law: the default (and any pre-#903 16-byte
 * struct) FOLDS at best_width like Psych — interior single spaces past
 * the width, the continuation at parent_col + best_indent, keys
 * excluded. An explicit block_fold = 0 or best_width < 0 unwraps. */
TEST(EmitFold1257, DefaultFoldsAtPsychParity) {
    const char* y = "key: aaa bbb ccc ddd eee fff ggg hhh iii jjj kkk lll mmm nnn ooo ppp\n";
    const char* folded =
        "key: aaa bbb ccc ddd eee\n  fff ggg hhh iii jjj\n  kkk lll mmm nnn ooo\n  ppp\n";
    yeptris_emit_options width20 = {
        sizeof(yeptris_emit_options), 0, 20, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    yeptris_emit_options old_struct = {16, 0, 20, 0, 7, 7, 0,
                                       0,  0, 0,  0, 0, 0}; /* pre-#903 size: fold defaults ON */
    yeptris_emit_options default_opts = {
        sizeof(yeptris_emit_options), 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(ser_opts(y, width20), folded);
    EXPECT_EQ(ser_opts(y, old_struct), folded);
    EXPECT_EQ(ser_opts(y, default_opts), y); /* 68 cols < 80: no fold fires */
    /* the unwrap doors: an explicit block_fold = 0, or best_width < 0
     * (Psych's line_width: -1) — both reproduce the legacy bytes */
    yeptris_emit_options unfold = {
        sizeof(yeptris_emit_options), 0, 20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(ser_opts(y, unfold), y);
    yeptris_emit_options neg = {sizeof(yeptris_emit_options), 0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(ser_opts(y, neg), y);
    /* keys never fold (libyaml: allow_breaks = !simple_key_context) */
    EXPECT_EQ(ser_opts("aaa bbb ccc ddd eee fff ggg hhh: v\n", width20),
              "aaa bbb ccc ddd eee fff ggg hhh: v\n");
    /* the libyaml too-narrow clamp: 0 < width <= best_indent*2 snaps
     * to 80 — width 1 folds at 80 exactly like the default */
    const char* long_y =
        "key: The quick brown fox jumps over the lazy dog and keeps running through the meadow "
        "while the sun sets slowly behind the distant hills\n";
    yeptris_emit_options w1 = {sizeof(yeptris_emit_options), 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(ser_opts(long_y, w1), ser_opts(long_y, default_opts));
}

/* the unwrap door reproduces the pre-#1257 releases byte-for-byte:
 * block_fold = 0 was the old default and stays an explicit choice. */
TEST(EmitFold1257, ExplicitUnwrapMatchesLegacyBytes) {
    const char* y = "key: aaa bbb ccc ddd eee fff ggg hhh iii jjj kkk lll mmm nnn ooo ppp\n";
    yeptris_emit_options legacy = {
        sizeof(yeptris_emit_options), 0, 20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    legacy.block_fold = 0;
    EXPECT_EQ(ser_opts(y, legacy), y);
}

/* byte-stability with folding ON (the default): the fold walk is
 * deterministic, so serialize(parse(serialize(x))) is byte-stable. */
TEST(EmitFold1257, FoldedRoundtripByteStable) {
    const char* v = "alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi "
                    "omicron pi rho sigma tau upsilon phi chi psi omega alpha beta gamma delta "
                    "epsilon zeta eta theta iota kappa";
    char y[512];
    snprintf(y, sizeof(y), "key: %s\nother: 1\n", v);
    yeptris_emit_options default_opts = {
        sizeof(yeptris_emit_options), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    std::string s1 = ser_opts(y, default_opts);
    std::string s2 = ser_opts(s1.c_str(), default_opts);
    EXPECT_EQ(s1, s2) << "s1 [" << s1 << "]";
    /* the folded form re-parses to the same scalar VALUE */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d2 = yeptris_parse(s1.data(), s1.size(), &st);
    ASSERT_NE(d2, nullptr);
    YeptrisNode root2 = yeptris_document_root(d2, 0);
    YeptrisNode val2 = yeptris_node_map_get(root2, "key", 3);
    ASSERT_NE(val2, nullptr);
    size_t vlen = 0;
    const char* vbytes = yeptris_node_value(val2, &vlen);
    ASSERT_NE(vbytes, nullptr);
    EXPECT_EQ(std::string(vbytes, vlen), std::string(v, strlen(v)));
    yeptris_document_free(d2);
}

/* #1923: the double-quoted fold walk — libyaml's
 * write_double_quoted_scalar law. At an interior single space of the
 * value (not the first or last byte, no adjacent space) with the column
 * past best_width the space is replaced by the break + the continuation
 * indent, and a space immediately following the fold point is escaped
 * (a backslash before the space) so the re-parse keeps it. Reference
 * bytes: libyaml 0.2.5's own emitter (Psych re-emit at line_width 20 /
 * 80) on the same parsed content. */
TEST(EmitFold1923, DoubleQuotedMatchesLibyaml) {
    yeptris_emit_options w20 = {sizeof(yeptris_emit_options), 0, 20, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    yeptris_emit_options w80 = {sizeof(yeptris_emit_options), 0, 80, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};

    /* map value: fold column = key's column + indent (2); the embedded
     * newline is the \n escape, not a line break */
    EXPECT_EQ(ser_opts("key: \"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n", w20),
              "key: \"aaa bbb ccc\\nddd\n  eee fff ggg hhh iii\"\n");
    EXPECT_EQ(ser_opts("key: \"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n", w80),
              "key: \"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n");

    /* root scalar: fold column 0 + indent; seq item: dash column + indent */
    EXPECT_EQ(ser_opts("\"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n", w20),
              "\"aaa bbb ccc\\nddd eee\n  fff ggg hhh iii\"\n");
    EXPECT_EQ(ser_opts("- \"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n", w20),
              "- \"aaa bbb ccc\\nddd eee\n  fff ggg hhh iii\"\n");

    /* nested level: key column 2 + indent = 4 */
    EXPECT_EQ(ser_opts("a:\n  key: \"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n", w20),
              "a:\n  key: \"aaa bbb ccc\\nddd\n    eee fff ggg hhh iii\"\n");

    /* the adjacent-space guard: the fold lands on the first of the two
     * spaces, the second is escaped (backslash before the space) so it
     * survives the re-parse */
    EXPECT_EQ(ser_opts("key: \"aaaa bbbb cccc dddd  eeee ffff gggg\"\n", w20),
              "key: \"aaaa bbbb cccc dddd\n  \\ eeee ffff gggg\"\n");
    EXPECT_EQ(ser_opts("key: \"aa  bb  cc dd ee\\nff gg hh ii jj\"\n", w20),
              "key: \"aa  bb  cc dd ee\\nff\n  gg hh ii jj\"\n");

    /* escapes count in the column (\" \\ \t) and the fold goes between
     * them like libyaml's */
    EXPECT_EQ(ser_opts("key: \"a \\\"b\\\" c\\\\d eee fff\\nggg hhh iii jjj\"\n", w20),
              "key: \"a \\\"b\\\" c\\\\d eee\n  fff\\nggg hhh iii jjj\"\n");
    EXPECT_EQ(ser_opts("key: \"aaa bbb\\tccc ddd eee fff ggg hhh\"\n", w20),
              "key: \"aaa bbb\\tccc ddd\n  eee fff ggg hhh\"\n");

    /* multi-byte content folds by character column, as in libyaml */
    EXPECT_EQ(ser_opts("key: \"aaa bbb \xc3\xa9"
                       "ccc ddd eee fff ggg hhh\"\n",
                       w20),
              "key: \"aaa bbb \xc3\xa9"
              "ccc ddd\n  eee fff ggg hhh\"\n");

    /* keys never fold (libyaml: allow_breaks = !simple_key_context) */
    EXPECT_EQ(ser_opts("\"aaaa bbbb cccc dddd eeee ffff\": v\n", w20),
              "\"aaaa bbbb cccc dddd eeee ffff\": v\n");

    /* the unwrap doors: block_fold = 0 and best_width < 0 keep the flat
     * DQ bytes (Psych's line_width: -1) */
    yeptris_emit_options unfold = {
        sizeof(yeptris_emit_options), 0, 20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    yeptris_emit_options neg = {sizeof(yeptris_emit_options), 0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(ser_opts("key: \"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n", unfold),
              "key: \"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n");
    EXPECT_EQ(ser_opts("key: \"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n", neg),
              "key: \"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n");
}

/* the folded DQ form re-parses to the same scalar VALUE and round-trips
 * byte-stably (the fuzz_roundtrip invariant). */
TEST(EmitFold1923, FoldedRoundtripByteStable) {
    yeptris_emit_options w20 = {sizeof(yeptris_emit_options), 0, 20, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    const char* y = "key: \"aaa bbb ccc\\nddd eee fff ggg hhh iii\"\n";
    std::string s1 = ser_opts(y, w20);
    std::string s2 = ser_opts(s1.c_str(), w20);
    EXPECT_EQ(s1, s2);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d2 = yeptris_parse(s1.data(), s1.size(), &st);
    ASSERT_NE(d2, nullptr);
    YeptrisNode root2 = yeptris_document_root(d2, 0);
    YeptrisNode val2 = yeptris_node_map_get(root2, "key", 3);
    ASSERT_NE(val2, nullptr);
    size_t vlen = 0;
    const char* vbytes = yeptris_node_value(val2, &vlen);
    ASSERT_NE(vbytes, nullptr);
    EXPECT_EQ(std::string(vbytes, vlen), std::string("aaa bbb ccc\nddd eee fff ggg hhh iii"));
    yeptris_document_free(d2);
}

/* #1890: the unwrap mode (block_fold = 0, best_width < 0) writes a
 * CONTENT line break as a multi-line scalar — no WIDTH-driven fold, but
 * the continuation indent of a break that is already in the data stays.
 * The flat single-line writers copy a break raw, and a raw break is not
 * a continuation: `k: 'a\nb'` is a document yeptris itself rejects
 * ("inconsistent indentation") while the document root `'a\nb'`
 * re-parses as "a b" — a silent data change. The default and the
 * block_fold = 1 bytes are the reference (EmitFold903/EmitFold1257
 * above) and must not move. */

namespace {

/* the two unwrap doors of #1890: an explicit block_fold = 0, and a
 * negative width (Psych's line_width: -1). Width 0 rides the default 80,
 * so the block_fold = 0 row keeps a LIVE width — the content break must
 * still come out multi-line with that width off. */
yeptris_emit_options opts1890(int block_fold, int width) {
    yeptris_emit_options o = {sizeof(yeptris_emit_options), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    o.best_width = width;
    o.block_fold = block_fold;
    return o;
}

/* the positions of the #1890 matrix */
enum {
    POS1890_ROOT = 0,
    POS1890_SEQ,
    POS1890_MAP_VALUE,
    POS1890_NESTED,
    POS1890_KEY,
    POS1890_COUNT
};

const char* const pos1890_name[POS1890_COUNT] = {"root", "seq item", "map value",
                                                 "nested map value", "map key"};

/* a BUILT document carrying `v` in style `sty` at `pos`, serialized
 * under `opts` (the builder is the WASM fidelity door's own path) */
std::string built1890(const char* v, size_t vlen, YeptrisScalarStyle sty, int pos,
                      const yeptris_emit_options& opts) {
    YeptrisDocument d = yeptris_document_new();
    YeptrisNode s = yeptris_node_new_scalar(d, v, vlen, sty);
    YeptrisNode root = nullptr;
    if (pos == POS1890_ROOT) {
        root = s;
    } else if (pos == POS1890_SEQ) {
        root = yeptris_node_new_sequence(d);
        yeptris_node_seq_add(root, s);
    } else if (pos == POS1890_MAP_VALUE) {
        root = yeptris_node_new_mapping(d);
        yeptris_node_map_add(root, "k", 1, s);
    } else if (pos == POS1890_NESTED) {
        root = yeptris_node_new_mapping(d);
        YeptrisNode inner = yeptris_node_new_mapping(d);
        yeptris_node_map_add(inner, "k", 1, s);
        yeptris_node_map_add(root, "outer", 5, inner);
    } else { /* POS1890_KEY: the broken scalar IS the key */
        root = yeptris_node_new_mapping(d);
        yeptris_node_map_add_node(root, s, yeptris_node_new_scalar(d, "v", 1, YEPTRIS_STYLE_PLAIN));
    }
    yeptris_document_set_root(d, root);
    size_t len = 0;
    char* out = yeptris_serialize_ex(d, &opts, &len);
    yeptris_document_free(d);
    std::string r = out ? std::string(out, len) : std::string("<emit-failed>");
    free(out);
    return r;
}

/* the scalar AT `pos` of a re-parse of `emitted`: ok carries the
 * re-parse verdict, hit says the value node was found. The document is
 * freed in here — no EXPECT ever holds a live parse. */
struct at1890 {
    int ok;
    int hit;
    std::string value;
};

at1890 reparse1890(const std::string& emitted, int pos) {
    at1890 r;
    r.ok = 0;
    r.hit = 0;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(emitted.data(), emitted.size(), &st);
    if (d == nullptr) {
        return r;
    }
    r.ok = 1;
    YeptrisNode root = yeptris_document_root(d, 0);
    YeptrisNode v = nullptr;
    if (pos == POS1890_ROOT) {
        v = root;
    } else if (pos == POS1890_SEQ) {
        v = yeptris_node_seq_at(root, 0);
    } else if (pos == POS1890_MAP_VALUE) {
        v = yeptris_node_map_get(root, "k", 1);
    } else if (pos == POS1890_NESTED) {
        v = yeptris_node_map_get(yeptris_node_map_get(root, "outer", 5), "k", 1);
    } else {
        /* the key row: the key's bytes survive iff the broken key is
         * still the key (the value is a plain "v" either way) */
        v = yeptris_node_map_get(root, "a\nb", 3);
        if (v != nullptr) {
            r.value = "a\nb";
            r.hit = 1;
        }
        yeptris_document_free(d);
        return r;
    }
    size_t vlen = 0;
    const char* vb = v ? yeptris_node_value(v, &vlen) : nullptr;
    if (vb != nullptr) {
        r.value = std::string(vb, vlen);
        r.hit = 1;
    }
    yeptris_document_free(d);
    return r;
}

} // namespace

/* (pin a) the built matrix: PLAIN and SINGLE_QUOTED content "a\nb" in
 * every position, serialized under block_fold = 0 — the emission
 * re-parses and the value comes back BYTE-equal. The bytes are the
 * default mode's own (a 3-byte value folds nowhere), so the unwrap door
 * hands back the reference multi-line scalar, not a flat quoted line. */
TEST(EmitUnwrap1890, BuiltContentBreakRoundTrips) {
    /* the continuation indent is parent_col + best_indent per position */
    const char* const want[POS1890_COUNT - 1] = {
        "'a\n\n  b'\n",                /* root: fold col 0 + 2 */
        "- 'a\n\n  b'\n",              /* seq item: the dash column + 2 */
        "k: 'a\n\n  b'\n",             /* map value: the key column + 2 */
        "outer:\n  k: 'a\n\n    b'\n", /* nested: the nested key column + 2 */
    };
    const YeptrisScalarStyle styles[2] = {YEPTRIS_STYLE_PLAIN, YEPTRIS_STYLE_SINGLE_QUOTED};
    const char* const style_name[2] = {"PLAIN", "SINGLE_QUOTED"};
    const std::string a_nb = std::string("a\nb", 3);
    const std::string a_sp_b = "a b";
    yeptris_emit_options unwrap = opts1890(0, 0); /* width: the default 80 */
    yeptris_emit_options ref = opts1890(1, 0);    /* the default mode */
    for (int si = 0; si < 2; si++) {
        for (int pos = 0; pos < POS1890_COUNT; pos++) {
            std::string out = built1890(a_nb.data(), a_nb.size(), styles[si], pos, unwrap);
            std::string keep = built1890(a_nb.data(), a_nb.size(), styles[si], pos, ref);
            /* the unwrap bytes are the reference bytes (no fold fires) */
            EXPECT_EQ(out, keep) << style_name[si] << " at " << pos1890_name[pos];
            if (pos < POS1890_KEY) {
                EXPECT_EQ(out, want[pos]) << style_name[si] << " at " << pos1890_name[pos];
            }
            at1890 got = reparse1890(out, pos);
            EXPECT_TRUE(got.ok) << style_name[si] << " at " << pos1890_name[pos] << " [" << out
                                << "]";
            EXPECT_TRUE(got.hit) << style_name[si] << " at " << pos1890_name[pos];
            EXPECT_EQ(got.value, a_nb) << style_name[si] << " at " << pos1890_name[pos];
            /* the root row's silent-change shape, spelled out: the
             * value is "a\nb", NOT the folded "a b" */
            EXPECT_NE(got.value, a_sp_b) << style_name[si] << " at " << pos1890_name[pos];
        }
    }
}

/* (pin b) parse -> serialize_ex(block_fold = 0) -> parse for every
 * multiline style the parser can produce: the VALUE survives the unwrap
 * emission byte for byte. */
TEST(EmitUnwrap1890, ParsedMultilineScalarsRoundTrip) {
    struct src1890 {
        const char* y;
        const char* style;
        const char* v;
    };
    const src1890 cases[] = {
        {"k: 'a\n\n  b'\n", "single-quoted", "a\nb"},
        {"k: a\n\n  b\n", "plain", "a\nb"},
        {"k: |\n  a\n\n  b\n", "literal", "a\n\nb\n"},
        {"k: >\n  a\n\n  b\n", "folded", "a\nb\n"},
        {"k: \"a\n\n  b\"\n", "double-quoted", "a\nb"},
        {"- 'a\n\n  b'\n", "seq single-quoted", "a\nb"},
    };
    yeptris_emit_options unwrap = opts1890(0, 0);
    for (const src1890& c : cases) {
        /* value 1: the source document's own */
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d1 = yeptris_parse(c.y, strlen(c.y), &st);
        ASSERT_NE(d1, nullptr) << c.style << " [" << c.y << "]";
        size_t l1 = 0;
        char* out = yeptris_serialize_ex(d1, &unwrap, &l1);
        yeptris_document_free(d1);
        ASSERT_NE(out, nullptr) << c.style;
        const std::string emitted(out, l1);
        free(out);
        /* the unwrap emission must be a document yeptris can read */
        YeptrisDocument d2 = yeptris_parse(emitted.data(), emitted.size(), &st);
        ASSERT_NE(d2, nullptr) << c.style << " emitted [" << emitted << "]";
        YeptrisNode root2 = yeptris_document_root(d2, 0);
        YeptrisNode v2 = (root2 && yeptris_node_kind(root2) == YEPTRIS_NODE_MAPPING)
                             ? yeptris_node_map_get(root2, "k", 1)
                             : yeptris_node_seq_at(root2, 0);
        ASSERT_NE(v2, nullptr) << c.style << " emitted [" << emitted << "]";
        size_t vl2 = 0;
        const char* vb2 = yeptris_node_value(v2, &vl2);
        ASSERT_NE(vb2, nullptr) << c.style;
        const std::string got(vb2, vl2);
        yeptris_document_free(d2);
        /* the value the source carried, spelled out (a folded "a b"
         * would pass a naive round-trip: both parses would agree) */
        EXPECT_EQ(got, std::string(c.v)) << c.style << " emitted [" << emitted << "]";
    }
}

/* (pin c) best_width < 0 is the same unwrap door: the content break is
 * written multi-line whether the caller unwrapped with block_fold = 0,
 * with the negative width, or with both at once — and all three agree
 * byte for byte (no width is in play in any of them). */
TEST(EmitUnwrap1890, NegativeWidthIsTheSameDoor) {
    const std::string a_nb = std::string("a\nb", 3);
    const yeptris_emit_options doors[3] = {
        opts1890(0, 0),  /* block_fold = 0, width = the default 80 */
        opts1890(0, -1), /* block_fold = 0 AND width < 0 */
        opts1890(1, -1), /* the default fold route, width < 0 */
    };
    const char* const door_name[3] = {"block_fold=0", "block_fold=0 width=-1",
                                      "block_fold=1 width=-1"};
    const YeptrisScalarStyle styles[2] = {YEPTRIS_STYLE_PLAIN, YEPTRIS_STYLE_SINGLE_QUOTED};
    for (int di = 0; di < 3; di++) {
        for (int si = 0; si < 2; si++) {
            for (int pos = 0; pos < POS1890_COUNT; pos++) {
                std::string out = built1890(a_nb.data(), a_nb.size(), styles[si], pos, doors[di]);
                at1890 got = reparse1890(out, pos);
                EXPECT_TRUE(got.ok)
                    << door_name[di] << " at " << pos1890_name[pos] << " [" << out << "]";
                EXPECT_EQ(got.value, a_nb)
                    << door_name[di] << " at " << pos1890_name[pos] << " [" << out << "]";
            }
        }
    }
    /* and the three doors hand back the SAME bytes */
    for (int si = 0; si < 2; si++) {
        std::string a =
            built1890(a_nb.data(), a_nb.size(), styles[si], POS1890_MAP_VALUE, doors[0]);
        std::string b =
            built1890(a_nb.data(), a_nb.size(), styles[si], POS1890_MAP_VALUE, doors[1]);
        std::string c =
            built1890(a_nb.data(), a_nb.size(), styles[si], POS1890_MAP_VALUE, doors[2]);
        EXPECT_EQ(a, b);
        EXPECT_EQ(a, c);
    }
}

/* (pin d) "unwrapped" still means no WIDTH fold: a value whose content
 * break AND whose width both ask for a line break keeps its long line
 * and gains only the break's continuation indent — while block_fold = 1
 * at the same width folds it, so this is not a vacuous equality. */
TEST(EmitUnwrap1890, UnwrapStillNeverWidthFolds) {
    const std::string words = "aaa bbb ccc ddd eee fff ggg hhh iii jjj kkk lll mmm nnn ooo ppp";
    const std::string v = words + "\nb";
    yeptris_emit_options unwrap = opts1890(0, 20);
    yeptris_emit_options fold = opts1890(1, 20);
    std::string flat =
        built1890(v.data(), v.size(), YEPTRIS_STYLE_SINGLE_QUOTED, POS1890_MAP_VALUE, unwrap);
    EXPECT_EQ(flat, "k: '" + words + "\n\n  b'\n");
    std::string folded =
        built1890(v.data(), v.size(), YEPTRIS_STYLE_SINGLE_QUOTED, POS1890_MAP_VALUE, fold);
    EXPECT_NE(folded, flat) << "the width-20 fold must fire under block_fold = 1";
    /* ... and both carry the same data back */
    at1890 g1 = reparse1890(flat, POS1890_MAP_VALUE);
    at1890 g2 = reparse1890(folded, POS1890_MAP_VALUE);
    EXPECT_TRUE(g1.ok);
    EXPECT_TRUE(g2.ok);
    EXPECT_EQ(g1.value, v);
    EXPECT_EQ(g2.value, v);
}

/* (pin c) canonical mode stays byte-stable under both new options —
 * and the options cannot alter the fixed canonical form. */
TEST(EmitFold903, CanonicalByteStableUnderBothOptions) {
    const char* cases[] = {
        "a: 1\nb: [x, y]\nc:\n  d: 2\ntext: |\n  line one\n  line two\nk: plain words here\n",
        "- - 1\n  - 2\n- k: v\n",
    };
    for (const char* y : cases) {
        yeptris_emit_options opts = {
            sizeof(yeptris_emit_options), 1, 30, 0, 4, 1, 0, 0, 0, 0, 0, 0, 0};
        std::string c1 = ser_opts(y, opts);
        std::string c2 = ser_opts(c1.c_str(), opts);
        EXPECT_EQ(c1, c2) << "input [" << y << "] -> [" << c1 << "]";
        /* indent and block_fold cannot alter the fixed canonical form
         * (same width both sides — the 13B flow wrap is width-driven
         * and stays) */
        yeptris_emit_options opts_bare = {
            sizeof(yeptris_emit_options), 1, 30, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        EXPECT_EQ(ser_opts(y, opts_bare), c1);
    }
}

/* ---- #1894: the sequence item's own column --------------------------------
 *
 * A child collection's content column is derived in ONE place
 * (child_content_col, writer.c): parent column + the indent option, the
 * document root at 0. The "val_col - indent" pass-through that places a
 * key's sequence value at the key's own column lands BELOW the root
 * sentinel when that column is shallower than the indent option — a
 * sequence under a root-level key, at any indent > 2 — and the negative
 * column escaped into the walk: each item's continuation keys came out at
 * column 0 (the emission re-parsed to a different tree, or not at all) and
 * from indent 5 up the negative column reached the member pad's memset as
 * a size_t (SIGSEGV). Both arms are pinned here, across every indent value
 * the option accepts. */

namespace {

/* A data-only tree shape: kind + value bytes + child structure. Style,
 * tag and anchor are excluded — the emitter is free to re-style — so two
 * documents print the same shape iff they carry the same tree. */
std::string tree_shape1894(YeptrisNode n) {
    if (n == nullptr) {
        return "()";
    }
    std::string out = "k" + std::to_string((int)yeptris_node_kind(n)) + ":";
    size_t vlen = 0;
    const char* v = yeptris_node_value(n, &vlen);
    if (v != nullptr) {
        out += "v" + std::to_string(vlen) + ":";
        out.append(v, vlen);
    }
    size_t nkids = yeptris_node_children(n, nullptr, 0);
    out += "c" + std::to_string(nkids) + "[";
    std::vector<YeptrisNode> kids(nkids);
    size_t got = nkids > 0 ? yeptris_node_children(n, kids.data(), nkids) : 0;
    for (size_t i = 0; i < got; i++) {
        out += tree_shape1894(kids[i]);
    }
    out += "]";
    return out;
}

std::string doc_tree1894(YeptrisDocument d) {
    std::string out;
    size_t ndocs = yeptris_document_count(d);
    for (size_t i = 0; i < ndocs; i++) {
        out += tree_shape1894(yeptris_document_root(d, i));
    }
    return out;
}

/* the input's tree shape — the document is freed before the caller
 * asserts on the result */
std::string tree_of1894(const char* y) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    std::string shape = d != nullptr ? doc_tree1894(d) : std::string("<parse-failed>");
    yeptris_document_free(d);
    return shape;
}

/* One matrix cell: parse `y`, emit under `o`, re-parse the emission and
 * take (a) the re-parsed tree's shape, (b) the same options applied to it
 * again. Every document and buffer is released before the caller asserts
 * (the leaks --atExit gate; no parse inside an EXPECT). */
struct rt1894 {
    std::string out;   /* the emission under `o` */
    std::string shape; /* the re-parsed tree's shape; empty when it does not parse */
    std::string again; /* `o` on the re-parsed tree: the fixpoint bytes */
};

rt1894 round1894(const char* y, const yeptris_emit_options& o) {
    rt1894 r;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    if (d == nullptr) {
        r.out = "<parse-failed>";
        return r;
    }
    size_t len = 0;
    char* out = yeptris_serialize_ex(d, &o, &len);
    yeptris_document_free(d);
    if (out == nullptr) {
        r.out = "<emit-failed>";
        return r;
    }
    r.out.assign(out, len);
    free(out);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(r.out.data(), r.out.size(), &st2);
    if (back == nullptr) {
        return r; /* the emission is not a document yeptris can read */
    }
    r.shape = doc_tree1894(back);
    size_t len2 = 0;
    char* out2 = yeptris_serialize_ex(back, &o, &len2);
    yeptris_document_free(back);
    if (out2 != nullptr) {
        r.again.assign(out2, len2);
        free(out2);
    }
    return r;
}

yeptris_emit_options opts1894(int indent, int block_fold, int width) {
    yeptris_emit_options o = {sizeof(yeptris_emit_options), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    o.best_width = width;
    o.best_indent = indent;
    o.block_fold = block_fold;
    return o;
}

const char* const shapes1894_name[] = {
    "root key -> sequence of 2-key mappings",
    "the same, two items",
    "the same, indentless in the input",
    "root key -> sequence of 3-key mappings",
    "ROOT SEQUENCE of 2-key mappings (the #903 pin)",
    "nested two levels: top: -> k: -> sequence",
    "nested three levels",
    "props on the dash: - &x over a 2-key mapping",
    "tag on the dash: - !!map over a 2-key mapping",
    "props on the dash over a scalar item, plus an alias item",
    "a block scalar inside the item",
    "an empty mapping item after a 2-key item",
    "a nested sequence inside the item (as a mapping value)",
    "a sequence item that is a sequence",
    "a sequence item that is a sequence of 2-key mappings",
    "a scalar-only sequence under a root key (the shape that was right)",
    "two root keys, each with a sequence of 2-key mappings",
    "a long plain value inside the item (fold candidates)",
    "a null item after a 2-key item",
    "a deep chain: mapping -> sequence -> mapping -> sequence",
};
const char* const shapes1894_yaml[] = {
    "k:\n  - a: 1\n    b: 2\n",
    "k:\n  - a: 1\n    b: 2\n  - c: 3\n",
    "k:\n- a: 1\n  b: 2\n",
    "k:\n  - a: 1\n    b: 2\n    c: 3\n",
    "- a: 1\n  b: 2\n- c: 3\n",
    "top:\n  k:\n  - a: 1\n    b: 2\n",
    "top:\n  mid:\n    k:\n    - a: 1\n      b: 2\n",
    "k:\n  - &x\n    a: 1\n    b: 2\n",
    "k:\n  - !!map\n    a: 1\n    b: 2\n",
    "k:\n  - &x 1\n  - *x\n",
    "k:\n  - a: |\n      line one\n      line two\n    b: 2\n",
    "k:\n  - a: 1\n    b: 2\n  - {}\n",
    "k:\n  - a: 1\n    b:\n      - x\n      - y\n",
    "k:\n  - - 1\n    - 2\n",
    "k:\n  - - a: 1\n      b: 2\n",
    "k:\n  - a\n  - b\n",
    "k:\n  - a: 1\n    b: 2\nz:\n  - c: 3\n    d: 4\n",
    "k:\n  - a: one two three four five six seven eight nine ten eleven twelve\n    b: 2\n",
    "k:\n  - a: 1\n    b: 2\n  -\n",
    "a:\n  b:\n  - c: 1\n    d:\n    - e: 1\n      f: 2\n",
};

/* every value the option accepts: 2..9 honored, 0/1/10/out-of-range
 * clamped to the default 2 (EmitIndent903.ClampsOutOfRange) */
const int indents1894[] = {2, 3, 4, 5, 9, 10, 0, 1, -3};
const int widths1894[] = {0, -1, 20}; /* 0 = the default 80; -1 = never fold */

static_assert(sizeof(shapes1894_name) / sizeof(shapes1894_name[0]) ==
                  sizeof(shapes1894_yaml) / sizeof(shapes1894_yaml[0]),
              "the #1894 shape table carries one name per document");

} // namespace

/* (pin b) indent=4 shapes: libyaml parity for maps, indentless seq
 * values, seq-item levels, and literal pads. */
TEST(EmitIndent903, ShapesAt4) {
    yeptris_emit_options i4 = {sizeof(yeptris_emit_options), 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(ser_opts("a:\n  - 1\n  - 2\nb:\n    c: 3\n", i4), "a:\n- 1\n- 2\nb:\n    c: 3\n");
    EXPECT_EQ(ser_opts("- a: 1\n  b: 2\n- c: 3\n", i4), "-   a: 1\n    b: 2\n-   c: 3\n");
    EXPECT_EQ(ser_opts("- - 1\n  - 2\n- - 3\n", i4), "-   - 1\n    - 2\n-   - 3\n");
    EXPECT_EQ(ser_opts("a:\n  b:\n    c: 1\n", i4), "a:\n    b:\n        c: 1\n");
    /* literal pad: key column + indent, digit spells the pad */
    EXPECT_EQ(ser_opts("k: |\n  a\n  b\n", i4), "k: |\n    a\n    b\n");
    EXPECT_EQ(ser_opts("|-\n  a\n  b\n", i4), "|-\n    a\n    b\n");
    /* props-dash form: the dash stays bare, props ride it, and the
     * collection starts at the level column (libyaml's shape) */
    EXPECT_EQ(ser_opts("list:\n  - &x 1\n  - *x\n", i4), "list:\n- &x 1\n- *x\n");
    EXPECT_EQ(ser_opts("- &a\n  b: 1\n", i4), "- &a\n    b: 1\n");
    /* #1894: the same item shape UNDER A ROOT-LEVEL KEY. The dash is
     * indentless at column 0 and the item's first key rides the level
     * column — so every CONTINUATION key aligns under that first key, not
     * at the dash's column 0. Both fold modes: the shape is fold-inert. */
    yeptris_emit_options i4f = {sizeof(yeptris_emit_options), 0, 0, 0, 4, 1, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(ser_opts("k:\n  - a: 1\n    b: 2\n", i4), "k:\n-   a: 1\n    b: 2\n");
    EXPECT_EQ(ser_opts("k:\n  - a: 1\n    b: 2\n", i4f), "k:\n-   a: 1\n    b: 2\n");
    EXPECT_EQ(ser_opts("k:\n  - a: 1\n    b: 2\n  - c: 3\n", i4),
              "k:\n-   a: 1\n    b: 2\n-   c: 3\n");
    EXPECT_EQ(ser_opts("k:\n  - a: 1\n    b: 2\n  - c: 3\n", i4f),
              "k:\n-   a: 1\n    b: 2\n-   c: 3\n");
    /* the indentless INPUT spelling of the same tree */
    EXPECT_EQ(ser_opts("k:\n- a: 1\n  b: 2\n", i4), "k:\n-   a: 1\n    b: 2\n");
    /* the item's other nested-block forms under a root key: the level
     * column is the item's own, whichever arm writes the dash */
    EXPECT_EQ(ser_opts("k:\n  - - 1\n    - 2\n", i4), "k:\n-   - 1\n    - 2\n");
    EXPECT_EQ(ser_opts("k:\n  - - a: 1\n      b: 2\n", i4), "k:\n-   -   a: 1\n        b: 2\n");
    EXPECT_EQ(ser_opts("k:\n  - &x\n    a: 1\n    b: 2\n", i4), "k:\n- &x\n    a: 1\n    b: 2\n");
    EXPECT_EQ(ser_opts("k:\n  - !!map\n    a: 1\n    b: 2\n", i4),
              "k:\n- !!map\n    a: 1\n    b: 2\n");
    EXPECT_EQ(ser_opts("k:\n  - a: |\n      line one\n      line two\n    b: 2\n", i4),
              "k:\n-   a: |\n        line one\n        line two\n    b: 2\n");
    EXPECT_EQ(ser_opts("k:\n  - a: 1\n    b:\n      - x\n      - y\n", i4),
              "k:\n-   a: 1\n    b:\n    - x\n    - y\n");
}

/* (pin b) indent=4 emission re-parses to the same TREE. Parse success is
 * not the bar: the #1894 single-item emission parsed fine and had moved a
 * key out of the sequence item into the parent mapping, so the reference
 * bytes alone under-pinned it — the re-parsed tree is compared too. */
TEST(EmitIndent903, RoundTripsAt4) {
    const char* cases[] = {
        "a:\n  - 1\n  - 2\nb:\n    c: 3\n",
        "- a: 1\n  b: 2\n- c: 3\n",
        "- - 1\n  - 2\n- - 3\n",
        "a:\n  b:\n    c: 1\n",
        "k: |\n  a\n  b\n",
        "|-\n  a\n  b\n",
        "- &a\n  b: 1\n",
        /* #1894: a root-level key whose sequence value holds multi-key
         * mappings — the shape the indent-4 face tore apart */
        "k:\n  - a: 1\n    b: 2\n",
        "k:\n  - a: 1\n    b: 2\n  - c: 3\n",
        "k:\n  - &x\n    a: 1\n    b: 2\n",
        "k:\n  - a: |\n      line one\n      line two\n    b: 2\n",
    };
    yeptris_emit_options i4 = {sizeof(yeptris_emit_options), 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0};
    yeptris_emit_options default_opts = {
        sizeof(yeptris_emit_options), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    for (const char* y : cases) {
        const std::string want = tree_of1894(y);
        rt1894 r = round1894(y, i4);
        EXPECT_FALSE(r.shape.empty()) << "indent=4 output does not re-parse: [" << r.out << "]";
        EXPECT_EQ(r.shape, want) << "indent=4 output re-parsed to a different TREE for [" << y
                                 << "] -> [" << r.out << "]";
        EXPECT_EQ(r.again, r.out) << "indent=4 is not a fixpoint for [" << y << "]";
        /* the default walk of the re-parsed document is the reference
         * shape (the pre-#1894 pin, kept) */
        std::string s1 = ser_opts(y, default_opts);
        rt1894 dflt = round1894(r.out.c_str(), default_opts);
        EXPECT_EQ(dflt.out, s1) << "for [" << y << "]";
    }
}

/* #1894 (pin a): the item's continuation column follows the indent option
 * for EVERY value it accepts — 2..9 honored, out of range clamped to the
 * default 2. Pre-fix: 3 and 4 emitted the continuation at a column too
 * shallow (4: column 0, a different tree), and from 5 up the negative
 * content column reached the member pad's memset as a size_t (SIGSEGV). */
TEST(EmitIndent1894, ContinuationColumnFollowsTheIndentOption) {
    const char* y = "k:\n  - a: 1\n    b: 2\n";
    const std::string want_tree = tree_of1894(y);
    for (int indent = 2; indent <= 9; indent++) {
        for (int fold = 0; fold <= 1; fold++) {
            rt1894 r = round1894(y, opts1894(indent, fold, 0));
            std::string want = "k:\n-" + std::string((size_t)(indent - 1), ' ') + "a: 1\n" +
                               std::string((size_t)indent, ' ') + "b: 2\n";
            EXPECT_EQ(r.out, want) << "best_indent = " << indent << ", block_fold = " << fold;
            EXPECT_EQ(r.shape, want_tree)
                << "best_indent = " << indent << ", block_fold = " << fold;
        }
    }
    /* out of range rides the default 2 — the same clamp as
     * EmitIndent903.ClampsOutOfRange, on this shape */
    const int clamped[] = {-3, 0, 1, 10, 99};
    for (size_t i = 0; i < sizeof(clamped) / sizeof(clamped[0]); i++) {
        for (int fold = 0; fold <= 1; fold++) {
            rt1894 r = round1894(y, opts1894(clamped[i], fold, 0));
            EXPECT_EQ(r.out, "k:\n- a: 1\n  b: 2\n")
                << "best_indent = " << clamped[i] << ", block_fold = " << fold;
            EXPECT_EQ(r.shape, want_tree)
                << "best_indent = " << clamped[i] << ", block_fold = " << fold;
        }
    }
}

/* #1894 (pin c): the same negative column reached emit_node_p's SCALAR tail,
 * whose `parent_col < 0` test means DOCUMENT ROOT — so from indent 3 up an
 * anchored EMPTY scalar item under a root-level key rendered as the
 * root-empty double-quoted form ("- &x \"\""). The tree survived it (the
 * sweep's verdict stayed OK), but the indent option had chosen a scalar's
 * STYLE; it never may. A scalar item's bytes are indent-invariant: the dash
 * is at the key's column and the spelling is the indent-2 one. */
TEST(EmitIndent1894, TheIndentOptionDoesNotChooseAStyle) {
    struct {
        const char* yaml;
        const char* at2; /* the emission at indent 2 — the reference spelling */
    } cases[] = {
        {"k:\n  - &x\n", "k:\n- &x \n"},
        {"k:\n  - ''\n", "k:\n- ''\n"},
        {"k:\n  - \"\"\n", "k:\n- \"\"\n"},
        {"k:\n  - &x 1\n  - *x\n", "k:\n- &x 1\n- *x\n"},
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        const std::string want_tree = tree_of1894(cases[c].yaml);
        for (int indent = 2; indent <= 9; indent++) {
            for (int fold = 0; fold <= 1; fold++) {
                rt1894 r = round1894(cases[c].yaml, opts1894(indent, fold, 0));
                EXPECT_EQ(r.out, cases[c].at2) << "best_indent = " << indent << ", block_fold "
                                               << fold << " for [" << cases[c].yaml << "]";
                EXPECT_EQ(r.shape, want_tree)
                    << "best_indent = " << indent << ", block_fold " << fold;
            }
        }
    }
}

/* #1894 (pin b): the acceptance matrix — every indent value the option
 * accepts x both block_fold modes x three widths x twenty shapes, each cell
 * tree-equal to its input and a fixpoint. The root-sequence and nested
 * shapes are the ones that were already right: they must not move. */
TEST(EmitIndent1894, TreeEqualAcrossTheMatrix) {
    const size_t nshapes = sizeof(shapes1894_yaml) / sizeof(shapes1894_yaml[0]);
    const size_t nindents = sizeof(indents1894) / sizeof(indents1894[0]);
    const size_t nwidths = sizeof(widths1894) / sizeof(widths1894[0]);
    for (size_t s = 0; s < nshapes; s++) {
        const std::string want = tree_of1894(shapes1894_yaml[s]);
        ASSERT_NE(want, "<parse-failed>") << shapes1894_name[s];
        for (size_t ii = 0; ii < nindents; ii++) {
            for (int fold = 0; fold <= 1; fold++) {
                for (size_t wi = 0; wi < nwidths; wi++) {
                    const int indent = indents1894[ii];
                    const int width = widths1894[wi];
                    rt1894 r = round1894(shapes1894_yaml[s], opts1894(indent, fold, width));
                    EXPECT_FALSE(r.shape.empty())
                        << shapes1894_name[s] << " [indent " << indent << ", block_fold " << fold
                        << ", best_width " << width << "] does not re-parse: [" << r.out << "]";
                    EXPECT_EQ(r.shape, want)
                        << shapes1894_name[s] << " [indent " << indent << ", block_fold " << fold
                        << ", best_width " << width << "] -> [" << r.out << "]";
                    EXPECT_EQ(r.again, r.out)
                        << shapes1894_name[s] << " [indent " << indent << ", block_fold " << fold
                        << ", best_width " << width << "] is not a fixpoint";
                }
            }
        }
    }
}

/* out-of-range indents ride the default 2 (libyaml's clamp). */
TEST(EmitIndent903, ClampsOutOfRange) {
    yeptris_emit_options i1 = {sizeof(yeptris_emit_options), 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0};
    yeptris_emit_options i0 = {sizeof(yeptris_emit_options), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    yeptris_emit_options i10 = {sizeof(yeptris_emit_options), 0, 0, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0};
    yeptris_emit_options i9 = {sizeof(yeptris_emit_options), 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(ser_opts("a:\n  b: 1\n", i1), "a:\n  b: 1\n");
    EXPECT_EQ(ser_opts("a:\n  b: 1\n", i0), "a:\n  b: 1\n");
    EXPECT_EQ(ser_opts("a:\n  b: 1\n", i10), "a:\n  b: 1\n");
    /* 9 is honored */
    EXPECT_EQ(ser_opts("a:\n  b: 1\n", i9), "a:\n         b: 1\n");
    /* a pre-#903 struct size keeps the default */
    yeptris_emit_options old_shape = {16, 0, 0, 0, 7, 7, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(ser_opts("a:\n  b: 1\n", old_shape), "a:\n  b: 1\n");
}

/* the streaming route folds identically to the buffered one. */
TEST(EmitFold903, StreamMatchesBufferedWithFold) {
    const char* y = "key: aaa bbb ccc ddd eee fff ggg hhh iii jjj kkk lll mmm nnn ooo ppp\n"
                    "list:\n  - aa bb cc dd ee ff gg hh ii jj kk ll mm nn oo pp qq rr ss tt\n"
                    "  - plain second item\n";
    yeptris_emit_options opts = {sizeof(yeptris_emit_options), 0, 40, 0, 2, 1, 0, 0, 0, 0, 0, 0, 0};
    std::string buffered = ser_opts(y, opts);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    SinkAcc acc;
    size_t slen = yeptris_serialize_stream(doc, &opts, sink_append, &acc);
    EXPECT_EQ(slen, buffered.size());
    EXPECT_EQ(acc.out, buffered);
    yeptris_document_free(doc);
}

/* The fold column counts characters (code points), not bytes, like
 * libyaml's emitter->column. Reference bytes are Psych.dump /
 * Psych::Nodes#to_yaml (libyaml) on the same data. */
TEST(EmitFold903, MultibyteFoldsByCharacterColumn) {
    yeptris_emit_options opts = {sizeof(yeptris_emit_options), 0, 80, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
#define RUS                                                                                        \
    "\xD0\xBF\xD1\x80\xD0\xBE\xD1\x86\xD0\xB5\xD1\x81\xD1\x81 "                                    \
    "\xD0\xBF\xD0\xBE\xD0\xB3\xD0\xBB\xD0\xBE\xD1\x89\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F "            \
    "\xD0\xB0\xD1\x82\xD0\xBC\xD0\xBE\xD1\x81\xD1\x84\xD0\xB5\xD1\x80\xD0\xBD\xD1\x8B\xD0\xBC\xD0" \
    "\xB8 \xD0\xB3\xD0\xB0\xD0\xB7\xD0\xB0\xD0\xBC\xD0\xB8 "                                       \
    "\xD1\x8D\xD0\xBB\xD0\xB5\xD0\xBA\xD1\x82\xD1\x80\xD0\xBE\xD0\xBC\xD0\xB0\xD0\xB3\xD0\xBD\xD0" \
    "\xB8\xD1\x82\xD0\xBD\xD0\xBE\xD0\xB3\xD0\xBE "                                                \
    "\xD0\xB8\xD0\xB7\xD0\xBB\xD1\x83\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F"
    /* "процесс поглощения атмосферными газами электромагнитного
     * излучения": 66 characters, 127 bytes */
    ASSERT_EQ(strlen(RUS), 127u);

    /* glossarist's localized concept: the content line is 79
     * characters (140 bytes) — under the width, so it stays whole */
    const char* gl = "data:\n  definition:\n  - content: " RUS "\n";
    EXPECT_EQ(ser_opts(gl, opts), gl);

    /* past the width the break lands where libyaml's does: after the
     * 88th character, not the 50th byte-column word */
    EXPECT_EQ(ser_opts("k: " RUS " " RUS "\n", opts),
              "k: " RUS " \xD0\xBF\xD1\x80\xD0\xBE\xD1\x86\xD0\xB5\xD1\x81\xD1\x81 "
              "\xD0\xBF\xD0\xBE\xD0\xB3\xD0\xBB\xD0\xBE\xD1\x89\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F\n  "
              "\xD0\xB0\xD1\x82\xD0\xBC\xD0\xBE\xD1\x81\xD1\x84\xD0\xB5\xD1\x80\xD0\xBD\xD1\x8B\xD0"
              "\xBC\xD0\xB8 \xD0\xB3\xD0\xB0\xD0\xB7\xD0\xB0\xD0\xBC\xD0\xB8 "
              "\xD1\x8D\xD0\xBB\xD0\xB5\xD0\xBA\xD1\x82\xD1\x80\xD0\xBE\xD0\xBC\xD0\xB0\xD0\xB3\xD0"
              "\xBD\xD0\xB8\xD1\x82\xD0\xBD\xD0\xBE\xD0\xB3\xD0\xBE "
              "\xD0\xB8\xD0\xB7\xD0\xBB\xD1\x83\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F\n");

    /* the single-quoted walk counts the same way */
    EXPECT_EQ(ser_opts("k: '" RUS " " RUS "'\n", opts),
              "k: '" RUS " \xD0\xBF\xD1\x80\xD0\xBE\xD1\x86\xD0\xB5\xD1\x81\xD1\x81 "
              "\xD0\xBF\xD0\xBE\xD0\xB3\xD0\xBB\xD0\xBE\xD1\x89\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F\n  "
              "\xD0\xB0\xD1\x82\xD0\xBC\xD0\xBE\xD1\x81\xD1\x84\xD0\xB5\xD1\x80\xD0\xBD\xD1\x8B\xD0"
              "\xBC\xD0\xB8 \xD0\xB3\xD0\xB0\xD0\xB7\xD0\xB0\xD0\xBC\xD0\xB8 "
              "\xD1\x8D\xD0\xBB\xD0\xB5\xD0\xBA\xD1\x82\xD1\x80\xD0\xBE\xD0\xBC\xD0\xB0\xD0\xB3\xD0"
              "\xBD\xD0\xB8\xD1\x82\xD0\xBD\xD0\xBE\xD0\xB3\xD0\xBE "
              "\xD0\xB8\xD0\xB7\xD0\xBB\xD1\x83\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F'\n");
#undef RUS

    /* CJK: three-byte characters; twenty space-separated 4-character
     * words fold after the 16th (column 82), as libyaml does */
#define CJK4 "\xE6\x95\xB0\xE5\xAD\xA6\xE5\x85\xAC\xE5\xBC\x8F" /* 数学公式 */
#define CJK4x4 CJK4 " " CJK4 " " CJK4 " " CJK4
    EXPECT_EQ(ser_opts("k: " CJK4x4 " " CJK4x4 " " CJK4x4 " " CJK4x4 " " CJK4x4 "\n", opts),
              "k: " CJK4x4 " " CJK4x4 " " CJK4x4 " " CJK4x4 "\n  " CJK4x4 "\n");
    EXPECT_EQ(ser_opts("k: '" CJK4x4 " " CJK4x4 " " CJK4x4 " " CJK4x4 " " CJK4x4 "'\n", opts),
              "k: '" CJK4x4 " " CJK4x4 " " CJK4x4 " " CJK4x4 "\n  " CJK4x4 "'\n");
#undef CJK4x4
#undef CJK4
}

/* #168: a TAGGED literal-styled scalar keeps the block form even
 * single-line (psych's !binary base64 body); an untagged single-line
 * literal re-emits plain (libyaml parity, pinned above). */
TEST(Emit, TaggedLiteralKeepsBlockForm) {
    YeptrisStatus st = YEPTRIS_OK;
    const char* y = "--- !binary |-\n  YbBimGM=\n";
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(d, nullptr);
    size_t len = 0;
    char* out = yeptris_serialize(d, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_STREQ(out, "!binary |-\n  YbBimGM=\n");
    yeptris_free(out);
    yeptris_document_free(d);
}

TEST(Emit, PlainNegativeNumbers) {
    /* '-' only indicates before a blank: -5 and -.inf are plain
     * (libyaml parity; the old table quoted every '-'-leading text) */
    struct {
        const char* value;
        const char* want;
    } cases[] = {
        {"-5", "-5"}, {"-.inf", "-.inf"}, {"-2.5e+300", "-2.5e+300"}, {"?x", "?x"},
        {"-", "'-'"}, {"- x", "'- x'"},   {"? x", "'? x'"},
    };
    for (const auto& c : cases) {
        YeptrisDocument doc = yeptris_document_new();
        ASSERT_NE(doc, nullptr);
        YeptrisNode root = yeptris_node_new_mapping(doc);
        ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
        YeptrisNode v = yeptris_node_new_scalar(doc, c.value, strlen(c.value), YEPTRIS_STYLE_PLAIN);
        ASSERT_NE(v, nullptr);
        ASSERT_EQ(yeptris_node_map_add(root, "k", 1, v), YEPTRIS_OK);
        size_t len = 0;
        char* out = yeptris_serialize(doc, &len);
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(std::string(out, len), std::string("k: ") + c.want + "\n") << c.value;
        free(out);
        yeptris_document_free(doc);
    }
}

/* #182 regression: the writer's grow trigger left no terminator slot,
 * so a serialized size landing exactly on the buffer capacity wrote
 * the closing NUL one byte past the allocation — the first byte of
 * the next heap block's header. Corrupt deterministic, detected
 * later (a malloc checksum botch at an unrelated free), which is why
 * it presented as a load/GC-timing flake for years of emit changes.
 * Sweep lengths through both doubling boundaries on a BUILT document
 * (est=256: the dump path's shape — the parse route's est=input+64
 * never grows on plain round trips). */
TEST(Emit, TerminatorSlotSurvivesEveryBoundaryLength) {
    for (int n = 240; n <= 1200; n++) {
        YeptrisDocument doc = yeptris_document_new();
        ASSERT_NE(doc, nullptr);
        YeptrisNode root = yeptris_node_new_mapping(doc);
        ASSERT_NE(root, nullptr);
        ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
        std::string long_scalar(n, 'x');
        YeptrisNode val =
            yeptris_node_new_scalar(doc, long_scalar.data(), (size_t)n, YEPTRIS_STYLE_PLAIN);
        ASSERT_NE(val, nullptr);
        ASSERT_EQ(yeptris_node_map_add(root, "k", 1, val), YEPTRIS_OK);

        size_t len = 0;
        char* out = yeptris_serialize(doc, &len);
        ASSERT_NE(out, nullptr) << "n=" << n;
        /* the emitter folds nothing here: one line "k: xxx...\n" */
        ASSERT_EQ(len, (size_t)n + 4) << "n=" << n;
        EXPECT_EQ(out[len], '\0') << "n=" << n; /* ASAN: in-bounds */
        std::string body(out, len);
        yeptris_free(out);

        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument back = yeptris_parse(body.data(), body.size(), &st);
        ASSERT_NE(back, nullptr) << "n=" << n;
        YeptrisNode r2 = yeptris_document_root(back, 0);
        ASSERT_NE(r2, nullptr);
        YeptrisNode v2 = yeptris_node_map_get(r2, "k", 1);
        ASSERT_NE(v2, nullptr);
        size_t bl = 0;
        const char* bv = yeptris_node_value(v2, &bl);
        ASSERT_EQ(bl, (size_t)n) << "n=" << n;
        EXPECT_EQ(memcmp(bv, long_scalar.data(), (size_t)n), 0) << "n=" << n;
        yeptris_document_free(back);
        yeptris_document_free(doc);
    }
}

/* #352: the plain-safety interior scan is SWAR — differential-pinned
 * against a reference byte loop over adversarial alphabets at every
 * length around the 8-byte word boundaries, plus the head rules. A
 * mask bug shows up as a disagreement, not as silent misquoting. */
#include "emit/style.h"

namespace {
int plain_safe_reference(const char* p, uint32_t len) {
    if (len == 0)
        return 0;
    auto blank = [](char c) { return c == ' ' || c == '\t'; };
    if (blank(p[0]) || blank(p[len - 1]))
        return 0;
    switch (p[0]) {
    case ',':
    case '[':
    case ']':
    case '{':
    case '}':
    case '#':
    case '&':
    case '*':
    case '!':
    case '|':
    case '>':
    case '\'':
    case '"':
    case '%':
    case '@':
    case '`':
        return 0;
    case '-':
    case '?':
        if (len == 1 || blank(p[1]))
            return 0;
        break;
    default:
        break;
    }
    for (uint32_t i = 0; i < len; i++) {
        char c = p[i];
        if (c == '\n' || c == '\r' || c == '\t')
            return 0;
        if (c == ':' && (i + 1 >= len || blank(p[i + 1])))
            return 0;
        if (c == '#' && i > 0 && blank(p[i - 1]))
            return 0;
    }
    if (len == 3 && (memcmp(p, "---", 3) == 0 || memcmp(p, "...", 3) == 0))
        return 0;
    return 1;
}
} /* namespace */

TEST(EmitStyle, PlainSafeSwarMatchesReference) {
    const std::string alphabet = "ab: #\t-\n.?";
    uint64_t seed = 0x9E3779B9ull;
    auto next = [&seed]() {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return (uint32_t)(seed >> 33);
    };
    /* exhaustive short strings over a 3-char core, all lengths 0..24 */
    const std::string core = "a: #";
    for (uint32_t len = 0; len <= 24; len++) {
        uint64_t variants = 1ull << (2 * (len > 8 ? 8 : len));
        for (uint64_t v = 0; v < variants; v++) {
            std::string s;
            uint64_t bits = v;
            for (uint32_t j = 0; j < len; j++) {
                s += core[bits & 3u];
                bits >>= 2;
                if (j == 7 && len > 8)
                    s += core[(v >> 13) & 3u]; /* boundary flavors */
            }
            ASSERT_EQ(yep_style_plain_safe(s.data(), (uint32_t)s.size()),
                      plain_safe_reference(s.data(), (uint32_t)s.size()))
                << "len=" << len << " v=" << v << " s='" << s << "'";
        }
        /* random long strings over the full alphabet */
        for (int r = 0; r < 200; r++) {
            std::string s;
            for (uint32_t j = 0; j < len + 8; j++) {
                s += alphabet[next() % alphabet.size()];
            }
            ASSERT_EQ(yep_style_plain_safe(s.data(), (uint32_t)s.size()),
                      plain_safe_reference(s.data(), (uint32_t)s.size()))
                << "len=" << s.size() << " s='" << s << "'";
        }
    }
    /* the head rules, exact */
    EXPECT_EQ(yep_style_plain_safe("", 0), 0);
    EXPECT_EQ(yep_style_plain_safe(" x", 2), 0);
    EXPECT_EQ(yep_style_plain_safe("x ", 2), 0);
    EXPECT_EQ(yep_style_plain_safe("---", 3), 0);
    EXPECT_EQ(yep_style_plain_safe("...", 3), 0);
    EXPECT_EQ(yep_style_plain_safe("---x", 4), 1);
    EXPECT_EQ(yep_style_plain_safe("-5", 2), 1);
    EXPECT_EQ(yep_style_plain_safe("-", 1), 0);
    EXPECT_EQ(yep_style_plain_safe("?", 1), 0);
    EXPECT_EQ(yep_style_plain_safe("?x", 2), 1);
    EXPECT_EQ(yep_style_plain_safe(":name", 5), 1);
    EXPECT_EQ(yep_style_plain_safe(": name", 6), 0);
    EXPECT_EQ(yep_style_plain_safe("#x", 2), 0);
    EXPECT_EQ(yep_style_plain_safe("a#b", 3), 1);
}

TEST(Emit, BlockKeepWsLastLineSpellsOneExtraBreak) {
    /* the nightly's round 32 (crash-90c98918, shrunk to 10 bytes:
     * "|+\n:\n \t\n\n\n"): HISTORY — the reader used to swallow the
     * own break of a whitespace-only tab-carrying last line and the
     * spelling compensated with one extra break (written N+1 read N);
     * the reader counts its own break now (the round-37 fix), the
     * compensation is gone, and written N reads N. The pin stays as
     * the two-pass byte-stability gate on the tab twin. */
    const char* y = "|+\n:\n \t\n\n\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(d, nullptr) << yeptris_last_error(NULL, NULL);
    size_t len = 0;
    char* s1 = yeptris_serialize(d, &len);
    ASSERT_NE(s1, nullptr);
    YeptrisDocument d2 = yeptris_parse(s1, len, &st);
    ASSERT_NE(d2, nullptr) << "emitted YAML must re-parse\n" << std::string(s1, len);
    size_t len2 = 0;
    char* s2 = yeptris_serialize(d2, &len2);
    ASSERT_NE(s2, nullptr);
    ASSERT_EQ(len2, len) << std::string(s1, len);
    EXPECT_EQ(memcmp(s1, s2, len), 0);
    free(s2);
    yeptris_document_free(d2);
    free(s1);
    yeptris_document_free(d);

    /* the spaces-only twin reads 1:1 — no extra break, still stable */
    const char* sp = "|+\n+;+\n \n\n";
    YeptrisDocument dsp = yeptris_parse(sp, strlen(sp), &st);
    ASSERT_NE(dsp, nullptr) << yeptris_last_error(NULL, NULL);
    std::string want = ser(dsp);
    yeptris_document_free(dsp);
    EXPECT_EQ(roundtrip(sp), want);
}

TEST(Emit, BlockKeepTabContentLastLineReadsOneToOne) {
    /* the nightly's round 33 (yeptris#711, crash-306b67eb): the #709
     * extra-break law keyed on ANY tab in the last body line — but a
     * CONTENT last line that merely carries a tab ("|+\n \n \t:\n\t
     * \n\t\n\n": the last content line is "\t:") reads its own break
     * 1:1, so the extra break made the value GROW one break per pass
     * (16 -> 17 -> 18 bytes). The law is for WHITESPACE-ONLY tab-led
     * last lines; content lines spell trail breaks 1:1. */
    const char* y = "|+\n \n \t:\n\t \n\t\n\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(d, nullptr) << yeptris_last_error(NULL, NULL);
    std::string want = ser(d);
    yeptris_document_free(d);
    /* three passes: the growth bug made every pass one byte longer */
    EXPECT_EQ(roundtrip(y), want);
    YeptrisDocument d2 = yeptris_parse(want.data(), want.size(), &st);
    ASSERT_NE(d2, nullptr) << "pass2 must parse\n" << want;
    std::string want2 = ser(d2);
    yeptris_document_free(d2);
    EXPECT_EQ(want2, want) << "the keep value must not grow across passes";
}

TEST(Emit, TrailingColonAnchorOnCollectionIsUnserializable) {
    /* the nightly's round 31 (crash-66a513ea, shrunk to 33 bytes): an
     * anchor whose name ends in ':' spelled directly before a
     * collection ("&: [[]]") re-lexes as props + the key indicator --
     * the riding/yield law reads the colon as the separator at the
     * follower, so every spelling parses to a different tree ("k: &:
     * [[1]]" fails its own re-parse). There is no spell for the
     * shape: serialize fails rather than emitting an unstable form.
     * A scalar node keeps riding raw ("k: &n: v" is byte-stable,
     * 2SXE). */
    /* the artifact's own tree (the fused route glues the anchor onto
     * the following collection; the shrunk form needs the triple
     * repetition to reach that route) */
    const char* y = ":\n[]\n{}\n:\n[]\n{}\n:\n[]\n{}\n: &:\n- []";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(d, nullptr) << yeptris_last_error(NULL, NULL);
    size_t len = 0;
    EXPECT_EQ(yeptris_serialize(d, &len), nullptr);
    yeptris_document_free(d);

    /* the unglued twin parses to separate nodes and stays parseable */
    const char* sep = ": &:\n[]";
    EXPECT_NE(roundtrip(sep), "(parse-failed)");

    /* the scalar twin stays spellable and byte-stable */
    const char* sv = "k: &n: v\n";
    YeptrisDocument dsv = yeptris_parse(sv, strlen(sv), &st);
    ASSERT_NE(dsv, nullptr) << yeptris_last_error(NULL, NULL);
    std::string want = ser(dsv);
    yeptris_document_free(dsv);
    EXPECT_EQ(roundtrip(sv), want);
}

TEST(Emit, TrailingBreakScalarRidesSingleQuoted) {
    /* #1264's family A (the lutaml-model emitter-parity report):
     * libyaml's analyze keeps single_quoted_allowed through plain line
     * breaks - only special_characters, space_break (a space
     * immediately before a break) and break_space (a break immediately
     * followed by a space) kill it - so a plain-unsafe trailing-break
     * VALUE rides single-quoted with the clip's blank-line rendering
     * ('x y z\n\n  ', psych byte-exact), never double-quoted. The old
     * route jumped straight to DQ for every multiline scalar, and the
     * dq-forced special set conflated the breaks with the controls. */
    YeptrisDocument d = yeptris_document_new();
    ASSERT_NE(d, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(d);
    const char* v = "x y z\n";
    YeptrisNode val = yeptris_node_new_scalar(d, v, 6, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add(root, "a", 1, val), YEPTRIS_OK);
    ASSERT_EQ(yeptris_document_set_root(d, root), YEPTRIS_OK);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(d, &l1);
    ASSERT_NE(s1, nullptr);
    const char* want = "a: 'x y z\n\n  '\n";
    ASSERT_EQ(std::string(s1, l1), std::string(want));
    /* the emitted form re-parses (single-quoted clip: one content
     * break per blank line) and re-serializes byte-identically */
    /* the parse borrows the input's bytes (zero-copy views) — s1 is
     * freed only after d2's own serialize materialized its DOM */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d2 = yeptris_parse(s1, l1, &st);
    ASSERT_NE(d2, nullptr);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t l2 = 0;
    char* s2 = yeptris_serialize(d2, &l2);
    ASSERT_NE(s2, nullptr);
    ASSERT_EQ(std::string(s2, l2), std::string(want));
    free(s2);
    free(s1);
    yeptris_document_free(d2);
    yeptris_document_free(d);

    /* the space_break control: a space immediately before the break
     * kills single_quoted_allowed in libyaml - the value stays DQ */
    YeptrisDocument d3 = yeptris_document_new();
    ASSERT_NE(d3, nullptr);
    YeptrisNode root3 = yeptris_node_new_mapping(d3);
    const char* vb = "x \ny";
    YeptrisNode val3 = yeptris_node_new_scalar(d3, vb, 4, YEPTRIS_STYLE_PLAIN);
    ASSERT_EQ(yeptris_node_map_add(root3, "a", 1, val3), YEPTRIS_OK);
    ASSERT_EQ(yeptris_document_set_root(d3, root3), YEPTRIS_OK);
    size_t l3 = 0;
    char* s3 = yeptris_serialize(d3, &l3);
    ASSERT_NE(s3, nullptr);
    ASSERT_EQ(std::string(s3, l3), "a: \"x \\ny\"\n");
    free(s3);
    yeptris_document_free(d3);
}

TEST(Emit, RawLsPsValueRidesQuoted) {
    /* the nightly's round 18 (run 39587656699, crash-1e79b2e3): since
     * the quote-aware normalizer (#638) a quoted scalar's value can
     * carry a raw U+2028/U+2029/U+0085 — emitted PLAIN it re-parses as
     * a line break ("emitted YAML must re-parse" is the roundtrip
     * invariant). plain_safe now refuses plain for any span holding
     * one. */
    const char* y = "k: \"a\xe2\x80\xa8"
                    "b\"\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(d, nullptr);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(d, &l1);
    ASSERT_NE(s1, nullptr);
    EXPECT_TRUE(strstr(s1, "\\L") != NULL ||
                strstr(s1, "\xe2\x80\xa8") != NULL);                  /* carried escaped or raw */
    EXPECT_TRUE(strchr(s1, '\'') != NULL || strchr(s1, '"') != NULL); /* quoted */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument d2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(d2, nullptr); /* emitted YAML must re-parse */
    size_t l2 = 0;
    char* s2 = yeptris_serialize(d2, &l2);
    ASSERT_NE(s2, nullptr);
    ASSERT_EQ(l1, l2); /* and byte-stable */
    EXPECT_EQ(memcmp(s1, s2, l1), 0);
    free(s1);
    free(s2);
    yeptris_document_free(d2);
    yeptris_document_free(d);
}

TEST(Emit, AnchorNameWithNormalizeSubjectBytesIsUnserializable) {
    /* the nightly's round 39 (crash-8df48a71, 12-byte core:
     * "P,\" : & ") pinned parse-OK + serialize-fails for an anchor
     * whose NAME carried a raw LS/PS. The r69/r70 scan law (libyaml's
     * IS_BLANKZ) ends the name AT the break instead: "&<PS>" is an
     * EMPTY anchor name and the parse rejects it (libyaml: "did not
     * find expected alphabetic or numeric character"); the NEL twin
     * rides the same law plus the ledgered NEL-break family. A plain
     * name keeps riding. */
    const char* y = "P,\"\xe2\x80\xa9: &\xe2\x80\xa9";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    EXPECT_EQ(d, nullptr);
    if (d != nullptr) {
        yeptris_document_free(d);
    }

    /* the NEL twin: the name ends at the NEL and the residual value
     * line errors (the ledgered NEL-break gray zone) */
    const char* nel = "k: &a\xc2\x85z v\n";
    YeptrisDocument dn = yeptris_parse(nel, strlen(nel), &st);
    EXPECT_EQ(dn, nullptr);
    if (dn != nullptr) {
        yeptris_document_free(dn);
    }

    /* a plain name keeps riding */
    const char* plain = "k: &ok v\nb: *ok\n";
    YeptrisDocument dp = yeptris_parse(plain, strlen(plain), &st);
    ASSERT_NE(dp, nullptr);
    std::string want = ser(dp);
    yeptris_document_free(dp);
    EXPECT_EQ(roundtrip(plain), want);
}

TEST(Emit, AnchorNameNormalizeSubjectOnLineTailPropsIsUnserializable) {
    /* the round-45 bonus catch (crash-5f467aa0, 12-byte core:
     * "8,\":: &<PS>\n-"): the reader folds a PS-named anchor onto the
     * FOLLOWING collection, and the collection's props spell through
     * the LINE-TAIL path (emit_props_tail) -- which bypassed every
     * anchor-name law and spelled the PS raw. The re-parse's break
     * normalization turns it into '&<break>' and dies. The laws now
     * route through one shared check on every anchor write path. */
    const char* y = "8,\":: &\xe2\x80\xa9\n-";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_ex(y, strlen(y), nullptr, &st);
    if (d != nullptr) {
        size_t len = 0;
        EXPECT_EQ(yeptris_serialize(d, &len), nullptr);
        yeptris_document_free(d);
    }
}

TEST(Emit, AnchorNameTailColonBlockStyleIsUnserializable) {
    /* the nightly's round 44 (crash-07ad9ecc, 8-byte core:
     * "&:\n! |\n:\n") pinned the riding parse of the ':'-only anchor
     * name with the block header behind it. The r228 props-led
     * follower law un-consumes the riding colon (the crossed "! |"
     * run is the value's own property), which empties the ':'-only
     * name — and the parse now REJECTS, matching libyaml ("did not
     * find expected alphabetic or numeric character"; ':' is outside
     * its anchor charset too). The unserializable-block concern
     * dissolves: there is no tree to spell. The inline rider stays
     * stable. */
    const char* y = "&:\n! |\n:\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_ex(y, strlen(y), nullptr, &st);
    EXPECT_EQ(d, nullptr) << y;
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << y;
    yeptris_document_free(d);

    /* the inline rider keeps riding */
    const char* rider = "k: &n: v\n";
    YeptrisDocument dr = yeptris_parse(rider, strlen(rider), &st);
    ASSERT_NE(dr, nullptr);
    std::string want = ser(dr);
    yeptris_document_free(dr);
    EXPECT_EQ(roundtrip(rider), want);
}

TEST(Emit, AnchorNameTailColonEmptyValueSpellsQuoted) {
    /* the r358 nightly (run 45040187068, main dd156125, crash-
     * 753f0d6ec8ce167d93ae14aec28d24caa4eda111): the round-44
     * trailing-colon law assumed the inline rider always spells
     * same-line content ("k: &n: v"), but an EMPTY inline value
     * spells as NOTHING (issue #290's null rendering) — the anchor
     * line ended at the riding colon ("&4:- \"\": &4: " + EOL) and
     * the re-parse's follower scan handed the law to the NEXT line:
     * the props-led "&1 ..." follower un-consumed the colon and the
     * stripped ':' died ("mapping values are not allowed in this
     * context" at the artifact's pass1 line 8 col 12) — yeptris
     * rejecting its own emitter's output. The empty twin now takes
     * the explicit-empty quoted spell ("k: &n: ''"): the quote byte
     * is a plain-led follower, so the riding law keeps the name
     * whole, and the quoted style is sticky — pass2 re-spells
     * byte-identically. */
    const YeptrisParseOptions compat = {YEPTRIS_SCHEMA_11_COMPAT, 0, 0, 0, 0};
    const char* y = ": &b:\n"; /* null key: anchor("b:") empty value */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_ex(y, strlen(y), &compat, &st);
    ASSERT_NE(d, nullptr) << y;
    size_t l1 = 0;
    char* s1 = yeptris_serialize(d, &l1);
    yeptris_document_free(d);
    ASSERT_NE(s1, nullptr);
    EXPECT_EQ(std::string(s1, l1), "\"\": &b: ''\n") << s1;
    /* the re-parse keeps the anchor whole and re-spells identically */
    YeptrisDocument d2 = yeptris_parse(s1, l1, &st);
    ASSERT_NE(d2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(d2, &l2);
    yeptris_document_free(d2);
    ASSERT_NE(s2, nullptr);
    EXPECT_TRUE(l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    free(s1);

    /* the artifact's full composition: three documents whose third
     * carries the anchored-empty map (parse1 is compat — the default
     * grammar rejects the artifact, as do libyaml and libfyaml; the
     * roundtrip contract is yeptris-internal). Pre-fix this emitted
     * "&4:- \"\": &4: " + "\n&1 ..." and the re-parse died. */
    const char* art =
        "--\n*0:a\n---\n9-\n*0:a\n---\n9m: &4:-\n&4? '\xe2\x80\xa9\t'\n: &4:-\n&4:: &1\n:\n\n[0,\n?"
        "#,:m?\rg,?]";
    YeptrisDocument da = yeptris_parse_ex(art, strlen(art), &compat, &st);
    ASSERT_NE(da, nullptr) << "artifact parse1";
    size_t la1 = 0;
    char* sa1 = yeptris_serialize(da, &la1);
    yeptris_document_free(da);
    ASSERT_NE(sa1, nullptr);
    /* the empty twin carries the quoted spell */
    ASSERT_NE(strstr(sa1, "&4: ''"), nullptr) << sa1;
    ASSERT_EQ(strstr(sa1, "&4: \n"), nullptr) << sa1;
    YeptrisDocument da2 = yeptris_parse(sa1, la1, &st);
    ASSERT_NE(da2, nullptr) << sa1;
    size_t la2 = 0;
    char* sa2 = yeptris_serialize(da2, &la2);
    yeptris_document_free(da2);
    ASSERT_NE(sa2, nullptr);
    EXPECT_TRUE(la1 == la2 && memcmp(sa1, sa2, la1) == 0) << sa1;
    free(sa2);
    free(sa1);

    /* the non-empty rider keeps its bare inline spell (no gate churn) */
    const char* rider = "k: &n: v\n";
    YeptrisDocument dr = yeptris_parse(rider, strlen(rider), &st);
    ASSERT_NE(dr, nullptr);
    std::string want = ser(dr);
    yeptris_document_free(dr);
    EXPECT_EQ(roundtrip(rider), want);
    EXPECT_EQ(want, "k: &n: v\n");
}

TEST(EmitStream, ScalarLargerThanTheWindowChunks) {
    /* the 2026-10-31 audit's streaming-overflow finding: one wr_put
     * of a scalar larger than the fixed window memcpy'd straight past
     * it — the route's memory bound was only as good as its largest
     * single put. The put now chunks across flushes; the bytes are
     * identical to the buffered serialize. */
    std::string big(220 * 1024, 'x');
    std::string y = "k: " + big + "\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.c_str(), y.size(), &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    size_t blen = 0;
    char* buffered = yeptris_serialize(doc, &blen);
    ASSERT_NE(buffered, nullptr);
    SinkAcc acc;
    size_t slen = yeptris_serialize_stream(doc, nullptr, sink_append, &acc);
    EXPECT_EQ(slen, blen);
    EXPECT_EQ(acc.out.size(), blen);
    EXPECT_EQ(memcmp(acc.out.data(), buffered, blen), 0);
    EXPECT_GT(acc.calls, 1u); /* the big scalar crossed the window */
    free(buffered);
    yeptris_document_free(doc);

    /* the fused block-map member write bypasses wr_put: a long VALUE
     * there must take the fall-through, not the direct member write */
    std::string y2 = "a: 1\nb: " + big + "\nc: 2\n";
    YeptrisDocument doc2 = yeptris_parse(y2.c_str(), y2.size(), &st);
    ASSERT_NE(doc2, nullptr);
    size_t blen2 = 0;
    char* buffered2 = yeptris_serialize(doc2, &blen2);
    ASSERT_NE(buffered2, nullptr);
    SinkAcc acc2;
    size_t slen2 = yeptris_serialize_stream(doc2, nullptr, sink_append, &acc2);
    EXPECT_EQ(slen2, blen2);
    EXPECT_EQ(acc2.out.size(), blen2);
    EXPECT_EQ(memcmp(acc2.out.data(), buffered2, blen2), 0);
    free(buffered2);
    yeptris_document_free(doc2);
}

/* ===== issue #1904 (r441): an EMPTY scalar inside a flow collection that is
 * itself a FLOW SEQUENCE ITEM keeps its empty spelling.
 *
 * The emitter's `flow_item` flag is the flow-SEQ-item fact "the next scalar is
 * itself an item, so an empty one must ride '~'" — without it an empty item
 * would emit nothing and read as a leading comma. Both flow sequence walks set
 * it around emit_node of EVERY item, collections included, and it survived the
 * descent into the collection: every empty scalar inside a sequence item
 * inherited a fact about a position it does not occupy and was re-spelled `~`.
 *
 * The measured trigger is therefore NOT the explicit-key spelling (the root
 * form "{? {} : }" was and is byte-identical) but the sequence-item descent,
 * which is why the plain-key rows "[{a: }]" moved too. `~` and the empty scalar
 * both resolve to null, but they are DIFFERENT serialization trees — the value
 * bytes changed, so serialize(parse(serialize(x))) was not tree-stable (the
 * r440 sweep's 116 DATA rows, on all 22 faces).
 *
 * The empty spelling is the correct one: 1.2.2 [147] c-ns-flow-map-separate-
 * value ::= c-mapping-value [lookahead != ns-plain-safe(c)] ((s-separate
 * ns-flow-node) | e-node), 7.4.2's "the value may be completely empty since
 * its existence is indicated by the ':'", and 7.2 [106] e-node ::= e-scalar —
 * the spec's own Example 7.3 spells "{ ? foo :° , ... }" with an empty value,
 * exactly as libyaml and libfyaml keep it.
 *
 * Everything below TREE-compares (kind + value bytes + structure, the #1894
 * shape printer); the exact bytes are pinned only where the spelling is the
 * point. The canonical and JSON faces are deliberately absent from the matrix:
 * they are the fixed-form lanes and spell every empty scalar as a typed word
 * ("null") by design, so they are not tree-preserving for ANY empty node. */

namespace {

/* one emit face: `null_opts` selects the opts == NULL fidelity default */
struct face441 {
    const char* name;
    yeptris_emit_options o;
    bool null_opts;
};

std::vector<face441> faces441() {
    std::vector<face441> f;
    face441 x;
    memset(&x.o, 0, sizeof x.o);
    x.name = "default";
    x.null_opts = true;
    f.push_back(x);
    struct {
        const char* name;
        int width;
        int indent;
        int unfold; /* 1: block_fold 0 (an explicit 0 unwraps) */
        int docstart;
    } p[] = {
        {"unwrap", -1, 0, 0, 0}, /* best_width < 0: never wraps */
        {"w0", 0, 0, 0, 0},       {"w20", 20, 0, 0, 0},
        {"w1", 1, 0, 0, 0}, /* <= indent*2 snaps to 80 */
        {"i2", 0, 2, 0, 0},       {"i4", 0, 4, 0, 0},
        {"i9", 0, 9, 0, 0},       {"i1", 0, 1, 0, 0}, /* out of range: the default 2 */
        {"fold0", 0, 0, 1, 0},    {"unfold-w20", 20, 0, 1, 0},
        {"w20-i4", 20, 4, 0, 0},  {"unwrap-i4", -1, 4, 0, 0},
        {"docstart", 0, 0, 0, 1}, {"docstart-i4", 0, 4, 0, 1},
    };
    for (size_t i = 0; i < sizeof p / sizeof p[0]; i++) {
        memset(&x.o, 0, sizeof x.o);
        x.o.size = (uint32_t)sizeof(yeptris_emit_options);
        x.o.best_width = p[i].width;
        x.o.best_indent = p[i].indent;
        x.o.explicit_doc_start = p[i].docstart;
        x.o.block_fold = p[i].unfold ? 0 : 1;
        x.name = p[i].name;
        x.null_opts = false;
        f.push_back(x);
    }
    return f;
}

struct rt441 {
    std::string out;   /* the emission under the face */
    std::string shape; /* the re-parsed tree's shape; empty when it does not parse */
    std::string again; /* the same face on the re-parsed tree: the fixpoint bytes */
};

/* parse, emit, re-parse, emit again — every document and buffer is released
 * before the caller asserts (the leaks --atExit gate; no parse inside an
 * EXPECT). */
rt441 round441(const char* y, const face441& f) {
    rt441 r;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(y, strlen(y), &st);
    if (d == nullptr) {
        r.out = "<parse-failed>";
        return r;
    }
    size_t len = 0;
    char* out = yeptris_serialize_ex(d, f.null_opts ? nullptr : &f.o, &len);
    yeptris_document_free(d);
    if (out == nullptr) {
        r.out = "<emit-failed>";
        return r;
    }
    r.out.assign(out, len);
    free(out);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(r.out.data(), r.out.size(), &st2);
    if (back == nullptr) {
        return r; /* the emission is not a document yeptris can read */
    }
    r.shape = doc_tree1894(back);
    size_t len2 = 0;
    char* out2 = yeptris_serialize_ex(back, f.null_opts ? nullptr : &f.o, &len2);
    yeptris_document_free(back);
    if (out2 != nullptr) {
        r.again.assign(out2, len2);
        free(out2);
    }
    return r;
}

/* the whole matrix on one shape: every face must re-parse to the input's own
 * tree and be its own fixpoint, and must not have invented a '~' (none of the
 * inputs below carries one). */
void expect_tree_stable441(const char* y) {
    const std::string want = tree_of1894(y);
    ASSERT_NE(want, "<parse-failed>") << "the fixture itself does not parse: [" << y << "]";
    std::vector<face441> fs = faces441();
    for (size_t i = 0; i < fs.size(); i++) {
        rt441 r = round441(y, fs[i]);
        EXPECT_FALSE(r.shape.empty())
            << "[" << y << "] face " << fs[i].name << " does not re-parse: [" << r.out << "]";
        EXPECT_EQ(r.shape, want) << "[" << y << "] face " << fs[i].name << " -> [" << r.out
                                 << "] is not tree-stable";
        EXPECT_EQ(r.again, r.out) << "[" << y << "] face " << fs[i].name << " is not a fixpoint: ["
                                  << r.out << "] then [" << r.again << "]";
        EXPECT_EQ(r.out.find('~'), std::string::npos)
            << "[" << y << "] face " << fs[i].name << " re-spelled an empty node: [" << r.out
            << "]";
    }
}

/* the control side: the emission must stay BYTE-identical to the recorded
 * spelling (these rows were right before the fix and must not move). */
void expect_bytes441(const char* y, const char* want) {
    std::vector<face441> fs = faces441();
    for (size_t i = 0; i < fs.size(); i++) {
        if (strcmp(fs[i].name, "docstart") == 0 || strcmp(fs[i].name, "docstart-i4") == 0) {
            continue; /* these faces add the marker by contract */
        }
        rt441 r = round441(y, fs[i]);
        EXPECT_EQ(r.out, want) << "[" << y << "] face " << fs[i].name << " moved";
    }
}

} // namespace

/* THE MINIMAL FORM (6 B): a flow mapping whose key needs the explicit "? key :"
 * spelling, with an empty value. Pre-fix: "[{? {} : ~}]". */
TEST(EmitR441, FlowExplicitKeyEmptyValueKeepsTheEmptySpelling) {
    std::vector<face441> fs = faces441();
    for (size_t i = 0; i < fs.size(); i++) {
        rt441 r = round441("[{{}}]", fs[i]);
        /* the doc-start faces add their marker by contract */
        const char* want =
            (strcmp(fs[i].name, "docstart") == 0 || strcmp(fs[i].name, "docstart-i4") == 0)
                ? "---\n[{? {} : }]\n"
                : "[{? {} : }]\n";
        EXPECT_EQ(r.out, want) << "face " << fs[i].name;
    }
    expect_tree_stable441("[{{}}]");
}

/* the two 5 B rows of the r440 sweep */
TEST(EmitR441, FiveByteVariantsAreTreeStable) {
    expect_tree_stable441("? - :"); /* the key is a block sequence rendered flow */
    expect_tree_stable441("[?::]"); /* a plain "?:" key with an empty value */
}

/* the measured class: every empty scalar INSIDE a flow collection that is
 * itself a flow sequence item, explicit key or not, nested any depth. */
TEST(EmitR441, EveryEmptyScalarInsideASequenceItemKeepsItsSpelling) {
    const char* const shapes[] = {
        "[{a: }]",           /* a plain key's value: the explicit key is NOT the trigger */
        "[{a: },b]",         /* the item is not the only member */
        "{a: [{b: }]}",      /* the sequence is a mapping VALUE */
        "[[{a: }]]",         /* two sequence levels */
        "[{a: {b: }}]",      /* through a nested collection VALUE (the direct
                                emit_flow_n call, not the dispatcher) */
        "[{a: {b: }, c: }]", /* a stale flag would re-spell the rest of the list */
        "[{a: }, {b: }]",    /* both members */
        "[{a: {},b: }]",     /* a collection value, then an empty one */
        "{x: [{a: {b: }}]}", /* the sequence under a key, the leak two levels down */
        "[{? {} : }]",       /* the explicit key inside the sequence item */
    };
    for (size_t i = 0; i < sizeof shapes / sizeof shapes[0]; i++) {
        expect_tree_stable441(shapes[i]);
    }
}

/* the explicit-key spelling alone was never the trigger: these were
 * byte-identical before the fix and must not move now. */
TEST(EmitR441, ExplicitKeyControlsStayByteIdentical) {
    expect_bytes441("{? {} : }", "{? {} : }\n");
    expect_bytes441("{? a : }", "{a: }\n");
    expect_bytes441("{? a: }", "{a: }\n");
    expect_bytes441("{? [a] : }", "{? [a] : }\n");
    expect_bytes441("{? {} : , b: c}", "{? {} : , b: c}\n");
}

/* the issue's controls table: the empty value outside a sequence item */
TEST(EmitR441, IssueControlsStayByteIdentical) {
    expect_bytes441("a:", "a:\n");         /* a block empty value */
    expect_bytes441("{a: }", "{a: }\n");   /* flow, behind a plain key */
    expect_bytes441("[[{}]]", "[[{}]]\n"); /* no member to re-spell */
    expect_bytes441("{a: {b: }}", "{a: {b: }}\n");
}

/* THE FLAG'S OWN JOB MUST NOT REGRESS: an empty scalar that IS a flow sequence
 * item still rides '~' — without it the item would emit nothing after '[' and
 * read as a leading comma, which libyaml and Psych both reject. The key of
 * "? -\n: b" is a block sequence with one empty item, rendered flow because it
 * is a complex key.
 *
 * This one is NOT tree-stable and cannot be: the input's item is the empty
 * scalar and the only re-parseable spelling is the tilde, so the value bytes
 * legitimately move on round one (and the quoted/typed spelling is sticky, so
 * round two is a fixpoint). That is the boundary of the #1904 fix — the flag
 * survives for a scalar ITEM and is dropped only on the collection descent. */
TEST(EmitR441, AnEmptySequenceItemItselfStillRidesTilde) {
    face441 def;
    memset(&def.o, 0, sizeof def.o);
    def.name = "default";
    def.null_opts = true;
    rt441 r = round441("? -\n: b", def);
    EXPECT_EQ(r.out, "? [~]\n: b\n");
    EXPECT_EQ(r.shape, "k2:c2[k1:c1[k0:v1:~c0[]]k0:v1:bc0[]]"); /* the spelled tilde */
    EXPECT_EQ(r.again, r.out);                                  /* and it is a fixpoint */
}

/* a spelled `~` stays spelled: the empty spelling is not imposed on a node
 * that actually carries the tilde. */
TEST(EmitR441, ASpelledTildeIsNotRewritten) {
    face441 def;
    memset(&def.o, 0, sizeof def.o);
    def.name = "default";
    def.null_opts = true;
    rt441 r = round441("[{? {} : ~}]", def);
    EXPECT_EQ(r.out, "[{? {} : ~}]\n");
    EXPECT_EQ(r.shape, tree_of1894("[{? {} : ~}]"));
    EXPECT_EQ(r.again, r.out);
}

/* #203: prefer_single_quotes — a scalar the default routing double-quotes
 * (recorded double-quoted, or style-any) rides the single-quoted form where
 * libyaml's single_quoted_allowed law permits it (Psych's spelling for a
 * simple scalar). The default and an older struct size keep today's bytes. */
TEST(Emit, PreferSingleQuotesOption) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse("k: \"a: b\"\n", 10, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    size_t len = 0;
    char* out = yeptris_serialize(doc, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "k: \"a: b\"\n"); /* default: DQ */
    free(out);

    yeptris_emit_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "k: \"a: b\"\n"); /* field 0: DQ */
    free(out);

    opts.prefer_single_quotes = 1;
    out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "k: 'a: b'\n"); /* Psych's SQ form */
    free(out);

    /* size-versioned: a caller whose struct ends before the appended
     * field keeps the default even with the byte set past its size */
    yeptris_emit_options old_shape;
    memset(&old_shape, 0, sizeof(old_shape));
    old_shape.size = (uint32_t)(offsetof(yeptris_emit_options, prefer_single_quotes));
    old_shape.prefer_single_quotes = 1;
    out = yeptris_serialize_ex(doc, &old_shape, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "k: \"a: b\"\n");
    free(out);
    yeptris_document_free(doc);

    /* a control byte (TAB) is not single-quoted-allowed: stays DQ */
    st = YEPTRIS_OK;
    doc = yeptris_parse("k: \"a\\tb\"\n", 10, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "k: \"a\\tb\"\n");
    free(out);
    yeptris_document_free(doc);

    /* an apostrophe doubles inside the single-quoted form and re-parses */
    st = YEPTRIS_OK;
    doc = yeptris_parse("k: \"it's\"\n", 10, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "k: 'it''s'\n");
    YeptrisDocument back = yeptris_parse(out, len, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    char* out2 = yeptris_serialize_ex(back, &opts, &len);
    ASSERT_NE(out2, nullptr);
    EXPECT_EQ(std::string(out2, len), "k: 'it''s'\n"); /* fixpoint */
    free(out);
    free(out2);
    yeptris_document_free(back);
    yeptris_document_free(doc);
}

TEST(Emit, PreferSingleQuotesAppliesToBuiltDoubleStyle) {
    /* the bulk-build lane (yeptris-rs's Value dump) marks a plain-unsafe
     * string STYLE_DOUBLE_QUOTED; prefer_single_quotes re-spells the
     * simple scalar single-quoted, the empty string included */
    const char* vals[] = {"a: b", "", "true"};
    const char* want[] = {"'a: b'", "''", "'true'"};
    for (size_t i = 0; i < 3; i++) {
        std::string blob = std::string("k") + vals[i];
        std::vector<YeptrisBuildEntry> es = {
            {YEPTRIS_BUILD_MAP, 0, 0, 0, 0},
            {YEPTRIS_BUILD_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 0, 1}, /* key "k" */
            {YEPTRIS_BUILD_SCALAR, YEPTRIS_STYLE_DOUBLE_QUOTED, 0, 1, (uint32_t)strlen(vals[i])},
            {YEPTRIS_BUILD_END, 0, 0, 0, 0},
        };
        YeptrisDocument doc = yeptris_document_new();
        YeptrisStatus st =
            yeptris_document_build(doc, es.data(), es.size(), blob.data(), blob.size());
        ASSERT_EQ(st, YEPTRIS_OK);
        yeptris_emit_options opts;
        memset(&opts, 0, sizeof(opts));
        opts.size = sizeof(opts);
        opts.prefer_single_quotes = 1;
        size_t len = 0;
        char* out = yeptris_serialize_ex(doc, &opts, &len);
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(std::string(out, len), std::string("k: ") + want[i] + "\n") << vals[i];
        free(out);
        yeptris_document_free(doc);
    }
}

namespace {

int utf16_collect_sink(void* ctx, const char* bytes, size_t n) {
    static_cast<std::string*>(ctx)->append(bytes, n);
    return 0;
}

std::string bytes_str(const std::initializer_list<unsigned char>& b) {
    return std::string(reinterpret_cast<const char*>(b.begin()), b.size());
}

} // namespace

TEST(Emit, Utf16OutputEncodingOption) {
    /* #1951: the appended `encoding` emit option — libyaml's
     * yaml_emitter_set_encoding parity. Reference rows captured from
     * Psych 5.5.5 (Psych::Emitter#start_stream, libyaml's yaml_encoding_t:
     * 2=UTF16LE, 3=UTF16BE) for the document "a: 1\n":
     *   UTF16LE FF FE 61 00 3A 00 20 00 31 00 0A 00
     *   UTF16BE FE FF 00 61 00 3A 00 20 00 31 00 0A
     * The BOM rides stream start (LE FF FE, BE FE FF); UTF-8 has none. */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);

    yeptris_emit_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);

    size_t len = 0;
    char* out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "a: 1\n"); /* default: UTF-8, no BOM */
    free(out);

    const std::string le =
        bytes_str({0xFF, 0xFE, 'a', 0x00, ':', 0x00, ' ', 0x00, '1', 0x00, 0x0A, 0x00});
    const std::string be =
        bytes_str({0xFE, 0xFF, 0x00, 'a', 0x00, ':', 0x00, ' ', 0x00, '1', 0x00, 0x0A});
    const int encs[2] = {YEPTRIS_EMIT_ENCODING_UTF16LE, YEPTRIS_EMIT_ENCODING_UTF16BE};
    const std::string* wants[2] = {&le, &be};

    for (int i = 0; i < 2; i++) {
        opts.encoding = encs[i];
        out = yeptris_serialize_ex(doc, &opts, &len);
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(std::string(out, len), *wants[i]) << "encoding " << encs[i];

        /* the UTF-16 output parses back through our own front-end
         * (BOM sniff) to the UTF-8 output's tree */
        YeptrisStatus bst = YEPTRIS_OK;
        YeptrisDocument back = yeptris_parse(out, len, &bst);
        ASSERT_EQ(bst, YEPTRIS_OK);
        ASSERT_NE(back, nullptr);
        char* re = yeptris_serialize(back, &len);
        ASSERT_NE(re, nullptr);
        EXPECT_EQ(std::string(re, len), "a: 1\n");
        free(re);
        yeptris_document_free(back);
        free(out);
    }

    /* non-ASCII: 2-byte, 3-byte and a supplementary 4-byte code point
     * (U+1F600 is a surrogate pair D83D DE00 in UTF-16) */
    const char* u8 = "k: \xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80\n";
    YeptrisDocument uni = yeptris_parse(u8, strlen(u8), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(uni, nullptr);
    const std::string uni_le = bytes_str({0xFF, 0xFE, 'k', 0x00, ':', 0x00, ' ', 0x00, 0xE9, 0x00,
                                          0xAC, 0x20, 0x3D, 0xD8, 0x00, 0xDE, 0x0A, 0x00});
    const std::string uni_be = bytes_str({0xFE, 0xFF, 0x00, 'k', 0x00, ':', 0x00, ' ', 0x00, 0xE9,
                                          0x20, 0xAC, 0xD8, 0x3D, 0xDE, 0x00, 0x00, 0x0A});
    const std::string* uni_wants[2] = {&uni_le, &uni_be};
    for (int i = 0; i < 2; i++) {
        opts.encoding = encs[i];
        out = yeptris_serialize_ex(uni, &opts, &len);
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(std::string(out, len), *uni_wants[i]) << "encoding " << encs[i];
        YeptrisStatus bst = YEPTRIS_OK;
        YeptrisDocument back = yeptris_parse(out, len, &bst);
        ASSERT_EQ(bst, YEPTRIS_OK);
        ASSERT_NE(back, nullptr);
        char* re = yeptris_serialize(back, &len);
        ASSERT_NE(re, nullptr);
        EXPECT_EQ(std::string(re, len), u8);
        free(re);
        yeptris_document_free(back);
        free(out);
    }

    /* every emit face answers the same encoded bytes: the caller
     * buffer (size query, fit, short buffer), trusted cap, streaming */
    opts.encoding = YEPTRIS_EMIT_ENCODING_UTF16LE;
    const size_t need = le.size();
    EXPECT_EQ(yeptris_serialize_into_ex(doc, &opts, NULL, 0), need);

    std::vector<char> buf(need + 1, 0x7F);
    EXPECT_EQ(yeptris_serialize_into_ex(doc, &opts, buf.data(), buf.size()), need);
    EXPECT_EQ(std::string(buf.data(), need), le);
    EXPECT_EQ(buf[need], '\0');

    std::vector<char> small(need / 2, 0x7F);
    EXPECT_EQ(yeptris_serialize_into_ex(doc, &opts, small.data(), small.size()), need);
    for (char c : small) {
        EXPECT_EQ(c, 0x7F); /* too small: nothing written */
    }

    std::vector<char> tbuf(need + 1, 0x7F);
    EXPECT_EQ(yeptris_serialize_into_trusted(doc, &opts, tbuf.data(), tbuf.size()), need);
    EXPECT_EQ(std::string(tbuf.data(), need), le);
    EXPECT_EQ(tbuf[need], '\0');

    std::vector<char> tpart(5, 0x7F);
    EXPECT_EQ(yeptris_serialize_into_trusted(doc, &opts, tpart.data(), tpart.size()), need);
    EXPECT_EQ(std::string(tpart.data(), 4), le.substr(0, 4)); /* a real prefix */

    std::string streamed;
    EXPECT_EQ(yeptris_serialize_stream(doc, &opts, utf16_collect_sink, &streamed), need);
    EXPECT_EQ(streamed, le);

    /* options law: a caller whose struct ends before the appended
     * encoding field keeps UTF-8 even with the byte set past its size */
    yeptris_emit_options old_shape;
    memset(&old_shape, 0, sizeof(old_shape));
    old_shape.size = (uint32_t)offsetof(yeptris_emit_options, encoding);
    old_shape.encoding = YEPTRIS_EMIT_ENCODING_UTF16LE;
    out = yeptris_serialize_ex(doc, &old_shape, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "a: 1\n");
    free(out);

    /* a value outside the enum rides the default UTF-8 */
    opts.encoding = 99;
    out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), "a: 1\n");
    free(out);

    yeptris_document_free(uni);
    yeptris_document_free(doc);
}

TEST(Emit, Utf16StreamCutsMidSequence) {
    /* the streaming window cuts at arbitrary bytes (the watermark flush
     * and wr_put_raw's chunked put); the encoder must carry an
     * incomplete UTF-8 sequence across the cut. 50,000 "€" (3 UTF-8
     * bytes each) puts a 1-byte cut inside a sequence at the
     * 131,071-byte window boundary. The streamed bytes must equal the
     * whole-buffer output, and parse back to the UTF-8 output's tree. */
    std::string src = "k: ";
    src.reserve(src.size() + 50000 * 3 + 2);
    for (int i = 0; i < 50000; i++) {
        src += "\xE2\x82\xAC"; /* U+20AC */
    }
    src += "\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    std::string utf8 = ser(doc);

    const int encs[2] = {YEPTRIS_EMIT_ENCODING_UTF16LE, YEPTRIS_EMIT_ENCODING_UTF16BE};
    for (int i = 0; i < 2; i++) {
        yeptris_emit_options opts;
        memset(&opts, 0, sizeof(opts));
        opts.size = sizeof(opts);
        opts.encoding = encs[i];

        size_t len = 0;
        char* whole = yeptris_serialize_ex(doc, &opts, &len);
        ASSERT_NE(whole, nullptr);
        std::string want(whole, len);
        free(whole);

        std::string got;
        size_t total = yeptris_serialize_stream(doc, &opts, utf16_collect_sink, &got);
        EXPECT_EQ(total, want.size());
        EXPECT_EQ(got, want);

        YeptrisStatus bst = YEPTRIS_OK;
        YeptrisDocument back = yeptris_parse(got.data(), got.size(), &bst);
        ASSERT_EQ(bst, YEPTRIS_OK);
        ASSERT_NE(back, nullptr);
        EXPECT_EQ(ser(back), utf8);
        yeptris_document_free(back);
    }
    yeptris_document_free(doc);
}

/* ---- #1948: comment-preserving round-trip (CST-lite) ---- */

namespace {

std::string ser_comments(YeptrisDocument d) {
    yeptris_emit_options opts = {};
    opts.size = sizeof(opts);
    opts.preserve_comments = 1;
    size_t len = 0;
    char* s = yeptris_serialize_ex(d, &opts, &len);
    std::string out(s ? s : "", s ? len : 0);
    free(s);
    return out;
}

std::string default_of(const std::string& src) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(src.data(), src.size(), &st);
    EXPECT_EQ(st, YEPTRIS_OK);
    if (d == nullptr) {
        return "(parse-failed)";
    }
    std::string s = ser(d);
    yeptris_document_free(d);
    return s;
}

void expect_in_order(const std::string& hay, std::initializer_list<const char*> needles) {
    size_t at = 0;
    for (const char* n : needles) {
        size_t p = hay.find(n, at);
        EXPECT_NE(p, std::string::npos) << "missing comment: " << n << "\nin:\n" << hay;
        if (p == std::string::npos) {
            return;
        }
        at = p + strlen(n);
    }
}

} // namespace

TEST(Comments, RoundtripPreservesAllTextAndTree) {
    const std::string src = "# header comment\n"
                            "a: 1 # trailing a\n"
                            "# before b\n"
                            "b:\n"
                            "  # inner note\n"
                            "  c: 2\n"
                            "list:\n"
                            "  # item note\n"
                            "  - x # trail item\n"
                            "  - y\n"
                            "d: 3\n"
                            "# footer comment\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);

    std::string out = ser_comments(doc);
    expect_in_order(out, {"# header comment", "# trailing a", "# before b", "# inner note",
                          "# item note", "# trail item", "# footer comment"});

    /* parse(emit(doc)) == parse(doc): the same tree re-serializes
     * byte-identically to the original's default emission */
    YeptrisStatus rst = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(out.data(), out.size(), &rst);
    ASSERT_NE(back, nullptr) << out;
    EXPECT_EQ(rst, YEPTRIS_OK);
    EXPECT_EQ(ser(back), default_of(src));
    yeptris_document_free(back);

    /* default emission is byte-identical to today: no comments emitted */
    std::string def = ser(doc);
    EXPECT_EQ(def, default_of(src));
    EXPECT_EQ(def.find('#'), std::string::npos);
    yeptris_document_free(doc);
}

TEST(Comments, QuotedAndBlockScalarHashesAreNotComments) {
    const std::string src = "q: \"a # not comment\"\n"
                            "s: 'c # also content'\n"
                            "blk: |\n"
                            "  # still content\n"
                            "  line\n"
                            "plain: x#y # real trail\n"
                            "# real own\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);

    std::string out = ser_comments(doc);
    expect_in_order(out, {"# real trail", "# real own"});
    /* and the content hashes survive in their scalar content */
    EXPECT_NE(out.find("a # not comment"), std::string::npos) << out;
    EXPECT_NE(out.find("c # also content"), std::string::npos) << out;

    YeptrisStatus rst = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(out.data(), out.size(), &rst);
    ASSERT_NE(back, nullptr) << out;
    EXPECT_EQ(rst, YEPTRIS_OK);
    EXPECT_EQ(ser(back), default_of(src));
    yeptris_document_free(back);
    yeptris_document_free(doc);
}

TEST(Comments, FlowCommentsStayValidAndInOrder) {
    const std::string src = "a: [1, 2, # inner\n"
                            "  3]\n"
                            "# next\n"
                            "b: 4 # tail\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    std::string out = ser_comments(doc);
    expect_in_order(out, {"# inner", "# next", "# tail"});
    YeptrisStatus rst = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(out.data(), out.size(), &rst);
    ASSERT_NE(back, nullptr) << out;
    EXPECT_EQ(rst, YEPTRIS_OK);
    EXPECT_EQ(ser(back), default_of(src));
    yeptris_document_free(back);
    yeptris_document_free(doc);
}

TEST(Comments, TrailingOnNestedKeyLineAndSeqCollection) {
    const std::string src = "k: # key line note\n"
                            "  inner: v\n"
                            "seq:\n"
                            "  - # dash note\n"
                            "    a: 1\n"
                            "  - b: 2\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    std::string out = ser_comments(doc);
    expect_in_order(out, {"# key line note", "# dash note"});
    YeptrisStatus rst = YEPTRIS_OK;
    YeptrisDocument back = yeptris_parse(out.data(), out.size(), &rst);
    ASSERT_NE(back, nullptr) << out;
    EXPECT_EQ(rst, YEPTRIS_OK);
    EXPECT_EQ(ser(back), default_of(src));
    yeptris_document_free(back);
    yeptris_document_free(doc);
}

TEST(Comments, OptionIsSizeVersionedAndOffByDefault) {
    const std::string src = "a: 1 # note\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(doc, nullptr);
    /* an explicit 0 matches today's bytes */
    yeptris_emit_options opts = {};
    opts.size = sizeof(opts);
    opts.preserve_comments = 0;
    size_t len = 0;
    char* out = yeptris_serialize_ex(doc, &opts, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), ser(doc));
    free(out);
    /* an older, smaller caller (struct ends before preserve_comments)
     * keeps the default emission too */
    yeptris_emit_options old = {};
    old.size = (uint32_t)offsetof(yeptris_emit_options, preserve_comments);
    old.canonical = 0;
    out = yeptris_serialize_ex(doc, &old, &len);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), ser(doc));
    free(out);
    /* a comment-free document is unaffected by the flag */
    YeptrisStatus s2 = YEPTRIS_OK;
    YeptrisDocument plain = yeptris_parse("a: 1\n", 5, &s2);
    ASSERT_NE(plain, nullptr);
    EXPECT_EQ(ser_comments(plain), ser(plain));
    yeptris_document_free(plain);
    yeptris_document_free(doc);
}

TEST(Emit, LiteralIndicatorOrderMatchesLibyaml) {
    /* chomped explicit indentation indicator: the digit comes FIRST,
     * then the chomp mark (Psych/libyaml write |2-, never |-2) */
    EXPECT_EQ(roundtrip("k: |2-\n   deep\n  flat\n"), "k: |2-\n   deep\n  flat\n");
    EXPECT_EQ(roundtrip("k: |2+\n   a\n\n"), "k: |2+\n   a\n\n");
    EXPECT_EQ(roundtrip("k: |2\n  \n  a\n"), "k: |2\n  \n  a\n");
}

TEST(Emit, YamlVersionDirectiveOption) {
    yeptris_emit_options o = {};
    o.size = sizeof(o);
    o.yaml_version = 11;
    EXPECT_EQ(ser_opts("a: 1\n", o), "%YAML 1.1\n---\na: 1\n");
    EXPECT_EQ(ser_opts("42\n", o), "%YAML 1.1\n--- 42\n");
    o.yaml_version = 12;
    EXPECT_EQ(ser_opts("a: 1\n", o), "%YAML 1.2\n---\na: 1\n");
    o.yaml_version = 7; /* unknown: no directive, no forced marker */
    EXPECT_EQ(ser_opts("a: 1\n", o), "a: 1\n");
    /* size-versioned: an older caller's struct ending before the field
     * keeps today's bytes even with the field set in memory */
    yeptris_emit_options old = {};
    old.size = (uint32_t)offsetof(yeptris_emit_options, yaml_version);
    old.yaml_version = 11;
    EXPECT_EQ(ser_opts("a: 1\n", old), "a: 1\n");
    /* explicit start + header together do not double the marker */
    o = {};
    o.size = sizeof(o);
    o.explicit_doc_start = 1;
    o.yaml_version = 11;
    EXPECT_EQ(ser_opts("a: 1\n", o), "%YAML 1.1\n---\na: 1\n");
}

TEST(Emit, PsychYamlOptionIsSizeVersionedAndOffByDefault) {
    /* an older struct ending before the psych fields keeps the default
     * routing: recorded double-quoted styles stay double-quoted */
    yeptris_emit_options old = {};
    old.size = (uint32_t)offsetof(yeptris_emit_options, yaml_version);
    old.psych_yaml = 1;
    old.psych_line_width = 0;
    EXPECT_EQ(ser_opts("\"title\": \"hello\"\n\"count\": 7\n", old),
              "\"title\": \"hello\"\n\"count\": 7\n");
    /* an explicit psych_yaml = 0 is the same default */
    yeptris_emit_options off = {};
    off.size = sizeof(off);
    off.psych_yaml = 0;
    off.psych_line_width = 0;
    EXPECT_EQ(ser_opts("\"title\": \"hello\"\n", off), "\"title\": \"hello\"\n");
}

TEST(Emit, PsychYamlStringStylesMatchPsych) {
    yeptris_emit_options o = {};
    o.size = sizeof(o);
    o.explicit_doc_start = 1;
    o.block_fold = 1;
    o.best_indent = 2;
    o.psych_yaml = 1;
    o.psych_line_width = -2; /* line_width not given */
    /* default: plain strings unquoted, Psych's visit_String choices */
    EXPECT_EQ(ser_opts("\"title\": \"hello\"\n\"count\": 7\n\"active\": true\n", o),
              "---\ntitle: hello\ncount: 7\nactive: true\n");
    EXPECT_EQ(ser_opts("\"a\": \"has: colon\"\n\"b\": \"yes\"\n\"c\": \"y\"\n"
                       "\"d\": \" leading\"\n\"e\": \"007\"\n\"f\": \"trailing \"\n",
                       o),
              "---\na: 'has: colon'\nb: 'yes'\nc: \"y\"\nd: \" leading\"\ne: '007'\n"
              "f: 'trailing '\n");
    /* line_width selects folded block style for longer strings
     * (length > raw line_width); keys and blocked content degrade to
     * double-quoted */
    o.best_width = 5;
    o.psych_line_width = 5;
    EXPECT_EQ(
        ser_opts("\"title\": \"alpha beta gamma\"\n\"meta\":\n  \"nested\":\n    \"k\": \"v\"\n",
                 o),
        "---\ntitle: >-\n  alpha\n  beta\n  gamma\nmeta:\n  \"nested\":\n    k: v\n");
    /* explicit 0: every non-empty string folds or degrades */
    o.best_width = 0;
    o.psych_line_width = 0;
    EXPECT_EQ(ser_opts("\"title\": \"hello\"\n\"count\": 7\n", o),
              "---\n\"title\": >-\n  hello\n\"count\": 7\n");
    /* the libyaml too-narrow clamp: raw 5 with indent 4 folds at 80 */
    o.best_indent = 4;
    o.best_width = 4; /* snaps to 80 */
    o.psych_line_width = 4;
    EXPECT_EQ(ser_opts("\"t\": \"alpha beta gamma\"\n", o), "---\nt: >-\n    alpha beta gamma\n");
    /* trailing space blocks the folded form: the FOLDED request
     * degrades to DQ (not SQ) and folds at best_width (fixture
     * long/line_width_40) */
    o.best_indent = 2;
    o.best_width = 40;
    o.psych_line_width = 40;
    EXPECT_EQ(
        ser_opts("\"title\": \"a very long title a very long title a very long title a very long "
                 "title a very long title \"\n",
                 o),
        "---\ntitle: \"a very long title a very long title\n  a very long title a very long title "
        "a very\n  long title \"\n");
    /* line_width: -1 means unlimited: no folded selection, no fold */
    o.best_width = -1;
    o.psych_line_width = -1;
    EXPECT_EQ(ser_opts("\"title\": \"alpha beta gamma\"\n", o), "---\ntitle: alpha beta gamma\n");
    /* internal newline -> literal block; trailing-only newline is not
     * internal and the trailing-space-free value stays literal via
     * Psych's regex only when an interior break exists */
    o.best_width = 0;
    o.psych_line_width = 0;
    EXPECT_EQ(ser_opts("\"text\": \"  indented\\nline2\\n\"\n", o),
              "---\n\"text\": |2\n    indented\n  line2\n");
    EXPECT_EQ(ser_opts("\"text\": \"line1\\nline2\"\n\"title\": \"hello\"\n", o),
              "---\n\"text\": |-\n  line1\n  line2\n\"title\": >-\n  hello\n");
    /* header + indentation 4 (fixture short/indent4_header) */
    o = {};
    o.size = sizeof(o);
    o.explicit_doc_start = 1;
    o.block_fold = 1;
    o.best_indent = 4;
    o.yaml_version = 11;
    o.psych_yaml = 1;
    o.psych_line_width = -2;
    EXPECT_EQ(
        ser_opts("\"title\": \"hello\"\n\"count\": 7\n\"active\": true\n\"meta\":\n  \"nested\":\n"
                 "    \"k\": \"v\"\n",
                 o),
        "%YAML 1.1\n---\ntitle: hello\ncount: 7\nactive: true\nmeta:\n    nested:\n        k: v\n");
}

TEST(Emit, PsychCanonicalFormMatchesLibyaml) {
    yeptris_emit_options o = {};
    o.size = sizeof(o);
    o.explicit_doc_start = 1;
    o.canonical = 1;
    o.psych_yaml = 1;
    o.psych_line_width = -2;
    o.best_indent = 2;
    o.block_fold = 1;
    /* short/canonical, short/canonical_indent4 */
    const char* short_in = "\"title\": \"hello\"\n\"count\": 7\n\"active\": true\n"
                           "\"meta\":\n  \"nested\":\n    \"k\": \"v\"\n";
    EXPECT_EQ(ser_opts(short_in, o), "---\n{\n"
                                     "  ? \"title\"\n  : \"hello\",\n"
                                     "  ? \"count\"\n  : ! \"7\",\n"
                                     "  ? \"active\"\n  : ! \"true\",\n"
                                     "  ? \"meta\"\n  : {\n"
                                     "    ? \"nested\"\n    : {\n"
                                     "      ? \"k\"\n      : \"v\",\n"
                                     "    },\n"
                                     "  },\n"
                                     "}\n");
    o.best_indent = 4;
    EXPECT_EQ(ser_opts(short_in, o), "---\n{\n"
                                     "    ? \"title\"\n    : \"hello\",\n"
                                     "    ? \"count\"\n    : ! \"7\",\n"
                                     "    ? \"active\"\n    : ! \"true\",\n"
                                     "    ? \"meta\"\n    : {\n"
                                     "        ? \"nested\"\n        : {\n"
                                     "            ? \"k\"\n            : \"v\",\n"
                                     "        },\n"
                                     "    },\n"
                                     "}\n");
    /* long/canonical_indent4: DQ folds at best_width with the
     * continuation indented one level past the entry column */
    o.best_indent = 4;
    EXPECT_EQ(
        ser_opts("\"title\": \"a very long title a very long title a very long title a very long "
                 "title a very long title \"\n\"meta\":\n  \"nested\":\n    \"k\": \"v\"\n"
                 "  \"list\":\n    - \"x\": 1\n",
                 o),
        "---\n{\n"
        "    ? \"title\"\n    : \"a very long title a very long title a very long title a very "
        "long title a very\n        long title \",\n"
        "    ? \"meta\"\n    : {\n"
        "        ? \"nested\"\n        : {\n"
        "            ? \"k\"\n            : \"v\",\n"
        "        },\n"
        "        ? \"list\"\n        : [\n"
        "            {\n"
        "                ? \"x\"\n                : ! \"1\",\n"
        "            },\n"
        "        ],\n"
        "    },\n"
        "}\n");
    /* multiline string escapes to one DQ line */
    o.best_indent = 2;
    EXPECT_EQ(ser_opts("\"text\": \"line1\\nline2\"\n", o),
              "---\n{\n  ? \"text\"\n  : \"line1\\nline2\",\n}\n");
    /* scalar roots: typed tag, plain string, null */
    EXPECT_EQ(ser_opts("42\n", o), "---\n! \"42\"\n");
    EXPECT_EQ(ser_opts("\"hi\"\n", o), "---\n\"hi\"\n");
    EXPECT_EQ(ser_opts("null\n", o), "---\n!!null \"\"\n");
    /* empty collections stay inline */
    EXPECT_EQ(ser_opts("\"a\": []\n\"b\": {}\n", o),
              "---\n{\n  ? \"a\"\n  : [],\n  ? \"b\"\n  : {},\n}\n");
    /* default (non-psych) canonical keeps the engine's own fixed form */
    yeptris_emit_options engine_canon = {};
    engine_canon.size = sizeof(engine_canon);
    engine_canon.canonical = 1;
    EXPECT_EQ(ser_opts("a: 1\n", engine_canon), "---\n{\"a\": 1}\n");
}

TEST(Emit, PsychYamlNullRendersEmpty) {
    yeptris_emit_options o = {};
    o.size = sizeof(o);
    o.explicit_doc_start = 1;
    o.block_fold = 1;
    o.best_indent = 2;
    o.psych_yaml = 1;
    o.psych_line_width = -2;
    EXPECT_EQ(ser_opts("\"a\": null\n\"b\": 1\n", o), "---\na:\nb: 1\n");
    EXPECT_EQ(ser_opts("- null\n- 1\n", o), "---\n-\n- 1\n");
    EXPECT_EQ(ser_opts("null\n", o), "---\n");
    EXPECT_EQ(ser_opts("\"a\": null\n", o), "---\na:\n");
    /* canonical keeps the explicit !!null "" */
    o.canonical = 1;
    EXPECT_EQ(ser_opts("\"a\": null\n", o), "---\n{\n  ? \"a\"\n  : !!null \"\",\n}\n");
}
