// test_stream_memory.cpp — bounded-memory streaming contracts (#2022).
//
// The contract under test: an event/stream walk does not allocate in
// proportion to the document or stream size.
//
//  - YAML event walking: the engine's own memory accounting (a
//    counting allocator injected through yep_engine_create — the
//    engine's allocation indirection) shows the same peak for a
//    document and its 10x twin, while the event count scales 10x.
//  - JSON event walking (the strict pull cursor): the process heap
//    delta around the puller stays a small constant for a document
//    and its 10x twin (the puller borrows the input; it does not copy
//    events or strings).
//  - Chunked recorder feed: a multi-document stream 10x longer leaves
//    the peak heap flat — the recorder holds one document's records,
//    never the stream.
//
// Heap figures use the platform allocator statistics (macOS
// malloc_zone_statistics / glibc mallinfo2); where neither exists the
// heap tests skip and the engine-accounting test still runs.

#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include <yeptris.h>
#include <yeptris/json_events.h>

extern "C" {
#include "common/simd_text.h"
#include "memory/allocator.h"
#include "parse/engine.h"
#include "parse/events.h"
}

#if defined(__SANITIZE_ADDRESS__)
#define YEP_TEST_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define YEP_TEST_ASAN 1
#endif
#endif

#if defined(__APPLE__)
#include <malloc/malloc.h>
#define YEP_TEST_HEAP_STATS 1
#elif defined(__GLIBC__)
#include <malloc.h>
#if defined(__GLIBC_PREREQ) && __GLIBC_PREREQ(2, 33)
#define YEP_TEST_HEAP_STATS 1
#endif
#endif

#if defined(YEP_TEST_ASAN)
/* the sanitizer's allocator/quarantine is not the platform allocator:
 * its heap statistics measure instrumentation, not the engine */
#undef YEP_TEST_HEAP_STATS
#endif

namespace {

/* ---- the counting allocator (engine memory accounting) ---------------- */

struct AllocCount {
    size_t allocs;
    size_t bytes; /* cumulative churn */
    size_t live;  /* outstanding now */
    size_t peak;  /* high-water of live */
};

static void* count_alloc(void* ctx, size_t size) {
    AllocCount* c = (AllocCount*)ctx;
    c->allocs++;
    c->bytes += size;
    c->live += size;
    if (c->live > c->peak) {
        c->peak = c->live;
    }
    size_t* p = (size_t*)malloc(size + sizeof(size_t));
    if (p != NULL) {
        *p = size;
    }
    return p != NULL ? (void*)(p + 1) : NULL;
}

static void count_free(void* ctx, void* ptr) {
    AllocCount* c = (AllocCount*)ctx;
    if (ptr != NULL) {
        size_t* p = (size_t*)ptr - 1;
        c->live -= *p;
        free(p);
    }
}

/* ---- generated documents ---------------------------------------------- */

/* A block YAML sequence of `rows` mappings (plain scalars only: the
 * borrowed-scalar shape — no finish-pool decode copies). */
static std::string yaml_rows(size_t rows) {
    std::string s;
    s.reserve(rows * 28 + 16);
    for (size_t i = 0; i < rows; i++) {
        s += "- id: ";
        s += std::to_string(i);
        s += "\n  name: item-";
        s += std::to_string(i);
        s += "\n";
    }
    return s;
}

#ifdef YEP_TEST_HEAP_STATS
/* A strict-JSON array of `rows` objects, unescaped ASCII strings. */
static std::string json_rows(size_t rows) {
    std::string s;
    s.reserve(rows * 32 + 16);
    s += "[";
    for (size_t i = 0; i < rows; i++) {
        if (i != 0) {
            s += ",";
        }
        s += "{\"id\":";
        s += std::to_string(i);
        s += ",\"name\":\"item-";
        s += std::to_string(i);
        s += "\"}";
    }
    s += "]";
    return s;
}
#endif

/* A multi-document YAML stream: `docs` documents, each a mapping with
 * `rows` entries (plain scalars). */
#ifdef YEP_TEST_HEAP_STATS
static std::string yaml_doc_body(size_t doc, size_t rows) {
    std::string s;
    s.reserve(rows * 24 + 16);
    s += "doc: ";
    s += std::to_string(doc);
    s += "\n";
    for (size_t i = 0; i < rows; i++) {
        s += "k";
        s += std::to_string(i);
        s += ": v";
        s += std::to_string(i);
        s += "\n";
    }
    return s;
}
#endif

/* ---- YAML event walk: engine memory accounting ------------------------ */

static int count_event(void* ctx, const yep_event* ev) {
    (void)ev;
    (*(size_t*)ctx)++;
    return 0;
}

struct YamlWalk {
    size_t events = 0;
    size_t peak = 0;
    size_t allocs = 0;
    int rc = -1;
};

static YamlWalk yaml_event_walk(const std::string& doc) {
    AllocCount c = {0, 0, 0, 0};
    yep_allocator a = {count_alloc, count_free, &c};
    YamlWalk w;
    yep_engine* eng = yep_engine_create(&a);
    if (eng == NULL) {
        return w;
    }
    yep_sink sink;
    memset(&sink, 0, sizeof(sink));
    sink.on_event = count_event;
    sink.ctx = &w.events;
    yep_text_stats pst;
    yep_text_active()->scan_stats(doc.data(), doc.size(), &pst);
    yep_engine_prepare(eng, &pst);
    w.rc = yep_engine_run(eng, doc.data(), doc.size(), &sink);
    w.peak = c.peak;
    w.allocs = c.allocs;
    yep_engine_destroy(eng);
    return w;
}

/* ---- process heap accounting ------------------------------------------ */

#ifdef YEP_TEST_HEAP_STATS
static size_t heap_live() {
#if defined(__APPLE__)
    malloc_statistics_t st;
    malloc_zone_statistics(malloc_default_zone(), &st);
    return st.size_in_use;
#else
    struct mallinfo2 mi = mallinfo2();
    return (size_t)mi.uordblks;
#endif
}
#endif

#ifdef YEP_TEST_HEAP_STATS
struct PullMeasure {
    size_t create_delta = 0;
    size_t peak_delta = 0;
    size_t events = 0;
    bool ok = false;
};

static PullMeasure measure_json_pull(const std::string& doc) {
    PullMeasure m;
    size_t base = heap_live(); /* the input buffer exists already */
    YeptrisJsonPullParser p = yeptris_json_pull_new(doc.data(), doc.size());
    if (p == NULL) {
        return m;
    }
    if (yeptris_json_pull_status(p, NULL, NULL) != YEPTRIS_OK) {
        yeptris_json_pull_free(p);
        return m;
    }
    m.ok = true;
    size_t after_create = heap_live();
    m.create_delta = after_create > base ? after_create - base : 0;
    size_t peak = after_create;
    const YeptrisEvent* ev;
    while ((ev = yeptris_json_pull_next(p)) != NULL) {
        (void)ev;
        m.events++;
        if ((m.events & 0xFF) == 0) {
            size_t h = heap_live();
            if (h > peak) {
                peak = h;
            }
        }
    }
    size_t end = heap_live();
    if (end > peak) {
        peak = end;
    }
    m.peak_delta = peak > base ? peak - base : 0;
    yeptris_json_pull_free(p);
    return m;
}

struct RecorderMeasure {
    size_t peak_delta = 0;
    size_t events = 0;
    size_t bytes_fed = 0;
    bool ok = false;
};

/* Feeds `docs` small documents in ~8 KiB chunks, generating each chunk
 * on the fly into one reused buffer (the stream never lives in memory);
 * samples the heap after every feed. */
static RecorderMeasure measure_recorder_stream(size_t docs, size_t rows) {
    RecorderMeasure m;
    std::string chunk;
    chunk.reserve(16384);
    size_t base = heap_live();
    YeptrisRecorder rec = yeptris_recorder_new();
    if (rec == NULL) {
        return m;
    }
    m.ok = true;
    size_t events = 0;
    size_t fed = 0;
    size_t peak = base;
    for (size_t d = 0; d < docs; d++) {
        chunk += yaml_doc_body(d, rows);
        if (d + 1 < docs) {
            chunk += "---\n";
        }
        int last = (d + 1 == docs);
        if (chunk.size() < 8192 && !last) {
            continue;
        }
        YeptrisStatus st = yeptris_recorder_feed(rec, chunk.data(), chunk.size(), last);
        if (st != YEPTRIS_OK) {
            m.ok = false;
            break;
        }
        fed += chunk.size();
        chunk.clear(); /* capacity retained: the generator never grows */
        size_t n = 0;
        yeptris_recorder_records(rec, &n);
        events += n;
        size_t h = heap_live();
        if (h > peak) {
            peak = h;
        }
    }
    m.events = events;
    m.bytes_fed = fed;
    m.peak_delta = peak > base ? peak - base : 0;
    yeptris_recorder_free(rec);
    return m;
}
#endif

} // namespace

/* ---- tests ------------------------------------------------------------ */

TEST(StreamMemory, YamlEventWalkPeakIsFlatAcrossDocumentSize) {
    /* the engine's memory accounting: a 10x document walks with the
     * same peak engine bytes — the walk streams events to the sink
     * and keeps no per-event or per-node storage */
    const size_t rows_small = 2000;
    const size_t rows_large = rows_small * 10;
    std::string small = yaml_rows(rows_small);
    std::string large = yaml_rows(rows_large);
    ASSERT_GT(large.size(), small.size() * 9u);

    /* warm-up: settle one engine create/run so the first-run libc
     * allocations (if any) do not skew the measured peak */
    (void)yaml_event_walk("a: 1\n");

    YamlWalk w1 = yaml_event_walk(small);
    YamlWalk w10 = yaml_event_walk(large);
    ASSERT_EQ(w1.rc, 0);
    ASSERT_EQ(w10.rc, 0);
    ASSERT_GT(w1.events, 0u);
    EXPECT_GE(w10.events, w1.events * 9u);
    EXPECT_LE(w10.events, w1.events * 11u);

    /* the peak engine allocation is the same for both sizes — a fixed
     * engine working set, nowhere near the 10x document growth */
    EXPECT_EQ(w10.peak, w1.peak) << "engine peak bytes must not scale with the document";
    EXPECT_LE(w10.peak, 512 * 1024) << "the engine working set is a fixed constant";
    EXPECT_LT(w10.peak, large.size()) << "peak engine bytes stay below the input size";
    EXPECT_EQ(w10.allocs, w1.allocs) << "the allocation count is the same walk shape";
}

TEST(StreamMemory, JsonPullHeapIsFlatAcrossDocumentSize) {
#if defined(YEP_TEST_ASAN)
    GTEST_SKIP() << "ASan's allocator quarantine perturbs heap statistics";
#elif !defined(YEP_TEST_HEAP_STATS)
    GTEST_SKIP() << "no platform allocator statistics on this platform";
#else
    const size_t rows_small = 2000;
    const size_t rows_large = rows_small * 10;
    std::string small = json_rows(rows_small);
    std::string large = json_rows(rows_large);
    ASSERT_GT(large.size(), small.size() * 9u);
    /* the input buffers exist before each measurement: the heap delta
     * isolates the puller's own allocations */
    (void)measure_json_pull("[]"); /* warm-up */

    PullMeasure m1 = measure_json_pull(small);
    PullMeasure m10 = measure_json_pull(large);
    ASSERT_TRUE(m1.ok);
    ASSERT_TRUE(m10.ok);
    EXPECT_GE(m10.events, m1.events * 9u);
    EXPECT_LE(m10.events, m1.events * 11u);

    /* the puller is a fixed-size cursor over the borrowed buffer:
     * creating it and draining every event allocates a small constant
     * on both documents (tolerance for the allocator's bookkeeping) */
    const size_t kConst = 64 * 1024;
    EXPECT_LE(m1.create_delta, kConst);
    EXPECT_LE(m10.create_delta, kConst);
    EXPECT_LE(m10.peak_delta, kConst);
    EXPECT_LE(m10.peak_delta, m1.peak_delta + 4096)
        << "the puller's peak heap must not grow with the document";
    EXPECT_LT(m10.peak_delta, large.size() / 10);
#endif
}

TEST(StreamMemory, ChunkedRecorderStreamPeakIsFlatAcrossStreamSize) {
#if defined(YEP_TEST_ASAN)
    GTEST_SKIP() << "ASan's allocator quarantine perturbs heap statistics";
#elif !defined(YEP_TEST_HEAP_STATS)
    GTEST_SKIP() << "no platform allocator statistics on this platform";
#else
    /* each document is ~200 rows (~2.0 KiB); the stream holds 100 and
     * then 1000 documents (10x): the recorder's peak stays the one
     * document's records — it never accumulates the stream */
    const size_t rows = 200;
    const size_t docs_small = 100;
    const size_t docs_large = docs_small * 10;
    (void)measure_recorder_stream(2, 2); /* warm-up */

    RecorderMeasure m1 = measure_recorder_stream(docs_small, rows);
    RecorderMeasure m10 = measure_recorder_stream(docs_large, rows);
    ASSERT_TRUE(m1.ok);
    ASSERT_TRUE(m10.ok);
    EXPECT_GT(m1.bytes_fed, 100u * 1024u);
    EXPECT_GT(m10.bytes_fed, m1.bytes_fed * 9u);
    EXPECT_GE(m10.events, m1.events * 9u);
    EXPECT_LE(m10.events, m1.events * 11u);

    /* flat: the 10x stream adds no proportional peak (the engine struct
     * plus one document's records is the whole working set; the slack
     * absorbs allocator/tool instrumentation per-allocation overhead) */
    EXPECT_LE(m10.peak_delta, m1.peak_delta * 3 + 64 * 1024)
        << "the chunked recorder's peak must not scale with stream length";
    EXPECT_LT(m10.peak_delta, m10.bytes_fed / 4) << "the peak stays far below the stream size";
#endif
}
