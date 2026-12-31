/* test_ytape_emit.cpp — the direct ytape emit routes (#2017): a fresh
 * YAML parse carries the record tape, not a tree, and the serializers
 * write their bytes straight from the records — the direct YAML record
 * walk for the block shapes the serialbench fixtures are made of, the
 * lightweight tree builder + the writer's own DOM walk for the rest —
 * byte for byte as the materialized tree walk, and every shape they do
 * not own declines to the DOM route (route law: never a second byte
 * stream).
 *
 * Vectors pin the route's reach (no materialization for the common
 * block shapes), the byte parity against the tree walk over the repo
 * corpus (psych-pure + yaml-test-suite src), the decline shapes, the
 * non-default option and multi-document fallbacks, and the bounded
 * scalar-facts scan the routes price keys and values with. */

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <string>

#ifndef _WIN32
#include <dirent.h>
#endif

#include "doc.h"
#include "dom/ytape.h"
#include "scan/scan.h"
#include <yeptris.h>
#include <yeptris/emit.h>
#include <yeptris/json.h>

namespace {

struct Face {
    std::string bytes;
    bool is_null = false;
};

Face json_face(YeptrisDocument h, int compact = 0) {
    size_t len = 0;
    char* s = compact ? yeptris_serialize_json_ex(h, &len, 1) : yeptris_serialize_json(h, &len);
    Face f;
    f.is_null = (s == nullptr);
    if (s != nullptr) {
        f.bytes.assign(s, len);
    }
    free(s);
    return f;
}

Face yaml_face(YeptrisDocument h) {
    size_t len = 0;
    char* s = yeptris_serialize(h, &len);
    Face f;
    f.is_null = (s == nullptr);
    if (s != nullptr) {
        f.bytes.assign(s, len);
    }
    free(s);
    return f;
}

::testing::AssertionResult faces_equal(const Face& a, const Face& b) {
    if (a.is_null != b.is_null) {
        return ::testing::AssertionFailure() << "null " << a.is_null << " vs " << b.is_null;
    }
    if (!a.is_null && a.bytes != b.bytes) {
        return ::testing::AssertionFailure()
               << "'" << a.bytes.substr(0, 120) << "' vs '" << b.bytes.substr(0, 120) << "'";
    }
    return ::testing::AssertionSuccess();
}

/* One face on a fresh lazy document and on a fresh materialized one;
 * the routed bytes must equal the tree walk's and survive a later
 * materialization of the same lazy document. */
::testing::AssertionResult face_matches_tree(const std::string& src, Face (*face)(YeptrisDocument),
                                             const char* name) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument lazy = yeptris_parse(src.data(), src.size(), &st);
    if (lazy == nullptr) {
        return ::testing::AssertionSuccess(); /* an error fixture: verdicts checked below */
    }
    const Face routed = face(lazy);
    const Face after = face(lazy);
    (void)yep_doc_dom((yeptris_document*)lazy);
    const Face mat = face(lazy);
    yeptris_document_free(lazy);
    YeptrisDocument tree = yeptris_parse(src.data(), src.size(), &st);
    if (tree == nullptr) {
        return ::testing::AssertionFailure() << name << ": the re-parse failed";
    }
    (void)yep_doc_dom((yeptris_document*)tree);
    const Face walked = face(tree);
    yeptris_document_free(tree);
    auto r = faces_equal(routed, walked);
    if (!r) {
        return r << " (" << name << " routed vs tree)";
    }
    r = faces_equal(after, walked);
    if (!r) {
        return r << " (" << name << " second serialization)";
    }
    r = faces_equal(mat, walked);
    if (!r) {
        return r << " (" << name << " after materialize)";
    }
    return ::testing::AssertionSuccess();
}

Face face_json_lazy(YeptrisDocument h) {
    return json_face(h, 0);
}
Face face_json_compact(YeptrisDocument h) {
    return json_face(h, 1);
}
Face face_yaml_lazy(YeptrisDocument h) {
    return yaml_face(h);
}

/* The routed-vs-tree-walk differential for one source document: each
 * face runs on its own fresh parse (so a declining face cannot
 * materialize another's document) and error fixtures keep their parse
 * verdict parity. */
::testing::AssertionResult routed_matches_tree(const std::string& src) {
    YeptrisStatus st = YEPTRIS_OK, st2 = YEPTRIS_OK;
    YeptrisDocument lazy = yeptris_parse(src.data(), src.size(), &st);
    YeptrisDocument eager = yeptris_parse(src.data(), src.size(), &st2);
    const bool ok = st == st2 && (lazy != nullptr) == (eager != nullptr);
    const bool parsed = lazy != nullptr;
    yeptris_document_free(lazy);
    yeptris_document_free(eager);
    if (!ok) {
        return ::testing::AssertionFailure() << "parse verdict parity";
    }
    if (!parsed) {
        return ::testing::AssertionSuccess(); /* an error fixture: verdicts agree */
    }
    auto r = face_matches_tree(src, face_json_lazy, "json");
    if (!r) {
        return r;
    }
    r = face_matches_tree(src, face_json_compact, "json compact");
    if (!r) {
        return r;
    }
    return face_matches_tree(src, face_yaml_lazy, "yaml");
}

const char kSmallYaml[] = "---\n"
                          ":config:\n"
                          "  :database:\n"
                          "    :host: localhost\n"
                          "    :port: 5432\n"
                          "    :name: myapp\n"
                          "    :user: admin\n"
                          "    :password: secret\n"
                          "  :cache:\n"
                          "    :enabled: true\n"
                          "    :ttl: 3600\n";

} // namespace

/* The route's reach: the serialbench small fixture (a block map tree
 * with plain keys and plain/SQ values) writes both faces straight from
 * the records — no tree, no materialization — and the bytes are the
 * tree walk's. */
TEST(YTapeEmit, SmallFixtureWritesFromTheRecordsAndBuildsNoTree) {
    const std::string src = kSmallYaml;
    const std::string want_yaml = ":config:\n"
                                  "  :database:\n"
                                  "    :host: localhost\n"
                                  "    :port: 5432\n"
                                  "    :name: myapp\n"
                                  "    :user: admin\n"
                                  "    :password: secret\n"
                                  "  :cache:\n"
                                  "    :enabled: true\n"
                                  "    :ttl: 3600\n";
    const std::string want_json =
        "{\":config\": {\":database\": {\":host\": \"localhost\", \":port\": 5432, "
        "\":name\": \"myapp\", \":user\": \"admin\", \":password\": \"secret\"}, "
        "\":cache\": {\":enabled\": true, \":ttl\": 3600}}}\n";

    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument h = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(h, nullptr);
    yeptris_document* d = (yeptris_document*)h;
    ASSERT_EQ(d->lazy_kind, 1);
    ASSERT_NE(d->lazy_tape, nullptr);
    ASSERT_EQ(d->dom, nullptr);

    Face j = json_face(h);
    ASSERT_FALSE(j.is_null);
    EXPECT_EQ(j.bytes, want_json);
    EXPECT_EQ(d->dom, nullptr);       /* the serialize built nothing */
    EXPECT_NE(d->lazy_tape, nullptr); /* and left the tape for later */

    Face y = yaml_face(h);
    ASSERT_FALSE(y.is_null);
    EXPECT_EQ(y.bytes, want_yaml);
    EXPECT_EQ(d->dom, nullptr);

    /* compact JSON rides the same route and leaves the tape alone */
    Face jc = json_face(h, 1);
    ASSERT_FALSE(jc.is_null);
    EXPECT_NE(jc.bytes.find("\":config\":{\":database\":{\":host\":\"localhost\""),
              std::string::npos);
    EXPECT_EQ(d->dom, nullptr);

    /* a tree consumer materializes; the tape is gone and the bytes hold */
    ASSERT_NE(yep_doc_dom(d), nullptr);
    EXPECT_EQ(d->lazy_tape, nullptr);
    EXPECT_EQ(json_face(h).bytes, want_json);
    EXPECT_EQ(yaml_face(h).bytes, want_yaml);
    EXPECT_EQ(json_face(h, 1).bytes, jc.bytes);
    yeptris_document_free(h);
}

/* The common block shapes route (the DOM route is never taken): plain
 * maps and sequences, compact seq-of-map items, quoted values, nested
 * sequences — each face byte-identical to the tree walk. */
TEST(YTapeEmit, BlockShapesRouteWithoutMaterializing) {
    const char* docs[] = {
        "a: 1\nb: two\nc: true\nd: null\ne: 3.5\nf: -7\n",
        "- 1\n- two\n- three\n",
        "users:\n  - id: 1\n    name: A\n  - id: 2\n    name: B\n",
        "outer:\n  inner:\n    deep: v\n",
        "n:\n- a\n- b\nm:\n  k: v\n",
        "ts: '2023-01-02T10:00:00Z'\ndq: \"plain text\"\nsq: 'it''s'\n",
        "blank: ''\nvalue: plain with spaces\n",
        "---\n:users:\n- :id: 1\n  :name: User 1\n  :email: user1@example.com\n",
    };
    for (const char* doc : docs) {
        SCOPED_TRACE(doc);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument h = yeptris_parse(doc, strlen(doc), &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(h, nullptr);
        yeptris_document* d = (yeptris_document*)h;
        ASSERT_EQ(d->lazy_kind, 1);
        Face j = json_face(h);
        ASSERT_FALSE(j.is_null);
        EXPECT_EQ(d->dom, nullptr) << "JSON must route without materializing";
        Face y = yaml_face(h);
        ASSERT_FALSE(y.is_null);
        EXPECT_EQ(d->dom, nullptr) << "YAML must route without materializing";
        ASSERT_TRUE(routed_matches_tree(doc));
        yeptris_document_free(h);
    }
}

/* Every record shape the builder owns emits the DOM walk's bytes — flow
 * documents, anchors, aliases, tags, literal/folded scalars, unicode,
 * odd keys, empty collections, multi-document streams, error inputs. */
TEST(YTapeEmit, RoutedBytesMatchTheTreeWalkOnShapes) {
    const char* docs[] = {
        "a: [1, 2, 3]\nb: {c: d}\n",
        "[1, 2.5, -3, true, false, null, plain]\n",
        "{a: 1, b: [x, y]}\n",
        "anchored: &a value\nref: *a\n",
        "base: &b\n  x: 1\nuser:\n  <<: *b\n  y: 2\n",
        "list_anchor: &L\n  - 1\n  - 2\nagain: *L\n",
        "literal: |\n  raw line 1\n  raw line 2\n",
        "folded: >\n  line one\n  line two\n\n  after blank\n",
        "plain multiline: this is\n  one long scalar\n",
        "!!str tagged: value\nexplicit: !!int 42\n",
        "\"double quoted\": value\n'single': value2\n",
        "esc: \"a\\\"q\\\\b\\ne\\u00e9\"\n",
        "empty-map: {}\nempty-seq: []\n",
        "k: \"\"\nk2: ''\n",
        "uni: café\nemoji: \"\\U0001F600\"\n",
        "? complex\n: key\n",
        "nested sequences:\n  - - a\n    - b\n  - - c\n",
        "deep:\n  -\n    -\n      - bottom\n",
        "num: 42\nneg: -7\nflt: 3.25\nexp: 1e3\n",
        "empty: \ntab_free: ok\n",
        "---\na: 1\n---\nb: 2\n",
        "---\n---\n",
        "--- [1, 2, 3]\n",
        "# leading comment\nkey: value # trailing\n# end\n",
        "%YAML 1.2\n---\ndoc: after directive\n",
        "0x1f: hex key\n0123: octal-ish\n",
        "a: |-\n  x\nb: |+\n  y\n\n",
        ("k: a very long plain scalar value that is going to need folding because it "
         "crosses the eighty column width of the default emitter, yes\n"),
        "key with spaces: value with spaces\n",
        "a: \"tab\\there\"\nb: c\n",
        "scalar root\n",
        "42\n",
        "{}\n",
        "\"\"\n",
        "",
        "# only a comment\n",
        "a: 1 # c\nb: 2\n",
        "arr: [\n  1,\n  2,\n]\n",
    };
    for (const char* doc : docs) {
        SCOPED_TRACE(doc);
        ASSERT_TRUE(routed_matches_tree(doc));
    }
}

/* A root flow document carries the staged FLOW record (the flow-rooted
 * fast path) — not the direct emitter's, not the tree builder's: both
 * decline and the caller materializes the tree (the bytes still are the
 * tree walk's). */
TEST(YTapeEmit, FlowRootedDocumentsDeclineToTheTreeWalk) {
    const char* docs[] = {"[1, 2, 3]\n", "{\"a\": 1}\n"};
    for (const char* doc : docs) {
        SCOPED_TRACE(doc);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument h = yeptris_parse(doc, strlen(doc), &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(h, nullptr);
        yeptris_document* d = (yeptris_document*)h;
        ASSERT_EQ(d->lazy_kind, 1);
        Face y = yaml_face(h);
        ASSERT_FALSE(y.is_null);
        EXPECT_NE(d->dom, nullptr) << "the FLOW record declines to the materializing route";
        EXPECT_EQ(y.bytes, doc);
        yeptris_document_free(h);
    }
}

/* The routes spell the writer's default configuration only: a
 * non-default option set takes the materializing tree walk (and the
 * bytes still match the default tree walk's). */
TEST(YTapeEmit, NonDefaultOptionsTakeTheTreeWalk) {
    const std::string src = kSmallYaml;
    struct Case {
        int canonical;
        int explicit_doc_start;
        int best_indent;
        int best_width;
        int block_fold;
    } cases[] = {
        {0, 1, 2, 0, 1}, {1, 0, 2, 0, 1}, {0, 0, 4, 0, 1}, {0, 0, 2, 40, 1}, {0, 0, 2, 0, 0},
    };
    for (const Case& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument h = yeptris_parse(src.data(), src.size(), &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        yeptris_document* d = (yeptris_document*)h;
        yeptris_emit_options o;
        memset(&o, 0, sizeof(o));
        o.size = sizeof(o);
        o.canonical = c.canonical;
        o.explicit_doc_start = c.explicit_doc_start;
        o.best_indent = c.best_indent;
        o.best_width = c.best_width;
        o.block_fold = c.block_fold;
        size_t nl = 0;
        char* routed = yeptris_serialize_ex(h, &o, &nl);
        EXPECT_NE(d->dom, nullptr) << "a non-default option set materializes";
        /* the same options over a materialized document: same bytes */
        YeptrisDocument m = yeptris_parse(src.data(), src.size(), &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(yep_doc_dom((yeptris_document*)m), nullptr);
        size_t ml = 0;
        char* tree = yeptris_serialize_ex(m, &o, &ml);
        EXPECT_EQ(routed == nullptr, tree == nullptr);
        if (routed != nullptr && tree != nullptr) {
            EXPECT_EQ(nl, ml);
            EXPECT_EQ(memcmp(routed, tree, nl), 0);
        }
        free(routed);
        free(tree);
        yeptris_document_free(h);
        yeptris_document_free(m);
    }
}

/* The default options spelled explicitly (a caller passing the full
 * struct with default values) still ride the direct route. */
TEST(YTapeEmit, ExplicitDefaultOptionsStillRoute) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument h = yeptris_parse(kSmallYaml, strlen(kSmallYaml), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    yeptris_document* d = (yeptris_document*)h;
    yeptris_emit_options o;
    memset(&o, 0, sizeof(o));
    o.size = sizeof(o);
    o.best_indent = 2;
    o.best_width = 80;
    o.block_fold = 1;
    size_t n = 0;
    char* out = yeptris_serialize_ex(h, &o, &n);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(d->dom, nullptr);
    EXPECT_EQ(std::string(out, n).rfind(":config:\n  :database:", 0), 0u);
    free(out);
    yeptris_document_free(h);
}

/* The bounded scalar-facts scan (scan.h) must agree with the SSOT walk
 * over every span length, start alignment and window edge — including
 * the 8-byte SWAR word's own verdicts (its over-reports are the DOM
 * route's facts too). */
TEST(YTapeEmit, ScalarFactsBoundedMatchTheExtern) {
    char buf[96];
    uint32_t seed = 0x9E3779B9u;
    auto rnd = [&seed]() {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return seed;
    };
    static const unsigned char specials[] = {':',  '#',  ' ',  '\t', '\n', '\r', '"',  '\'',
                                             '-',  '.',  '%',  '!',  ']',  '<',  '>',  '@',
                                             '`',  '&',  '*',  '|',  0x00, 0x01, 0x1f, 0x7f,
                                             0x80, 0xc2, 0x85, 0xe2, 0x80, 0xa8, 0xef, 0xbb};
    for (int round = 0; round < 120; round++) {
        for (int i = 0; i < 96; i++) {
            unsigned v = rnd() & 0xFFu;
            if ((rnd() & 3u) == 0u) {
                v = specials[rnd() % sizeof(specials)];
            }
            buf[i] = (char)v;
        }
        for (uint32_t len = 0; len <= 12; len++) {
            for (uint32_t start = 0; start < 16; start++) {
                const char* p = buf + start;
                int want_po = -1;
                int want_nx = yep_scan_scalar_facts(p, len, &want_po);
                for (uint32_t extra = 0; extra <= 8; extra++) {
                    int po = -1;
                    const int nx = yep_scan_scalar_facts_bounded(p, len, p + len + extra, &po);
                    ASSERT_EQ(nx, want_nx)
                        << "no_exotic start=" << start << " len=" << len << " extra=" << extra;
                    ASSERT_EQ(po, want_po)
                        << "plain_ok start=" << start << " len=" << len << " extra=" << extra;
                }
            }
        }
    }
}

#ifndef _WIN32
namespace {
unsigned corpus_diffs = 0;
} // namespace

/* The repo corpus byte gate: every parseable YAML file under
 * psych-pure and yaml-test-suite src routes (or declines) with the
 * tree walk's exact bytes on all three faces, and error fixtures keep
 * their verdict parity. */
TEST(YTapeEmit, CorpusParityWithTheTreeWalk) {
    const char* dirs[] = {TEST_YTAPE_CORPUS_DIR "/psych-pure",
                          TEST_YTAPE_CORPUS_DIR "/yaml-test-suite/src"};
    unsigned tried = 0;
    for (const char* dir : dirs) {
        DIR* dp = opendir(dir);
        if (dp == nullptr) {
            continue; /* corpus not fetched: the other dir still runs */
        }
        struct dirent* de = nullptr;
        while ((de = readdir(dp)) != nullptr) {
            size_t n = strlen(de->d_name);
            if (n < 5 || strcmp(de->d_name + n - 5, ".yaml") != 0) {
                continue;
            }
            std::string path = std::string(dir) + "/" + de->d_name;
            FILE* f = fopen(path.c_str(), "rb");
            if (f == nullptr) {
                continue;
            }
            std::string body;
            char buf[4096];
            size_t got = 0;
            while ((got = fread(buf, 1, sizeof(buf), f)) > 0) {
                body.append(buf, got);
            }
            fclose(f);
            SCOPED_TRACE(path);
            tried++;
            auto r = routed_matches_tree(body);
            if (!r) {
                corpus_diffs++;
                ADD_FAILURE() << path << ": " << r.message();
            }
        }
        closedir(dp);
    }
    EXPECT_GT(tried, 100u) << "the corpus sweep ran";
    EXPECT_EQ(corpus_diffs, 0u);
}
#endif
