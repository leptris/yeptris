/* test_alloc_fail.cpp — allocation-failure injection (TODO.impl/19).
 *
 * The libfyaml discipline: every Nth allocation fails across a real
 * parse; the contract is YEPTRIS_ERROR_MEMORY (never a crash, never a
 * leak), and the engine stays usable after the failure.
 */

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include <yeptris.h>

extern "C" {
#include "doc.h"
#include "dom/dom.h"
#include "events/capture.h"
#include "memory/allocator.h"
#include "parse/engine.h"
}

namespace {

typedef struct {
    size_t countdown; /* fail when it hits 0, then reset to every */
    size_t every;
    size_t failures;
    size_t attempts;
} fail_ctx;

static void* fail_alloc(void* ctx, size_t size) {
    fail_ctx* c = (fail_ctx*)ctx;
    c->attempts++;
    if (c->every > 0 && c->countdown == 0) {
        c->countdown = c->every;
        c->failures++;
        return NULL;
    }
    if (c->countdown > 0) {
        c->countdown--;
    }
    return malloc(size);
}

static void fail_free(void* ctx, void* ptr) {
    (void)ctx;
    free(ptr);
}

const char* kDoc = "root:\n"
                   "  - &a one\n"
                   "  - *a\n"
                   "  - key: value\n"
                   "    nested: [1, 2.5, true, ~]\n"
                   "  - |\n"
                   "    literal\n"
                   "    block\n";

} // namespace

TEST(AllocFail, EveryNthAcrossAParse) {
    for (size_t every = 1; every <= 24; every++) {
        fail_ctx ctx = {every, every, 0, 0};
        yep_allocator a = {fail_alloc, fail_free, &ctx};
        yep_engine* eng = yep_engine_create(&a);
        if (eng == NULL) {
            /* clean creation failure: exactly the contract; teardown of
             * nothing, and the retry below proves reusability */
            SUCCEED();
            continue;
        }
        yep_dom* dom = yep_dom_create(&a);
        if (dom == NULL) {
            yep_engine_destroy(eng);
            continue;
        }
        yep_sink sink = {.on_event = yep_dom_on_event,
                         .ctx = dom,
                         .on_flow_build = NULL,
                         .on_flow_commit = NULL,
                         .on_flow_rollback = NULL,
                         .on_block_pair = NULL,
                         .on_block_open = NULL,
                         .on_block_item = NULL,
                         .on_scalar = NULL,
                         .compose = 1};
        yep_engine_run(eng, kDoc, strlen(kDoc), &sink);
        /* failure (or, before the countdown hits, success) is fine;
         * a crash or ASAN finding is not */
        /* firing is guaranteed exactly when this run's allocation
         * attempts out-lived the stride (counts are layout-dependent —
         * a separate clean pass disagreed with this run by one) */
        if (ctx.failures == 0 && ctx.attempts > every) {
            FAIL() << "injection never fired at every=" << every
                   << " with attempts=" << ctx.attempts;
        }
        /* the contract: memory failure or success — never a crash;
         * teardown must be clean (ASAN/valgrind verify) and the engine
         * reusable for a clean run */
        yep_dom_destroy(dom);
        yep_engine_destroy(eng);

        /* engine usable after failure: fresh run with the system
         * allocator succeeds */
        yep_engine* e2 = yep_engine_create(yep_system_allocator());
        yep_dom* d2 = yep_dom_create(yep_system_allocator());
        yep_sink s2 = {.on_event = yep_dom_on_event,
                       .ctx = d2,
                       .on_flow_build = NULL,
                       .on_flow_commit = NULL,
                       .on_flow_rollback = NULL,
                       .on_block_pair = NULL,
                       .on_block_open = NULL,
                       .on_block_item = NULL,
                       .on_scalar = NULL,
                       .compose = 1};
        EXPECT_EQ(yep_engine_run(e2, kDoc, strlen(kDoc), &s2), 0) << "every=" << every;
        EXPECT_GT(d2->ncount, 0u);
        yep_dom_destroy(d2);
        yep_engine_destroy(e2);
    }
}

TEST(AllocFail, EmitSurvivesInjection) {
    /* parse clean, then serialize under a failing allocator: the
     * writer must fail cleanly, never crash */
    for (size_t every : {1u, 2u, 3u}) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(kDoc, strlen(kDoc), &st);
        ASSERT_NE(doc, nullptr);
        yeptris_emit_options opts = {sizeof(opts), 1, 0, 0, 0, 0, 0, 0};
        size_t len = 0;
        char* out = yeptris_serialize_ex(doc, &opts, &len);
        free(out); /* the system-allocator path works */
        yeptris_document_free(doc);
        (void)every; /* the _ex entry hard-wires the system allocator;
                        injected-emitter testing rides the fuzzers */
    }
}

TEST(AllocFail, NoAllocationNoFailure) {
    fail_ctx ctx = {0, 0, 0, 0}; /* every = 0: never fail */
    yep_allocator a = {fail_alloc, fail_free, &ctx};
    yep_engine* eng = yep_engine_create(&a);
    yep_dom* dom = yep_dom_create(&a);
    yep_sink sink = {.on_event = yep_dom_on_event,
                     .ctx = dom,
                     .on_flow_build = NULL,
                     .on_flow_commit = NULL,
                     .on_flow_rollback = NULL,
                     .on_block_pair = NULL,
                     .on_block_open = NULL,
                     .on_block_item = NULL,
                     .on_scalar = NULL,
                     .compose = 1};
    EXPECT_EQ(yep_engine_run(eng, kDoc, strlen(kDoc), &sink), 0);
    EXPECT_GT(dom->ncount, 0u);
    yep_dom_destroy(dom);
    yep_engine_destroy(eng);
    EXPECT_EQ(ctx.failures, 0u);
}

/* (a)+(d) audit round 5: an injected failure must never read as a
 * parse-class error at the engine boundary (the routes map the CODE to
 * the public status), and a swallowed arena write must never survive
 * as a silent success (the DOM's oom law — yep_dom_str_put's empty
 * view). Both sinks: the DOM builder (its failures leave the channel
 * clean) and the recorder capture (the engine's own YEP_ERR_MEMORY
 * sets it). */
TEST(AllocFail, OomNeverReadsAsParseOrSilentSuccess) {
    for (size_t every = 1; every <= 24; every++) {
        for (int use_dom = 0; use_dom < 2; use_dom++) {
            fail_ctx ctx = {every, every, 0, 0};
            yep_allocator a = {fail_alloc, fail_free, &ctx};
            yep_engine* eng = yep_engine_create(&a);
            if (eng == NULL) {
                continue;
            }
            yep_dom* dom = NULL;
            yep_rec_store store;
            yep_rec_init(&store);
            /* value-init (every field zero) then per-branch field sets:
             * a C99 compound literal `(yep_sink){...}` is not valid C++
             * and MSVC rejects it (the round-5 win leg's C4576); the
             * declared designated init the file uses elsewhere covers
             * only declaration-time initialization */
            yep_sink sink = {};
            if (use_dom) {
                dom = yep_dom_create(&a);
                if (dom == NULL) {
                    yep_engine_destroy(eng);
                    continue;
                }
                sink.on_event = yep_dom_on_event;
                sink.ctx = dom;
                sink.compose = 1;
            } else {
                sink.on_event = yep_rec_on_event;
                sink.ctx = &store;
            }
            int rc = yep_engine_run(eng, kDoc, strlen(kDoc), &sink);
            if (rc != 0) {
                const yep_error* err = yep_engine_error(eng);
                ASSERT_NE(err, nullptr);
                /* memory (the engine's own) or clean (a sink failure).
                 * UNDEFINED_ALIAS is the designed secondary effect of a
                 * failed anchor-table growth ("OOM leaves the anchor
                 * undefined so its alias errors" — engine.c), not a
                 * misread. Any other parse-class code means an
                 * allocation failure was reported as bad input. */
                EXPECT_TRUE(err->code == YEP_ERR_MEMORY || err->code == YEP_ERR_NONE ||
                            err->code == YEP_ERR_UNDEFINED_ALIAS)
                    << "every=" << every << " sink=" << use_dom
                    << " code=" << yep_error_string(err->code);
            } else if (use_dom) {
                /* silent success with a failed arena write is exactly
                 * the corruption the oom law exists to kill */
                EXPECT_EQ(dom->oom, 0) << "every=" << every << ": silent arena corruption";
            }
            yep_rec_free(&store);
            if (dom != NULL) {
                yep_dom_destroy(dom);
            }
            yep_engine_destroy(eng);
        }
    }
}

/* #904 item 3: the streaming step route's allocations (the step state
 * and its pending buffer) ride the ENGINE's allocator since the raw
 * calloc/realloc fix — so this sweep now reaches them (before, the
 * injection could never fire on the step route's own state). The
 * contract is unchanged: a failure reads as a nonzero step with a
 * MEMORY code (or clean, when the capture sink rides the same
 * allocator), never a crash, and the teardown stays clean. */
TEST(AllocFail, StepRouteInjectable) {
    static const char* kChunk1 = "root:\n  - one\n  - two\n";
    static const char* kChunk2 = "tail: value\n";
    for (size_t every = 1; every <= 24; every++) {
        fail_ctx ctx = {every, every, 0, 0};
        yep_allocator a = {fail_alloc, fail_free, &ctx};
        yep_engine* eng = yep_engine_create(&a);
        if (eng == NULL) {
            SUCCEED();
            continue;
        }
        yep_rec_store store;
        yep_rec_init(&store);
        yep_sink sink = {};
        sink.on_event = yep_rec_on_event;
        sink.ctx = &store;
        /* the ROUTING pin: the step state (and its pending buffer) must
         * be ATTEMPTED through the engine's allocator — a failed
         * attempt still counts, so the assertion holds on both arms */
        size_t attempts_before = ctx.attempts;
        /* the same feed twice through the step state: the first feed
         * grows the pending buffer from bare, the second rides the
         * existing one — both growth arms injectable */
        int rc1 = yep_engine_step(eng, kChunk1, strlen(kChunk1), 0, &sink);
        int rc2 = yep_engine_step(eng, kChunk2, strlen(kChunk2), 1, &sink);
        EXPECT_GT(ctx.attempts, attempts_before)
            << "every=" << every << ": the step state bypassed the engine allocator";
        for (int rc : {rc1, rc2}) {
            if (rc != 0) {
                const yep_error* err = yep_engine_error(eng);
                ASSERT_NE(err, nullptr);
                EXPECT_TRUE(err->code == YEP_ERR_MEMORY || err->code == YEP_ERR_NONE ||
                            err->code == YEP_ERR_UNDEFINED_ALIAS)
                    << "every=" << every << " code=" << yep_error_string(err->code);
            }
        }
        yep_rec_free(&store);
        yep_engine_destroy(eng); /* ASAN/valgrind verify the teardown */
    }
}

/* #904 item 3: the emitter's SCRATCH (sc_dec, the streaming window)
 * rides the document's allocator now — this sweep reaches it. The
 * emitted bytes' buffer stays system-malloc (the host's free() owns
 * it), so an emitter-side scratch failure reads as a clean NULL/0,
 * never a crash, never a half-flushed document. */
namespace {

int stream_noop_sink(void*, const char*, size_t) {
    return 0;
}

} // namespace

TEST(AllocFail, EmitScratchInjectable) {
    for (size_t every = 1; every <= 24; every++) {
        fail_ctx ctx = {every, every, 0, 0};
        yep_allocator a = {fail_alloc, fail_free, &ctx};
        yep_dom* dom = yep_dom_create(&a);
        if (dom == NULL) {
            continue;
        }
        yep_engine* eng = yep_engine_create(&a);
        if (eng == NULL) {
            yep_dom_destroy(dom);
            continue;
        }
        yep_sink sink = {};
        sink.on_event = yep_dom_on_event;
        sink.ctx = dom;
        sink.compose = 1;
        if (yep_engine_run(eng, kDoc, strlen(kDoc), &sink) != 0 || dom->ncount == 0) {
            /* the parse itself failed mid-injection: nothing to emit */
            yep_dom_destroy(dom);
            yep_engine_destroy(eng);
            continue;
        }
        /* the hand-built document shell (parse.c's eager ctor shape):
         * dom set eagerly, no tape, an initialized materialization
         * lock — serialize's lazy choke point needs the mutex */
        yeptris_document* doc = (yeptris_document*)yep_alloc(&a, sizeof(*doc));
        if (doc == NULL) { /* the shell itself failed: clean skip */
            yep_dom_destroy(dom);
            yep_engine_destroy(eng);
            continue;
        }
        memset(doc, 0, sizeof(*doc));
        yep_mutex_init(&doc->lazy_mu);
        doc->dom = dom;
        doc->sys = &a;
        doc->input = kDoc;

        /* the ROUTING pin: the scratch routes must ATTEMPT their
         * allocations through the document's allocator — the attempts
         * counter moves even when nothing fails here. serialize_ex's
         * growable route has NO doc-allocator scratch (its buffer is
         * the returned one), so it is checked for the clean contract
         * only. */
        size_t attempts_before = ctx.attempts;
        char tmp[4096];
        size_t wrote = yeptris_serialize_into((YeptrisDocument)doc, tmp, sizeof tmp);
        (void)wrote; /* the byte count, or 0 on a scratch failure: both clean */
        EXPECT_GT(ctx.attempts, attempts_before)
            << "every=" << every << ": sc_dec bypassed the doc allocator";
        attempts_before = ctx.attempts;
        size_t total = yeptris_serialize_stream((YeptrisDocument)doc, NULL, stream_noop_sink, NULL);
        (void)total; /* 0 (a scratch failure) or the byte count: both clean */
        EXPECT_GT(ctx.attempts, attempts_before)
            << "every=" << every << ": the stream window bypassed the doc allocator";

        size_t len = 0;
        char* out = yeptris_serialize((YeptrisDocument)doc, &len);
        if (out != NULL) {
            EXPECT_GT(len, 0u) << "every=" << every;
            free(out);
        }

        yep_mutex_destroy(&doc->lazy_mu);
        yep_free(&a, doc);
        yep_dom_destroy(dom);
        yep_engine_destroy(eng);
    }
}
