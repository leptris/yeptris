/* test_batch.cpp — the batch load API (TODO.ffi-batch).
 *
 * Gates: per-item error isolation (one poison input must not abort the
 * batch), N > worker-count scaling, the one-document-per-thread pin
 * (slot-disjoint content identity + TSAN over the same paths), the
 * size-versioned options law (offsetof gates, never sizeof(*opts)),
 * ownership (batch_free + individual frees mix), and the empty-stream
 * / JSON / compat-schema item semantics.
 */

#include <gtest/gtest.h>

#include <cstddef>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <yeptris.h>

namespace {

/* offsetof with no <stddef.h> conflict in C++: the standard macro. */
using std::size_t;

const char* kDoc = "name: yeptris\n"
                   "n: 42\n";

const char* kPoison = "{ unclosed\n";

/* A per-item content marker: item i's document says "item <i>" so a
 * document landing in the wrong slot (or a shared/contaminated tree)
 * fails the check. */
std::string item_doc(int i) {
    return "item: " + std::to_string(i) + "\nseq: [a, b]\n";
}

} // namespace

TEST(Batch, AllValid) {
    const size_t N = 16;
    std::vector<const char*> bufs(N, kDoc);
    std::vector<size_t> lens(N, strlen(kDoc));
    std::vector<YeptrisBatchResult> results(N);
    EXPECT_EQ(yeptris_parse_batch(bufs.data(), lens.data(), N, NULL, results.data()), YEPTRIS_OK);
    for (size_t i = 0; i < N; i++) {
        EXPECT_EQ(results[i].status, YEPTRIS_OK);
        ASSERT_NE(results[i].document, nullptr);
        EXPECT_EQ(yeptris_document_count(results[i].document), 1u);
    }
    yeptris_batch_free(results.data(), N);
    /* idempotent */
    yeptris_batch_free(results.data(), N);
}

TEST(Batch, MixedValidInvalidIsolation) {
    /* one poison input must NOT abort the batch: its neighbors carry
     * clean documents, the poison carries its code */
    const size_t N = 9;
    std::vector<const char*> bufs;
    std::vector<size_t> lens;
    bufs.reserve(N);
    for (size_t i = 0; i < N; i++) {
        const char* p = (i % 3 == 1) ? kPoison : kDoc;
        bufs.push_back(p);
        lens.push_back(strlen(p));
    }
    std::vector<YeptrisBatchResult> results(N);
    EXPECT_EQ(yeptris_parse_batch(bufs.data(), lens.data(), N, NULL, results.data()), YEPTRIS_OK);
    for (size_t i = 0; i < N; i++) {
        if (i % 3 == 1) {
            EXPECT_EQ(results[i].status, YEPTRIS_ERROR_PARSE);
            EXPECT_EQ(results[i].document, nullptr);
        } else {
            EXPECT_EQ(results[i].status, YEPTRIS_OK);
            EXPECT_NE(results[i].document, nullptr);
        }
    }
    yeptris_batch_free(results.data(), N);
}

TEST(Batch, SlotIdentityPin) {
    /* the one-document-per-thread pin, behavioral: N items (N well past
     * any worker count), each carrying a distinct marker — a document
     * landing in the wrong slot or shared across workers fails here.
     * TSAN runs this same shape for the race gate. */
    const int N = 512;
    std::vector<std::string> docs;
    std::vector<const char*> bufs;
    std::vector<size_t> lens;
    docs.reserve((size_t)N); /* stable c_str(): reserve BEFORE taking pointers */
    bufs.reserve((size_t)N);
    lens.reserve((size_t)N);
    for (int i = 0; i < N; i++) {
        docs.push_back(item_doc(i));
        bufs.push_back(docs.back().c_str());
        lens.push_back(docs.back().size());
    }
    std::vector<YeptrisBatchResult> results((size_t)N);
    EXPECT_EQ(yeptris_parse_batch(bufs.data(), lens.data(), (size_t)N, NULL, results.data()),
              YEPTRIS_OK);
    for (int i = 0; i < N; i++) {
        ASSERT_NE(results[(size_t)i].document, nullptr);
        YeptrisNode root = yeptris_document_root(results[(size_t)i].document, 0);
        ASSERT_NE(root, nullptr);
        YeptrisNode item = yeptris_node_map_get(root, "item", 4);
        ASSERT_NE(item, nullptr);
        size_t len = 0;
        const char* v = yeptris_node_value(item, &len);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(std::to_string(i), std::string(v, len)) << "slot " << i << " contaminated";
        yeptris_document_free(results[(size_t)i].document);
    }
}

TEST(Batch, MoreItemsThanWorkers) {
    /* scaling: threads = 2, items far past the worker count — the
     * stride covers every index exactly once */
    const size_t N = 257;
    std::vector<std::string> docs;
    std::vector<const char*> bufs;
    std::vector<size_t> lens;
    docs.reserve(N); /* stable c_str(): reserve BEFORE taking pointers */
    bufs.reserve(N);
    lens.reserve(N);
    for (size_t i = 0; i < N; i++) {
        docs.push_back(item_doc((int)i));
        bufs.push_back(docs.back().c_str());
        lens.push_back(docs.back().size());
    }
    yeptris_batch_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.threads = 2;
    std::vector<YeptrisBatchResult> results(N);
    EXPECT_EQ(yeptris_parse_batch(bufs.data(), lens.data(), N, &opts, results.data()), YEPTRIS_OK);
    size_t ok = 0;
    for (size_t i = 0; i < N; i++) {
        EXPECT_EQ(results[i].status, YEPTRIS_OK) << "slot " << i;
        if (results[i].document != NULL) {
            ok++;
        }
    }
    EXPECT_EQ(ok, N);
    yeptris_batch_free(results.data(), N);
}

TEST(Batch, ThreadsClampedToItems) {
    /* threads = 4096 over 3 items: workers clamp to n, every item
     * still lands exactly once */
    const size_t N = 3;
    std::vector<const char*> bufs(N, kDoc);
    std::vector<size_t> lens(N, strlen(kDoc));
    yeptris_batch_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.threads = 4096;
    std::vector<YeptrisBatchResult> results(N);
    EXPECT_EQ(yeptris_parse_batch(bufs.data(), lens.data(), N, &opts, results.data()), YEPTRIS_OK);
    for (size_t i = 0; i < N; i++) {
        EXPECT_EQ(results[i].status, YEPTRIS_OK);
        EXPECT_NE(results[i].document, nullptr);
    }
    yeptris_batch_free(results.data(), N);
}

TEST(Batch, ArgErrors) {
    const char* b = kDoc;
    size_t l = strlen(kDoc);
    YeptrisBatchResult r;
    /* NULL arrays with n > 0: ARG, results untouched */
    memset(&r, 0xAB, sizeof(r));
    EXPECT_EQ(yeptris_parse_batch(NULL, &l, 1, NULL, &r), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_parse_batch(&b, NULL, 1, NULL, &r), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_parse_batch(&b, &l, 1, NULL, NULL), YEPTRIS_ERROR_ARG);
    /* n == 0: OK, nothing required */
    EXPECT_EQ(yeptris_parse_batch(NULL, NULL, 0, NULL, NULL), YEPTRIS_OK);
    /* batch_free tolerates NULL/0 */
    yeptris_batch_free(NULL, 4);
    yeptris_batch_free(&r, 0);
}

TEST(Batch, EmptyStreamItem) {
    /* the single-parse contract: an empty stream parses to a NULL
     * document with YEPTRIS_OK */
    std::vector<const char*> bufs = {kDoc, "", kDoc};
    std::vector<size_t> lens = {strlen(kDoc), 0, strlen(kDoc)};
    std::vector<YeptrisBatchResult> results(3);
    EXPECT_EQ(yeptris_parse_batch(bufs.data(), lens.data(), 3, NULL, results.data()), YEPTRIS_OK);
    EXPECT_NE(results[0].document, nullptr);
    EXPECT_EQ(results[1].status, YEPTRIS_OK);
    EXPECT_EQ(results[1].document, nullptr);
    EXPECT_NE(results[2].document, nullptr);
    yeptris_batch_free(results.data(), 3);
}

TEST(Batch, MixedOwnershipFrees) {
    /* individual document_free and batch_free mix safely */
    std::vector<const char*> bufs = {kDoc, kDoc, kDoc, kDoc};
    std::vector<size_t> lens(4, strlen(kDoc));
    std::vector<YeptrisBatchResult> results(4);
    EXPECT_EQ(yeptris_parse_batch(bufs.data(), lens.data(), 4, NULL, results.data()), YEPTRIS_OK);
    yeptris_document_free(results[1].document);
    results[1].document = NULL;
    yeptris_batch_free(results.data(), 4); /* skips the freed slot */
    yeptris_batch_free(results.data(), 4); /* no double free */
    SUCCEED();
}

TEST(Batch, OptionsVersionedReads) {
    /* the #924 law: each field gates on its own offsetof, never
     * sizeof(*opts) — a caller with an OLD SHORT struct gets the
     * defaults for the fields it cannot carry, and the size field
     * pins FIRST. */
    static_assert(offsetof(yeptris_batch_options, size) == 0, "size must be the first field");
    /* size == offsetof(threads): the struct predates the threads
     * field — must be honored (parse defaults) without reading
     * garbage past the caller's real allocation */
    {
        struct OldBatchOptions {
            uint32_t size;
            const YeptrisParseOptions* parse;
        } old_opts;
        static_assert(sizeof(OldBatchOptions) == offsetof(yeptris_batch_options, threads),
                      "the old shape must stop exactly at the threads field");
        old_opts.size = (uint32_t)sizeof(OldBatchOptions);
        old_opts.parse = NULL;
        const char* b = kDoc;
        size_t l = strlen(kDoc);
        YeptrisBatchResult r;
        EXPECT_EQ(yeptris_parse_batch(&b, &l, 1, (const yeptris_batch_options*)&old_opts, &r),
                  YEPTRIS_OK);
        EXPECT_NE(r.document, nullptr);
        yeptris_document_free(r.document);
    }
    /* size == sizeof(uint32_t): nothing past the size field — pure
     * defaults */
    {
        yeptris_batch_options opts;
        memset(&opts, 0, sizeof(opts));
        opts.size = (uint32_t)sizeof(uint32_t);
        const char* b = kDoc;
        size_t l = strlen(kDoc);
        YeptrisBatchResult r;
        EXPECT_EQ(yeptris_parse_batch(&b, &l, 1, &opts, &r), YEPTRIS_OK);
        EXPECT_NE(r.document, nullptr);
        yeptris_document_free(r.document);
    }
}

TEST(Batch, ParseOptionsCarried) {
    /* the item-level dialect switch rides opts->parse: the compat
     * schema resolves `y` as bool; core leaves it a string */
    const char* b = "y\n";
    size_t l = 2;
    YeptrisParseOptions p;
    memset(&p, 0, sizeof(p));
    p.schema = YEPTRIS_SCHEMA_11_COMPAT;
    yeptris_batch_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.parse = &p;
    opts.threads = 4; /* force the worker path: the option must survive
                       * the thread hop */
    std::vector<YeptrisBatchResult> results(8);
    std::vector<const char*> bufs(8, b);
    std::vector<size_t> lens(8, l);
    EXPECT_EQ(yeptris_parse_batch(bufs.data(), lens.data(), 8, &opts, results.data()), YEPTRIS_OK);
    for (size_t i = 0; i < 8; i++) {
        ASSERT_NE(results[i].document, nullptr);
        YeptrisNode root = yeptris_document_root(results[i].document, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(yeptris_node_tag_id(root), YEPTRIS_TAG_BOOL) << "slot " << i;
    }
    yeptris_batch_free(results.data(), 8);
    /* the same input under the core default: a plain string */
    std::vector<YeptrisBatchResult> core(8);
    EXPECT_EQ(yeptris_parse_batch(bufs.data(), lens.data(), 8, NULL, core.data()), YEPTRIS_OK);
    for (size_t i = 0; i < 8; i++) {
        ASSERT_NE(core[i].document, nullptr);
        YeptrisNode root = yeptris_document_root(core[i].document, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(yeptris_node_tag_id(root), YEPTRIS_TAG_STR);
    }
    yeptris_batch_free(core.data(), 8);
}

TEST(Batch, JsonItems) {
    /* the open question resolves to one entry: schema 12_JSON routes
     * items through the strict-JSON reader */
    const char* j = "{\"a\": [1, 2, 3]}";
    size_t jl = strlen(j);
    YeptrisParseOptions p;
    memset(&p, 0, sizeof(p));
    p.schema = YEPTRIS_SCHEMA_12_JSON;
    yeptris_batch_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.parse = &p;
    std::vector<const char*> bufs = {j, j, j, j};
    std::vector<size_t> lens(4, jl);
    std::vector<YeptrisBatchResult> results(4);
    EXPECT_EQ(yeptris_parse_batch(bufs.data(), lens.data(), 4, &opts, results.data()), YEPTRIS_OK);
    for (size_t i = 0; i < 4; i++) {
        ASSERT_NE(results[i].document, nullptr);
        YeptrisNode root = yeptris_document_root(results[i].document, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
        YeptrisNode a = yeptris_node_map_get(root, "a", 1);
        ASSERT_NE(a, nullptr);
        EXPECT_EQ(yeptris_node_seq_count(a), 3u);
    }
    yeptris_batch_free(results.data(), 4);
}

TEST(Batch, ConcurrentBatchCalls) {
    /* concurrent batch calls are safe (the API-level claim): each call
     * fans out its own worker set over its own arrays */
    std::vector<std::thread> ts;
    std::vector<int> oks(4, 0);
    for (int t = 0; t < 4; t++) {
        ts.emplace_back([&oks, t] {
            const size_t N = 64;
            std::vector<std::string> docs;
            std::vector<const char*> bufs;
            std::vector<size_t> lens;
            docs.reserve(N); /* stable c_str(): reserve BEFORE taking pointers */
            bufs.reserve(N);
            lens.reserve(N);
            for (size_t i = 0; i < N; i++) {
                docs.push_back(item_doc(t * 1000 + (int)i));
                bufs.push_back(docs.back().c_str());
                lens.push_back(docs.back().size());
            }
            std::vector<YeptrisBatchResult> results(N);
            if (yeptris_parse_batch(bufs.data(), lens.data(), N, NULL, results.data()) ==
                YEPTRIS_OK) {
                int good = 0;
                for (size_t i = 0; i < N; i++) {
                    if (results[i].document != NULL) {
                        good++;
                    }
                }
                if (good == (int)N) {
                    oks[t] = 1;
                }
            }
            yeptris_batch_free(results.data(), N);
        });
    }
    for (auto& th : ts) {
        th.join();
    }
    for (int t = 0; t < 4; t++) {
        EXPECT_EQ(oks[t], 1) << "batch call " << t << " incomplete";
    }
}

TEST(Batch, DeepNestingOnWorkerStacks) {
    /* the depth guard must FIRE on worker threads, not overflow their
     * stacks: ASan frames are ~8 KB/level and pthread's default stack
     * (512 KB on macOS) dies around level 60 — worker stacks are sized
     * to the repo's documented 32 MB ASan floor (the nightly's
     * ulimit -s 32768 law). A 900-level input stays UNDER the 1000
     * default guard: it must parse cleanly on a worker; a 2000-level
     * input must return DEPTH — never crash. (Found by the CI macOS
     * ASan lane's fuzz-batch-regression stack-overflow.) */
    /* 900 open + close pairs (well-formed flow, UNDER the 1000-level
     * guard: must PARSE on a worker whose ASan frames need ~8 KB/level)
     * and 2000 opens (over the guard: the DEPTH verdict, never a
     * crash). Found by the CI macOS ASan lane's fuzz-batch-regression
     * stack-overflow. */
    std::string deep(900, '[');
    deep += "1";
    deep.append(900, ']');
    std::string deeper(2000, '[');
    const char* bufs[2] = {deep.c_str(), deeper.c_str()};
    size_t lens[2] = {deep.size(), deeper.size()};
    yeptris_batch_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.threads = 2; /* force the worker path */
    YeptrisBatchResult results[2];
    EXPECT_EQ(yeptris_parse_batch(bufs, lens, 2, &opts, results), YEPTRIS_OK);
    /* 900 levels: parsed (under the 1000-level guard) */
    EXPECT_EQ(results[0].status, YEPTRIS_OK);
    ASSERT_NE(results[0].document, nullptr);
    /* 2000 levels: the DEPTH guard's verdict, not a crash */
    EXPECT_EQ(results[1].status, YEPTRIS_ERROR_DEPTH);
    EXPECT_EQ(results[1].document, nullptr);
    yeptris_batch_free(results, 2);
}
