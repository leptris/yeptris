/* test_ytape.cpp — the packed YAML record tape's gates (#378).
 *
 * Differential law first: replay ≡ direct build. Every corpus input
 * parses BOTH ways — the eager route (the engine building into the
 * DOM) and the tape route (the recorder packing, replay unpacking) —
 * and the built trees must be node-for-node identical (shape, spans,
 * tags, values). Then the lazy lifecycle: parse-only carries the
 * tape, first access materializes, free without access stays free,
 * and error precedence matches the eager route exactly.
 */

#include <string>
#include <vector>

#ifndef _WIN32
#include <dirent.h>
#endif

#include "doc.h"
#include "dom/dom.h"
#include "dom/ytape.h"
#include "tape_in.h"

#include <gtest/gtest.h>
#include <yeptris.h>

namespace {

const char* sv_bytes(const yep_dom* d, yep_sview sv, uint32_t* len) {
    *len = sv.len;
    if (sv.len == 0) {
        return "";
    }
    return (sv.off & YEP_SV_INPUT ? d->str : d->input_base) + (sv.off & YEP_SV_OFF);
}

::testing::AssertionResult doms_equal(const yep_dom* a, const yep_dom* b) {
    if (a->dcount != b->dcount) {
        return ::testing::AssertionFailure() << "dcount " << a->dcount << " vs " << b->dcount;
    }
    if (a->ncount != b->ncount) {
        return ::testing::AssertionFailure() << "ncount " << a->ncount << " vs " << b->ncount;
    }
    for (uint32_t i = 0; i < a->dcount; i++) {
        if (a->docs[i] != b->docs[i]) {
            return ::testing::AssertionFailure() << "doc[" << i << "]";
        }
    }
    for (uint32_t i = 0; i < a->ncount; i++) {
        const yep_dnode* x = &a->nodes[i];
        const yep_dnode* y = &b->nodes[i];
        if (x->kind != y->kind || x->style != y->style || x->tag_id != y->tag_id ||
            x->implicit != y->implicit || x->flow != y->flow || x->first_child != y->first_child ||
            x->next_sibling != y->next_sibling || x->target != y->target || x->count != y->count) {
            return ::testing::AssertionFailure() << "node[" << i << "] shape";
        }
        uint32_t la = 0, lb = 0;
        const char* pa = sv_bytes(a, x->value, &la);
        const char* pb = sv_bytes(b, y->value, &lb);
        if (la != lb || memcmp(pa, pb, la) != 0) {
            return ::testing::AssertionFailure()
                   << "node[" << i << "] value '" << std::string(pa, la).substr(0, 40) << "' vs '"
                   << std::string(pb, lb).substr(0, 40) << "'";
        }
    }
    return ::testing::AssertionSuccess();
}

} // namespace

TEST(YTape, ReplayedTreeMatchesDirectParse) {
    /* the corpus: every block shape the engine classifies (pairs,
     * opens, items), flow at both roots and nested, anchors and alias
     * targets across the four carriers (event, scalar, pair, flow),
     * quoted/escaped/folded/literal content (pool spans), explicit
     * tags, multi-document streams, empty collections, comments */
    const char* docs[] = {
        "a: 1\nb: two\n",
        "- 1\n- two\n- three\n",
        "- name: x\n  values: [1, 2, 3]\n- name: y\n  values: []\n",
        "outer:\n  inner:\n    deep: {k: v, k2: [a, b]}\n",
        "flow: {a: 1, b: [x, y, {c: d}]}\n",
        "[1, 2.5, -3, true, false, null, plain]\n",
        "{a: 1}\n",
        "empty-map: {}\nempty-seq: []\n",
        "\"double quoted\": value\n'single': value2\n",
        "esc: \"a\\\"q\\\\b\\ne\\u00e9\"\n",
        "folded: >\n  line one\n  line two\n\n  after blank\n",
        "literal: |\n  raw line 1\n  raw line 2\n",
        "plain multiline: this is\n  one long scalar\n",
        "anchored: &a value\nref: *a\n",
        "base: &b\n  x: 1\nuser:\n  <<: *b\n  y: 2\n",
        "list_anchor: &L\n  - 1\n  - 2\nagain: *L\n",
        /* the #1303 family: the sibling pair after an ANCHORED block
         * seq value. The root-level alias twin above bails on the
         * anchored_first law; these defer the alias (or drop it) so
         * the tape route owns the input end to end */
        "k: &a\n  - x\nnext: 1\n",
        "k: &a\n  - x\nnext:\n  deep: 2\n",
        "remediable_types: &vt\n  - :reference_violation\nseverity_levels:\n  "
        "critical:\n    violation_types: *vt\n    default_weight: 5\n",
        "!!str tagged: value\nexplicit: !!int 42\n",
        "tagged anchor: &t !!str hello\ntarget: *t\n",
        "key anchor: &k v\npair: {&ik ik: *k}\n",
        "---\na: 1\n---\nb: 2\n",
        /* the flow-root-with-doc-start gap (found by the canonical
         * round-trip after the flip): DOCUMENT_START then a FLOW build */
        "---\n{\"a\": 1, \"b\": [\"x\", \"y\"], \"c\": {\"d\": 2}}\n",
        "--- [1, 2, 3]\n",
        "---\n---\n",
        "---\n- a\n--- \n- b\n...\n",
        "# leading comment\nkey: value # trailing\n# end\n",
        "? complex\n: key\n",
        "nested sequences:\n  - - a\n    - b\n  - - c\n",
        "deep:\n"
        "  -\n"
        "    -\n"
        "      - bottom\n",
        "num: 42\nneg: -7\nflt: 3.25\nexp: 1e3\n",
        "empty: \ntab_free: ok\n",
        "%YAML 1.2\n---\ndoc: after directive\n",
        "a: &x [1, 2]\nb: *x\nc: &y {m: 1}\nd: *y\n",
    };
    for (const char* doc : docs) {
        size_t len = strlen(doc);
        YeptrisStatus st = YEPTRIS_OK, st2 = YEPTRIS_OK;
        YeptrisDocument direct = yeptris_parse_ex(doc, len, NULL, &st);
        ASSERT_NE(direct, nullptr) << doc;
        ASSERT_EQ(st, YEPTRIS_OK) << doc;
        YeptrisDocument lazy = yeptris_parse_ytape_ex(doc, len, NULL, &st2);
        ASSERT_NE(lazy, nullptr) << doc;
        ASSERT_EQ(st2, YEPTRIS_OK) << doc;

        /* parse-only: no tree built */
        EXPECT_EQ(((yeptris_document*)lazy)->dom, nullptr) << doc;
        EXPECT_NE(((yeptris_document*)lazy)->lazy_tape, nullptr) << doc;

        const yep_dom* a = yep_doc_dom((yeptris_document*)direct);
        const yep_dom* b = yep_doc_dom((yeptris_document*)lazy);
        ASSERT_NE(a, nullptr) << doc;
        ASSERT_NE(b, nullptr) << doc;
        EXPECT_TRUE(doms_equal(a, b)) << doc;
        yeptris_document_free(direct);
        yeptris_document_free(lazy);
    }
}

#ifndef _WIN32
TEST(YTape, PsychPureCorpusMatches) {
    /* the in-tree raw-YAML corpus: every file parses both ways, trees
     * identical — the breadth arm of the differential gate */
    const char* dir = TEST_YTAPE_CORPUS_DIR "/psych-pure";
    DIR* dp = opendir(dir);
    ASSERT_NE(dp, nullptr) << dir;
    struct dirent* de = nullptr;
    unsigned tried = 0;
    while ((de = readdir(dp)) != nullptr) {
        size_t n = strlen(de->d_name);
        if (n < 5 || strcmp(de->d_name + n - 5, ".yaml") != 0) {
            continue;
        }
        std::string path = std::string(dir) + "/" + de->d_name;
        FILE* f = fopen(path.c_str(), "rb");
        ASSERT_NE(f, nullptr) << path;
        std::string body;
        char buf[4096];
        size_t got = 0;
        while ((got = fread(buf, 1, sizeof(buf), f)) > 0) {
            body.append(buf, got);
        }
        fclose(f);

        YeptrisStatus st1 = YEPTRIS_OK, st2 = YEPTRIS_OK;
        YeptrisDocument direct = yeptris_parse_ex(body.data(), body.size(), NULL, &st1);
        YeptrisDocument lazy = yeptris_parse_ytape_ex(body.data(), body.size(), NULL, &st2);
        SCOPED_TRACE(path);
        tried++; /* every file parity-checks; error fixtures too */
        ASSERT_EQ(st1, st2) << path;
        ASSERT_EQ((direct != nullptr), (lazy != nullptr)) << path;
        if (direct == nullptr) {
            continue; /* an expected-parse-error fixture: parity holds */
        }
        EXPECT_TRUE(doms_equal(yep_doc_dom((yeptris_document*)direct),
                               yep_doc_dom((yeptris_document*)lazy)))
            << path;
        yeptris_document_free(direct);
        yeptris_document_free(lazy);
        tried++;
    }
    closedir(dp);
    EXPECT_GT(tried, 10u) << "the corpus sweep ran";
}
#endif

TEST(YTape, MaterializedTreeSurvivesMutationAndSerialize) {
    const char* doc = "a: 1\nb:\n  - x\n  - y\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_ytape_ex(doc, strlen(doc), NULL, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(d, nullptr);

    size_t len = 0;
    char* out = yeptris_serialize(d, &len);
    ASSERT_NE(out, nullptr);
    const char* want = "a: 1\nb:\n- x\n- y\n";
    ASSERT_EQ(len, strlen(want));
    EXPECT_EQ(memcmp(out, want, len), 0);
    yeptris_free(out);
    yeptris_document_free(d);
}

TEST(YTape, FreeWithoutAccessNeverMaterializes) {
    const char* doc = "a: [1, 2, 3]\nb: {c: d}\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_ytape_ex(doc, strlen(doc), NULL, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(d, nullptr);
    yeptris_document* doc_p = (yeptris_document*)d;
    EXPECT_EQ(doc_p->dom, nullptr);
    EXPECT_EQ(doc_p->lazy_kind, 1);
    yeptris_document_free(d); /* no tree access at all */
}

TEST(YTape, ErrorParityWithEagerParse) {
    const char* bad[] = {
        "a: [1, 2\n",        /* unclosed flow */
        "key: *undefined\n", /* alias without anchor */
        "{a: 1\n",           /* broken flow map */
        "a:\n- b\n  c: d\n", /* bad indentation */
        "\"unterminated\n",
    };
    for (const char* s : bad) {
        YeptrisStatus st1 = YEPTRIS_OK, st2 = YEPTRIS_OK;
        YeptrisDocument e1 = yeptris_parse_ex(s, strlen(s), NULL, &st1);
        YeptrisDocument e2 = yeptris_parse_ytape_ex(s, strlen(s), NULL, &st2);
        EXPECT_EQ(st1, st2) << s;
        EXPECT_EQ((e1 != nullptr), (e2 != nullptr)) << s;
        yeptris_document_free(e1);
        yeptris_document_free(e2);
    }
}

TEST(YTape, ComposerRejectionOnBothRoutes) {
    /* #847 law two (the nightly's r101 split): the scanner emits the
     * ALIAS event for any name; the composers — the eager DOM sink
     * AND the record tape, which replays into a DOM — reject an
     * unresolvable one at parse time (libyaml's "found undefined
     * alias"). Event consumers keep the carry (the recorder pin in
     * test_parse.cpp). */
    const char* bad[] = {
        "bad: *missing\n",  /* the name is defined nowhere */
        "[*a, &a 1]\n",     /* a true forward reference */
        "a: &x 1\nb: *y\n", /* defined name beside the undefined one */
    };
    for (const char* s : bad) {
        YeptrisStatus st1 = YEPTRIS_OK, st2 = YEPTRIS_OK;
        YeptrisDocument e1 = yeptris_parse_eager_ex(s, strlen(s), NULL, &st1);
        YeptrisDocument e2 = yeptris_parse_ex(s, strlen(s), NULL, &st2);
        EXPECT_EQ(e1, nullptr) << s;
        EXPECT_EQ(st1, YEPTRIS_ERROR_PARSE) << s;
        EXPECT_EQ(e2, nullptr) << s;
        EXPECT_EQ(st2, YEPTRIS_ERROR_PARSE) << s;
        if (st1 == YEPTRIS_ERROR_PARSE) {
            uint32_t line = 0, col = 0;
            const char* msg = yeptris_last_error(&line, &col);
            EXPECT_STRNE(msg, "") << s;
            EXPECT_GE(line, 1u) << s;
        }
        yeptris_document_free(e1);
        yeptris_document_free(e2);
    }
}

TEST(YTape, EmptyStreamReturnsNullBothWays) {
    YeptrisStatus st1 = YEPTRIS_OK, st2 = YEPTRIS_OK;
    YeptrisDocument e1 = yeptris_parse_ex("", 0, NULL, &st1);
    YeptrisDocument e2 = yeptris_parse_ytape_ex("", 0, NULL, &st2);
    EXPECT_EQ(st1, YEPTRIS_OK);
    EXPECT_EQ(st2, YEPTRIS_OK);
    EXPECT_EQ(e1, nullptr);
    EXPECT_EQ(e2, nullptr);
    yeptris_document_free(e1);
    yeptris_document_free(e2);
}

TEST(YTape, Compat11SchemaMatches) {
    const char* doc = "y: yes\nn: no\noct: 0o17\ntruthy: on\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisParseOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.schema = YEPTRIS_SCHEMA_11_COMPAT;
    YeptrisDocument direct = yeptris_parse_ex(doc, strlen(doc), &opts, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(direct, nullptr);
    YeptrisDocument lazy = yeptris_parse_ytape_ex(doc, strlen(doc), &opts, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(lazy, nullptr);
    EXPECT_TRUE(
        doms_equal(yep_doc_dom((yeptris_document*)direct), yep_doc_dom((yeptris_document*)lazy)))
        << doc;
    yeptris_document_free(direct);
    yeptris_document_free(lazy);
}

TEST(YTape, RootPendingPairArmsTheSecondRootLaw) {
    /* issue #630 (the nightly's run 39064966578): a root pair whose
     * value container FOLLOWS (" k: &a" -> the pending arm) never set
     * st[0].content_col, so the col-0 later line read as "root pairs
     * at column 0" and the tape accepted the second root the engine
     * (and Psych) reject. The walk now tracks root_pair_col (the
     * first root pair's own column) beside root_open and rejects any
     * dedent below it — content_col stays untouched (arming it broke
     * the " k: \n j: w" siblings into four root scalars, the next
     * nightly's crash-753ce4c1). */
    const char* reject = " k: &a\n  - r\na: b\n";
    const char* accept[] = {
        "k: &v\n  - x\nz: 2\n", /* col-0 root: a sibling, not a dedent */
        "- &a\n  - r\n- b\n",   /* seq root: no pair law */
        "k: &v\n  - x\n",       /* pending value, no second root */
        "k: &v\nz: 2\n",        /* inline-neighbour pending pair */
        " k: v\n j: w\n",       /* the working twin, stays rejected */
    };
    YeptrisStatus st1 = YEPTRIS_OK, st2 = YEPTRIS_OK;
    YeptrisDocument e1 = yeptris_parse_ex(reject, strlen(reject), NULL, &st1);
    YeptrisDocument e2 = yeptris_parse_ytape_ex(reject, strlen(reject), NULL, &st2);
    EXPECT_NE(st1, YEPTRIS_OK) << reject;
    EXPECT_EQ(st1, st2) << reject; /* the routes must not split */
    yeptris_document_free(e1);
    yeptris_document_free(e2);
    for (const char* s : accept) {
        st1 = YEPTRIS_OK;
        st2 = YEPTRIS_OK;
        e1 = yeptris_parse_ex(s, strlen(s), NULL, &st1);
        e2 = yeptris_parse_ytape_ex(s, strlen(s), NULL, &st2);
        EXPECT_EQ(st1, YEPTRIS_OK) << s;
        ASSERT_EQ(st1, st2) << s;
        EXPECT_TRUE(
            doms_equal(yep_doc_dom((yeptris_document*)e1), yep_doc_dom((yeptris_document*)e2)))
            << s;
        yeptris_document_free(e1);
        yeptris_document_free(e2);
    }
}

TEST(YTape, AnchoredSeqSiblingPairKeepsTheRootPairForm) {
    /* issue #1303: after "k: &a" resolves into a block SEQUENCE (the
     * dash-resolves-pending branch's ANCHORED arm), st[0].content_col
     * stayed 0 — the non-anchored twin arms it (the nightly's run
     * 38128905644), the anchored MAP twin arms it — so the next
     * sibling key re-fired the contentless-root law in yt_f_open_form,
     * a second OPEN landed in the root's spent-key slot, and the
     * replay paired the fresh map as a KEY ([mapping, scalar ""]).
     * The drain walk (yeptris_parse_ex) is the reference law. The
     * repro's alias rides INSIDE the nested map: a root-level alias
     * pair hits the anchored_first bail and rides the engine, which
     * is why the corpus's list_anchor entry never fired this. */
    const char* repro = "remediable_types: &vt\n"
                        "  - :reference_violation\n"
                        "severity_levels:\n"
                        "  critical:\n"
                        "    violation_types: *vt\n"
                        "    default_weight: 5\n"
                        "    max_penalty: 20\n";
    YeptrisStatus st = YEPTRIS_OK, st2 = YEPTRIS_OK;
    YeptrisDocument direct = yeptris_parse_ex(repro, strlen(repro), NULL, &st);
    YeptrisDocument lazy = yeptris_parse_ytape_ex(repro, strlen(repro), NULL, &st2);
    ASSERT_EQ(st, YEPTRIS_OK) << repro;
    ASSERT_EQ(st2, YEPTRIS_OK) << repro;
    EXPECT_TRUE(
        doms_equal(yep_doc_dom((yeptris_document*)direct), yep_doc_dom((yeptris_document*)lazy)))
        << repro;
    /* the root pairs: [scalar "remediable_types", seq], [scalar
     * "severity_levels", mapping] — the skew made pair 2
     * [mapping, scalar ""] */
    const yep_dom* d = yep_doc_dom((yeptris_document*)lazy);
    ASSERT_GE(d->dcount, 1u);
    ASSERT_GE(d->ncount, 4u);
    uint32_t r = d->docs[0];
    uint32_t k1 = d->nodes[r].first_child;
    ASSERT_NE(k1, UINT32_MAX);
    uint32_t v1 = d->nodes[k1].next_sibling;
    uint32_t k2 = v1 != UINT32_MAX ? d->nodes[v1].next_sibling : UINT32_MAX;
    uint32_t v2 = k2 != UINT32_MAX ? d->nodes[k2].next_sibling : UINT32_MAX;
    ASSERT_NE(v1, UINT32_MAX);
    ASSERT_NE(k2, UINT32_MAX);
    ASSERT_NE(v2, UINT32_MAX);
    EXPECT_EQ(d->nodes[k1].kind, YEP_DOM_SCALAR);
    EXPECT_EQ(d->nodes[v1].kind, YEP_DOM_SEQUENCE);
    EXPECT_EQ(d->nodes[k2].kind, YEP_DOM_SCALAR);
    EXPECT_EQ(d->nodes[v2].kind, YEP_DOM_MAPPING);
    uint32_t klen = 0;
    const char* kbytes = sv_bytes(d, d->nodes[k2].value, &klen);
    EXPECT_EQ(std::string(kbytes, klen), "severity_levels");
    yeptris_document_free(direct);
    yeptris_document_free(lazy);
}

TEST(YTape, SixteenMiBLineBailsToTheEngineRecorder) {
    /* issue #1819: the fused block runner packed a line's key, value and
     * dash-item spans as [off:32][len:24] words with no guard — a 16 MiB
     * plain or quoted value replayed as "" (16 MiB) or a 5-character
     * remainder (16 MiB + 5), status OK. A line at or past the span word's
     * 24 bits now bails to the engine route, whose recorder carries such a
     * span through the pool form (32-bit length). Pinned at the boundary
     * on both sides: the replayed tree equals the eager build's and the
     * value's LENGTH is the content's — never a masked one. */
    const size_t MiB = 1u << 20;
    const size_t sizes[] = {16 * MiB - 1, 16 * MiB, 16 * MiB + 5};
    for (size_t sz : sizes) {
        const std::string bodies[] = {
            "a: " + std::string(sz, 'h') + "\n",      /* plain value */
            "a: \"" + std::string(sz, 'h') + "\"\n",  /* quoted value */
            "a:\n  - " + std::string(sz, 'h') + "\n", /* nested dash item */
            "- " + std::string(sz, 'h') + "\n",       /* root dash item */
        };
        for (int k = 0; k < 4; k++) {
            SCOPED_TRACE("shape " + std::to_string(k) + " size " + std::to_string(sz));
            const std::string& doc = bodies[k];
            /* both entries set *status on failure only (the handle-or-NULL
             * contract) — start from OK */
            YeptrisStatus st1 = YEPTRIS_OK, st2 = YEPTRIS_OK;
            YeptrisDocument direct = yeptris_parse_eager_ex(doc.data(), doc.size(), NULL, &st1);
            YeptrisDocument lazy = yeptris_parse_ytape_ex(doc.data(), doc.size(), NULL, &st2);
            const yep_dom* a = direct ? yep_doc_dom((yeptris_document*)direct) : nullptr;
            const yep_dom* b = lazy ? yep_doc_dom((yeptris_document*)lazy) : nullptr;
            int equal = (a != nullptr && b != nullptr && doms_equal(a, b)) ? 1 : 0;
            /* the replayed tree's scalar carries the WHOLE span */
            int full = 0;
            uint32_t seen = 0;
            if (b != nullptr) {
                for (uint32_t i = 0; i < b->ncount; i++) {
                    if (b->nodes[i].kind != YEP_DOM_SCALAR) {
                        continue;
                    }
                    uint32_t len = 0;
                    (void)sv_bytes(b, b->nodes[i].value, &len);
                    seen = len;
                    if (len == (uint32_t)sz) {
                        full = 1;
                    }
                }
            }
            yeptris_document_free(direct);
            yeptris_document_free(lazy);
            ASSERT_EQ(st1, YEPTRIS_OK);
            ASSERT_EQ(st2, YEPTRIS_OK);
            EXPECT_EQ(equal, 1);
            EXPECT_EQ(full, 1) << "last scalar length " << seen;
        }
    }
}

/* The replay's span memo keys a span by its EXACT bytes (dom.c). Its first
 * version masked the low word with `1ull << (len * 8)` — a shift by 64 at
 * exactly eight bytes: UB, and on arm64 a ZERO key, so every 8-byte span
 * false-hit the first one and inherited its tag and facts. The UBSan gate
 * caught the shift; this pins the consequence a shift check cannot: three
 * 8-byte scalars of different tag (and one the emitter must quote), and
 * 12- and 13-byte pairs that differ in their LAST byte only, through
 * the lazy route against the EAGER build, whose generic builders carry no
 * memo. */
TEST(YTape, SpanMemoIsExactAtEightBytes) {
    const char* doc = "12345678: 3.141592\nabcdefgh: 12345678\nlist:\n  - 3.141592\n  - abcdefgh\n"
                      "  - 99999999\nk: ab\tcdefg\nj: abcdefg\n"
                      /* past eight bytes: the second word carries the key
                       * (the fix's first draft masked the low word with an
                       * index past the table's end) */
                      "123456789012: abcdefghijkl\nabcdefghijkl: 123456789012\n"
                      /* the same eleven bytes and length, one last byte and
                       * one tag apart: only an exact SECOND word tells them */
                      "12345678901x: 123456789012\n123456789012: 12345678901x\n";
    size_t len = strlen(doc);
    YeptrisStatus st = YEPTRIS_OK, st2 = YEPTRIS_OK;
    YeptrisDocument eager = yeptris_parse_eager_ex(doc, len, NULL, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(eager, nullptr);
    YeptrisDocument lazy = yeptris_parse_ytape_ex(doc, len, NULL, &st2);
    ASSERT_EQ(st2, YEPTRIS_OK);
    ASSERT_NE(lazy, nullptr);
    const yep_dom* a = yep_doc_dom((yeptris_document*)eager);
    const yep_dom* b = yep_doc_dom((yeptris_document*)lazy);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    EXPECT_TRUE(doms_equal(a, b)) << doc;
    /* the fact bits ride the emission: a plain-unsafe span a false hit
     * marked clean would write plain and re-parse differently */
    size_t la = 0, lb = 0;
    char* sa = yeptris_serialize(eager, &la);
    char* sb = yeptris_serialize(lazy, &lb);
    ASSERT_NE(sa, nullptr);
    ASSERT_NE(sb, nullptr);
    EXPECT_EQ(la, lb);
    EXPECT_EQ(0, memcmp(sa, sb, la));
    yeptris_free(sa);
    yeptris_free(sb);
    yeptris_document_free(eager);
    yeptris_document_free(lazy);
}
