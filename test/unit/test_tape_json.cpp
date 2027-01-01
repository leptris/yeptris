/* test_tape_json.cpp — the flat-tape JSON write (#1815): the
 * un-materialized lazy document serializes straight from its records
 * (the tree is never built for a serialize), byte for byte as the tree
 * walk over the DOM the materializer would build, and every decline
 * shape falls to the materialized tree walk (or to the materializer's
 * own reject) — never a third byte stream.
 *
 * The corpus-wide byte gate is the round-local FNV differential over
 * the 11 serialize faces (#1815 ledger row); these vectors pin the
 * route's own laws: the route's reach, the pair scratch, the pretty
 * lane's exclusion, the column-primary decline, and the record shapes
 * the walk refuses. */

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <string>

#include "doc.h"
#include "scan/scan.h"
#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/tape.h>

namespace {

/* the record layout (tape.h): off:u32 | len:u23 | kind:u8 */
#define TJ_OFF(r) ((uint32_t)((r) >> 32))
#define TJ_REC(off, len, kind) (((uint64_t)(off) << 32) | ((uint64_t)(len) << 8) | (uint64_t)(kind))

std::string json(YeptrisDocument h, int compact = 0) {
    size_t len = 0;
    char* s = compact ? yeptris_serialize_json_ex(h, &len, 1) : yeptris_serialize_json(h, &len);
    std::string out(s ? s : "", s ? len : 0);
    free(s);
    return out;
}

/* One fresh lazy JSON document. */
struct Lazy {
    YeptrisDocument h{nullptr};
    YeptrisStatus status{YEPTRIS_OK};
    explicit Lazy(const char* src) {
        h = yeptris_parse_json(src, std::strlen(src), &status);
    }
    ~Lazy() {
        if (h != nullptr) {
            yeptris_document_free(h);
        }
    }
    yeptris_document* doc() {
        return (yeptris_document*)h;
    }
    yeptris_json_tape* tape() {
        return (yeptris_json_tape*)doc()->lazy_tape;
    }
    /* The lazy route's own shape: a tape, no tree. */
    void expect_lazy() {
        ASSERT_NE(h, nullptr);
        ASSERT_EQ(status, YEPTRIS_OK);
        ASSERT_EQ(doc()->dom, nullptr);
        ASSERT_NE(doc()->lazy_tape, nullptr);
        ASSERT_EQ(doc()->lazy_kind, 0);
        ASSERT_NE(tape()->recs, nullptr);
    }
};

} // namespace

/* The route's reach: a fresh parse writes from the records, builds no
 * tree (the profile's 69% lane is skipped), stays un-materialized for
 * the next serialize, and the tree — once a consumer builds it — walks
 * out the same bytes on both faces. */
TEST(TapeJsonRoute, FreshParseWritesFromTheRecordsAndBuildsNoTree) {
    const char* src = R"({"a": [1, 2, {"b": "x"}], "c": "y", "d k": "z", "n": null, "t": true})";
    const std::string wide =
        "{\"a\": [1, 2, {\"b\": \"x\"}], \"c\": \"y\", \"d k\": \"z\", \"n\": null, "
        "\"t\": true}\n";
    const std::string compact =
        "{\"a\":[1,2,{\"b\":\"x\"}],\"c\":\"y\",\"d k\":\"z\",\"n\":null,\"t\":true}\n";
    Lazy d(src);
    d.expect_lazy();
    EXPECT_EQ(json(d.h), wide);
    EXPECT_EQ(d.doc()->dom, nullptr);       /* the serialize built nothing */
    EXPECT_NE(d.doc()->lazy_tape, nullptr); /* and left the tape for later */
    EXPECT_EQ(json(d.h, 1), compact);
    EXPECT_EQ(d.doc()->dom, nullptr);
    /* a tree consumer materializes; the tape is gone and the bytes hold */
    ASSERT_NE(yeptris_document_root(d.h, 0), nullptr);
    ASSERT_NE(d.doc()->dom, nullptr);
    EXPECT_EQ(d.doc()->lazy_tape, nullptr);
    EXPECT_EQ(json(d.h), wide);
    EXPECT_EQ(json(d.h, 1), compact);
}

/* The pair's two spans resolve BEFORE the key is written (one
 * reservation): the key and the value decode into separate scratch
 * buffers. A shared buffer wrote the value's decoded bytes as the key
 * (the #1815 parity sweep's first catch). */
TEST(TapeJsonRoute, EscapedPairDecodesKeyAndValueIntoSeparateScratch) {
    const char* src =
        "{\"d\\u00e9\": \"e\\u00e9\", \"k\\n\\t\": \"v\\u0001\", \"\\u006b\\u0065\\u0079\": 1}";
    Lazy d(src);
    d.expect_lazy();
    const std::string tape = json(d.h);
    EXPECT_EQ(tape, "{\"d\xC3\xA9\": \"e\xC3\xA9\", \"k\\n\\t\": \"v\\u0001\", \"key\": 1}\n");
    ASSERT_NE(yeptris_document_root(d.h, 0), nullptr);
    EXPECT_EQ(json(d.h), tape);
}

/* Pretty output is the generic path's (its depth/indent bookkeeping):
 * the lane never reaches the route, and the document materializes. */
TEST(TapeJsonRoute, PrettyIsTheGenericPathAndMaterializes) {
    Lazy d("{\"a\": [1, 2]}");
    d.expect_lazy();
    size_t len = 0;
    char* out = yeptris_serialize_json_pretty(d.h, &len, NULL, 2);
    ASSERT_NE(out, nullptr);
    const std::string pretty(out, len);
    free(out);
    ASSERT_NE(d.doc()->dom, nullptr); /* the pretty lane built the tree */
    EXPECT_EQ(d.doc()->lazy_tape, nullptr);
    size_t len2 = 0;
    char* out2 = yeptris_serialize_json_pretty(d.h, &len2, NULL, 2);
    ASSERT_NE(out2, nullptr);
    EXPECT_EQ(pretty, std::string(out2, len2));
    free(out2);
}

/* The column-primary decline: the strict public walk builds columns
 * only (recs == NULL, tape.h's documented legacy shape). Handed to a
 * document, the route declines and the materializer reads the columns. */
TEST(TapeJsonRoute, ColumnPrimaryTapeDeclinesToTheTreeWalk) {
    const char* src = R"({"a": [1, {"b": "x"}], "c": true})";
    yeptris_json_tape* t =
        (yeptris_json_tape*)yep_alloc(yep_system_allocator(), sizeof(yeptris_json_tape));
    ASSERT_NE(t, nullptr);
    ASSERT_EQ(yeptris_parse_json_tape(src, std::strlen(src), t), YEPTRIS_OK);
    ASSERT_EQ(t->recs, nullptr);
    ASSERT_EQ(t->_rec_primary, 0);
    Lazy d(src);
    d.expect_lazy();
    /* the document's own tape is NOT freed here: the small-document
     * single-slab route (#2016) embeds the tape in the document's slab
     * (an interior pointer would be a bad free); replacing the pointer
     * leaves the slab's storage to yeptris_document_free's one free */
    d.doc()->lazy_tape = t; /* the materializer frees it with the tree build */
    EXPECT_EQ(json(d.h), "{\"a\": [1, {\"b\": \"x\"}], \"c\": true}\n");
    ASSERT_NE(d.doc()->dom, nullptr);
    EXPECT_EQ(d.doc()->lazy_tape, nullptr);
}

namespace {

using Mut = void (*)(yeptris_json_tape*);

/* The record shapes the walk refuses: each must reach the tree walk
 * (the materializer builds the same DOM the base engine would) or the
 * materializer's own reject (NULL), identically to a document that was
 * materialized BEFORE the serialize — the route never invents bytes.
 * Every mutation runs on two fresh documents: one serialized through
 * the route, one materialized first. */
void expect_decline_matches_tree_walk(const char* src, const char* name, Mut mut) {
    SCOPED_TRACE(name);
    Lazy fresh(src);
    fresh.expect_lazy();
    mut(fresh.tape());
    const std::string routed = json(fresh.h);

    Lazy built(src);
    built.expect_lazy();
    mut(built.tape());
    (void)yeptris_document_root(built.h, 0); /* the materializer's verdict */
    const std::string walked = json(built.h);
    EXPECT_EQ(routed, walked);
    if (routed.empty()) {
        /* NULL on both sides = the materializer's own reject (dom_from_tape
         * returns -1); the document keeps its tape for a later retry */
        EXPECT_EQ(fresh.doc()->dom, nullptr);
        EXPECT_NE(fresh.doc()->lazy_tape, nullptr);
    } else {
        /* the decline built the tree: the tape is gone, the bytes are the
         * tree walk's */
        ASSERT_NE(fresh.doc()->dom, nullptr);
        EXPECT_EQ(fresh.doc()->lazy_tape, nullptr);
    }
}

void set_kind(yeptris_json_tape* t, size_t i, uint8_t kind) {
    t->recs[i] = (t->recs[i] & ~(uint64_t)0xFFu) | (uint64_t)kind;
}

void mut_doc_mid(yeptris_json_tape* t) {
    set_kind(t, 8, YEP_T_DOC); /* a DOC record past the head — a fused pair's VALUE */
}
void mut_pair_value_num(yeptris_json_tape* t) {
    set_kind(t, 8, YEP_T_NUM); /* the lenient deferred number as a pair's value */
}
void mut_pair_value_kind_past_enum(yeptris_json_tape* t) {
    set_kind(t, 8, 11); /* past YEP_T_NUM */
}
void mut_odd_child(yeptris_json_tape* t) {
    /* `{"a": {"b": "x"}, "c": "y"}`: records DOC MAP "a" MAP "b" "x" CLOSE "c" "y"
     * CLOSE — drop "x" (shift the tail down): the inner map's key "b" has no
     * value when its CLOSE arrives */
    memmove(&t->recs[5], &t->recs[6], (t->count - 6) * sizeof(t->recs[0]));
    t->count -= 1;
}
void mut_num(yeptris_json_tape* t) {
    set_kind(t, 4, YEP_T_NUM); /* the lenient entry's deferred number span */
}
void mut_container_at_key(yeptris_json_tape* t) {
    t->recs[7] = TJ_REC(0, 0, YEP_T_SEQ_OPEN); /* a container at a map's key position */
}
void mut_scalar_at_key(yeptris_json_tape* t) {
    set_kind(t, 7, YEP_T_INT); /* a non-string key */
}
void mut_unbalanced(yeptris_json_tape* t) {
    t->count -= 1; /* the root's CLOSE is gone */
}
void mut_scalar_root_then_more(yeptris_json_tape* t) {
    t->recs[1] = TJ_REC(7, 1, YEP_T_INT); /* the root record becomes the span "1" */
}
void mut_depth_past_bound(yeptris_json_tape* t) {
    /* 300 nested sequences — deeper than the parse walk's own 256 bound
     * (so no parse produces it), inside the materializer's 1000 */
    const char* src = (const char*)t->_src;
    size_t n = 0;
    for (int i = 0; i < 300; i++) {
        t->recs[n++] = TJ_REC(0, 0, YEP_T_SEQ_OPEN);
    }
    t->recs[n++] = TJ_REC((uint32_t)(std::strchr(src, '1') - src), 1, YEP_T_INT);
    for (int i = 0; i < 300; i++) {
        t->recs[n++] = TJ_REC(1, 0, YEP_T_CLOSE);
    }
    t->count = n;
    t->_cols_ready = 0;
}

} // namespace

TEST(TapeJsonRoute, DeclineShapesFallToTheTreeWalk) {
    /* records: DOC MAP_OPEN "a" SEQ_OPEN 1 2 MAP_OPEN "b" "x" CLOSE CLOSE "c" "y" CLOSE */
    const char* src = R"({"a": [1, 2, {"b": "x"}], "c": "y"})";
    expect_decline_matches_tree_walk(src, "mut_doc_mid",
                                     mut_doc_mid); /* the pair's value: no fuse */
    expect_decline_matches_tree_walk(src, "mut_pair_value_num",
                                     mut_pair_value_num); /* NULL both sides */
    expect_decline_matches_tree_walk(src, "mut_pair_value_kind_past_enum",
                                     mut_pair_value_kind_past_enum); /* NULL both sides */
    expect_decline_matches_tree_walk(R"({"a": {"b": "x"}, "c": "y"})", "mut_odd_child",
                                     mut_odd_child);
    expect_decline_matches_tree_walk(src, "mut_num", mut_num); /* the tree: NUM classifies to INT */
    expect_decline_matches_tree_walk(src, "mut_container_at_key", mut_container_at_key);
    expect_decline_matches_tree_walk(src, "mut_scalar_at_key", mut_scalar_at_key);
    expect_decline_matches_tree_walk(src, "mut_unbalanced",
                                     mut_unbalanced); /* NULL: depth != 0 at the end */
    expect_decline_matches_tree_walk(src, "mut_scalar_root_then_more", mut_scalar_root_then_more);
    /* NOT built here: (a) the 0xFFFFFF len marker (a CONT-extended >= 16 MiB
     * token) — the columns carry the marker to the materializer too, whose
     * string arm reads the span length unchecked; (b) a kind YEP_T_CONT
     * record — the constant (8) is YEP_T_MAP_OPEN's value in the tape.h
     * enum, so no record can carry it distinctly. No parse emits either
     * (tape.h); the walk's marker decline is a defensive arm only. */
}

/* The depth bound pins exactly: the parse's own 256 levels ride the
 * route (lvl[255] is the last slot), one more declines to the tree. */
TEST(TapeJsonRoute, DepthBoundMatchesTheParseWalk) {
    std::string deep(256, '[');
    deep += "1";
    deep.append(256, ']');
    Lazy d(deep.c_str());
    d.expect_lazy(); /* the parse's LPUSH admits exactly 256 levels */
    const std::string routed = json(d.h);
    EXPECT_EQ(routed, deep + "\n");
    EXPECT_EQ(d.doc()->dom, nullptr); /* the route answered at the bound */

    /* the capacity (len + 2 records) covers the rewritten 300-deep tape */
    std::string room = "{\"pad\": \"";
    room.append(640, 'p');
    room += "\", \"a\": [1, 2, {\"b\": \"x\"}], \"c\": \"y\"}";
    Lazy e(room.c_str());
    e.expect_lazy();
    mut_depth_past_bound(e.tape());
    std::string want(300, '[');
    want += "1";
    want.append(300, ']');
    want += "\n";
    EXPECT_EQ(json(e.h), want);
    ASSERT_NE(e.doc()->dom, nullptr); /* declined -> the tree was built */
}

/* A re-spelled float token must OUTLIVE tq_resolve (#1829's pin found
 * it): json_typed_token prints the number into the caller's buffer and
 * the tape route writes the token from the CALLER's frame — a buffer
 * local to tq_resolve was dead by then, a stack-use-after-return whose
 * symptom is garbage digits on the Linux Debug builds (Linux ASan
 * reports it; Release and macOS survive by frame luck, so this vector
 * is the symptom pin and the Linux sanitizer legs are the detector).
 * Both token paths carry the storage: the single-token walk (TQ_SLOT_
 * TOKEN) and the fused pair's value (TQ_SLOT_PAIR). */
TEST(TapeJsonRoute, RespelledFloatTokensOutliveResolve) {
    Lazy seq("[1e-9, 1e-7, 1.2345678901234566e-9, -1.2345678901234566e-9, 1e21, 1e15, 1e-10]");
    seq.expect_lazy();
    const std::string wide = "[0.000000001, 0.0000001, 0.0000000012345678901234566, "
                             "-0.0000000012345678901234566, 1e+21, 1e+15, 1e-10]\n";
    EXPECT_EQ(json(seq.h), wide);
    EXPECT_EQ(json(seq.h, 1), "[0.000000001,0.0000001,0.0000000012345678901234566,"
                              "-0.0000000012345678901234566,1e+21,1e+15,1e-10]\n");

    /* the fused pair path: the value token resolves with the key */
    Lazy pair("{\"a\": 1e-9, \"b c\": -1.2345678901234566e-9, \"d\": 1e21}");
    pair.expect_lazy();
    EXPECT_EQ(json(pair.h),
              "{\"a\": 0.000000001, \"b c\": -0.0000000012345678901234566, \"d\": 1e+21}\n");
    EXPECT_EQ(json(pair.h, 1),
              "{\"a\":0.000000001,\"b c\":-0.0000000012345678901234566,\"d\":1e+21}\n");

    /* and the tree walk over the same records writes the same bytes */
    ASSERT_NE(yeptris_document_root(pair.h, 0), nullptr);
    EXPECT_EQ(json(pair.h),
              "{\"a\": 0.000000001, \"b c\": -0.0000000012345678901234566, \"d\": 1e+21}\n");
}

/* The kind-derived typed spellings (#1935): the walk writes the literal
 * words and the JSON-number ints from the record's KIND alone — the
 * strict record walk validated the literal word and the int grammar at
 * record time (tape.c's literal/digits-only arms), so the resolver's
 * bool scan and json_int_token re-derivation answered what the kind
 * already says. The bytes must equal the materialized tree walk's,
 * which still re-derives the tag through json_typed_token. Every
 * literal kind, the int edge shapes (-0, 0, negative, 64-bit overflow
 * — source text kept), and a float beside them. */
TEST(TapeJsonRoute, TypedTokensSpellFromTheirKind) {
    const char* docs[] = {
        R"([null, true, false, 0, -0, 1, -1, 12345678901234567890, -9223372036854775809])",
        R"({"a": null, "b": true, "c": false, "d": 0, "e": -0, "f": 12345})",
        R"({"n": null, "t": true, "f": false, "i": 7, "fl": 1.5, "e": 1e10, "big": 1e309})",
        R"([{"k": [true, false, null]}, {"k": 12}])",
    };
    for (const char* src : docs) {
        Lazy a(src);
        a.expect_lazy();
        const std::string tape = json(a.h);
        const std::string tape_c = json(a.h, 1);
        /* the tree route: force the materialization, then serialize */
        Lazy b(src);
        ASSERT_NE(yeptris_document_root(b.h, 0), nullptr);
        EXPECT_EQ(tape, json(b.h)) << src;
        EXPECT_EQ(tape_c, json(b.h, 1)) << src;
    }
}

/* The escape-free proof is ONE byte test (#1935 remainder): a string
 * span is json-clean iff it carries no backslash, which is sound only
 * because these tapes have ONE producer — parse_json's clean_only fused
 * walk. Its STR spans carry no quote (the scan closed the string on the
 * first unescaped one), no C0 control (raw controls reject) and no high
 * byte (clean_only rejects them), so the yep_scan_json_clean fact
 * reduces to "no backslash". Pin the invariant against the producer over
 * every escape shape, and pin the routed bytes against the materialized
 * tree walk. */
TEST(TapeJsonRoute, CleanSpansAreBackslashFree) {
    const char* docs[] = {
        R"({"a": "plain", "b": "with space", "c": ""})",
        "{\"esc\": \"a\\nb\\t\\u0001\", \"q\": \"\\\"\", \"bs\": \"a\\\\b\"}",
        "{\"long\": \"0123456789abcdefghij\", \"u\": \"\\u00e9\", \"k\\n\": \"v\"}",
        "[\"\\u0000\", \"\\/\\b\\f\\r\", \"\\u0041\\u0062\", \"x\"]",
        ("{\"d\": \"del\x7f"
         "byte\", \"tail\": \"ends with backslash \\\\\"}"),
    };
    for (const char* src : docs) {
        SCOPED_TRACE(src);
        Lazy d(src);
        d.expect_lazy();
        const yeptris_json_tape* t = d.tape();
        const char* s = (const char*)t->_src;
        for (size_t i = 1; i < t->count; i++) {
            uint64_t r = t->recs[i];
            if ((r & 0xFFu) != YEP_T_STR) {
                continue;
            }
            uint32_t off = (uint32_t)(r >> 32);
            uint32_t len = (uint32_t)((r >> 8) & 0xFFFFFFu);
            const char* p = s + off;
            EXPECT_EQ(yep_scan_json_clean(p, len), memchr(p, '\\', len) == NULL)
                << "record " << i << " span [" << std::string(p, len) << "]";
        }
        const std::string routed = json(d.h);
        Lazy b(src);
        ASSERT_NE(yeptris_document_root(b.h, 0), nullptr);
        EXPECT_EQ(routed, json(b.h));
        EXPECT_EQ(json(d.h, 1), json(b.h, 1));
    }
}

/* The producer's per-record escape bits (#1935 remainder 2): the
 * bitset yep_lazy_esc_bits derives from the lazy tape marks exactly the
 * STR records whose span carries a backslash — the serialize's clean
 * proof (its fast arm trusts a clear bit and runs no probe). Pin the
 * bits against the span bytes over every escape shape, and pin the
 * routed bytes (bits -> slow arm for the dirty records) against the
 * materialized tree walk. */
TEST(TapeJsonRoute, EscapeBitsPinTheProducer) {
    const char* docs[] = {
        R"({"a": "plain", "b": "with space", "c": "", "d": {"e": [1, "f"]}})",
        "{\"esc\": \"a\\nb\\t\\u0001\", \"q\": \"\\\"\", \"bs\": \"a\\\\b\"}",
        "{\"long\": \"0123456789abcdefghij\", \"u\": \"\\u00e9\", \"k\\n\": \"v\"}",
        "[\"\\u0000\", \"\\/\\b\\f\\r\", \"\\u0041\\u0062\", \"x\"]",
        ("{\"longesc\": \"0123456789abcdef\\n0123456789abcdef\", "
         "\"tail\": \"end \\\\\"}"),
        ("{\"d\": \"del\x7f"
         "byte\", \"tail\": \"ends with backslash \\\\\"}"),
    };
    for (const char* src : docs) {
        SCOPED_TRACE(src);
        Lazy d(src);
        d.expect_lazy();
        const yeptris_json_tape* t = d.tape();
        const char* s = (const char*)t->_src;
        const uint8_t* bits = yep_lazy_esc_bits(t);
        ASSERT_NE(bits, nullptr);
        for (size_t i = 1; i < t->count; i++) {
            uint64_t r = t->recs[i];
            if ((r & 0xFFu) != YEP_T_STR) {
                continue;
            }
            uint32_t off = (uint32_t)(r >> 32);
            uint32_t len = (uint32_t)((r >> 8) & 0xFFFFFFu);
            bool want = memchr(s + off, '\\', len) != NULL;
            bool got = ((bits[i >> 3] >> (i & 7)) & 1u) != 0;
            EXPECT_EQ(got, want) << "record " << i << " span [" << std::string(s + off, len) << "]";
        }
        const std::string routed = json(d.h);
        Lazy b(src);
        ASSERT_NE(yeptris_document_root(b.h, 0), nullptr);
        EXPECT_EQ(routed, json(b.h));
        EXPECT_EQ(json(d.h, 1), json(b.h, 1));
    }
}
