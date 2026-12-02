// bench_batch.cpp — the batch API's throughput measure (TODO.ffi-batch).
//
// The board's gate, measured on this machine (min-of-runs):
//   1. 10k x ~2KB YAML items: N single parses (one parse+free call per
//      item) vs one yeptris_parse_batch call — target >= 2x.
//   2. Single-document: yeptris_parse_ex vs batch with n=1 (workers
//      clamp to 1, so this is the same calling-thread path) — must
//      stay within +-2%.
//
// Deterministic corpus (seeded LCG), same-process lanes. Output: JSON
// + Markdown lines for the perf ledger.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <yeptris.h>

namespace {

typedef std::chrono::steady_clock clk;

/* Seeded LCG: the same corpus every run. */
static uint32_t lcg(uint32_t* s) {
    *s = (*s) * 1103515245u + 12345u;
    return (*s) >> 8;
}

/* A ~2KB block-mapping document with varied scalar shapes. */
static std::string make_doc(uint32_t seed, size_t target) {
    std::string d;
    d.reserve(target + 128);
    uint32_t s = seed ? seed : 1;
    int i = 0;
    while (d.size() < target) {
        char kbuf[32];
        snprintf(kbuf, sizeof(kbuf), "key%08d", i++);
        d += kbuf;
        d += ": ";
        switch (lcg(&s) % 4) {
        case 0:
            d += std::to_string((int)(lcg(&s) % 100000));
            break;
        case 1: {
            char f[32];
            snprintf(f, sizeof(f), "%.6f", (lcg(&s) % 1000000) / 1000.0);
            d += f;
            break;
        }
        case 2:
            for (int k = 0; k < 6; k++) {
                d += (char)('a' + (lcg(&s) % 26));
            }
            break;
        default:
            d += "[1, 2, 3, ";
            d += std::to_string((int)(lcg(&s) % 50));
            d += "]";
            break;
        }
        d += '\n';
    }
    return d;
}

struct LaneResult {
    double ms;
    double mbps;
};

/* One timed round of a lane (single measurement, no min). */
template <typename F> static double round_ms(F&& f) {
    clk::time_point t0 = clk::now();
    f();
    clk::time_point t1 = clk::now();
    return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

/* A lane = min over its rounds; lanes INTERLEAVE round-by-round so
 * cache/branch warm-up drift cancels (a cold-first lane cannot lose to
 * a warm-second lane by order alone — the parity gate's ±2% needs
 * this). */
struct Lane {
    const char* name;
    size_t bytes;
    LaneResult best;
    void round(double ms) {
        if (ms < best.ms) {
            best.ms = ms;
            best.mbps = ((double)bytes / (1024.0 * 1024.0)) / (ms / 1000.0);
        }
    }
};

} // namespace

int main() {
    const size_t N = 10000;
    const size_t DOC_BYTES = 2048;
    const int RUNS = 5;
    uint32_t seed = 42;

    std::vector<std::string> docs;
    docs.reserve(N);
    size_t total_bytes = 0;
    for (size_t i = 0; i < N; i++) {
        docs.push_back(make_doc(seed + (uint32_t)i, DOC_BYTES));
        total_bytes += docs[i].size();
    }
    std::vector<const char*> bufs(N);
    std::vector<size_t> lens(N);
    for (size_t i = 0; i < N; i++) {
        bufs[i] = docs[i].data();
        lens[i] = docs[i].size();
    }

    yeptris_batch_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);

    /* Lane bodies. */
    auto per_call_body = [&] {
        for (size_t i = 0; i < N; i++) {
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument d = yeptris_parse_ex(bufs[i], lens[i], NULL, &st);
            yeptris_document_free(d);
        }
    };
    auto batch_body = [&] {
        std::vector<YeptrisBatchResult> results(N);
        yeptris_parse_batch(bufs.data(), lens.data(), N, NULL, results.data());
        yeptris_batch_free(results.data(), N);
    };
    /* Single-document parity: batch with n=1 clamps workers to 1 — the
     * same calling-thread path as the plain parse. 100k reps per round:
     * a round must sit FAR above the scheduler/frequency noise floor
     * (at 2k reps a single efficiency-core migration moved the min by
     * >10%; at 100k the floor is stable). */
    const int REPS = 100000;
    auto single_body = [&] {
        for (int r = 0; r < REPS; r++) {
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument d = yeptris_parse_ex(bufs[0], lens[0], NULL, &st);
            yeptris_document_free(d);
        }
    };
    auto single_batch_body = [&] {
        for (int r = 0; r < REPS; r++) {
            YeptrisBatchResult res;
            yeptris_parse_batch(&bufs[0], &lens[0], 1, &opts, &res);
            yeptris_batch_free(&res, 1);
        }
    };

    Lane per_call = {"per-call (10k x parse_ex+free)", total_bytes, {1e300, 0.0}};
    Lane batched = {"batch (one call, 10k items)", total_bytes, {1e300, 0.0}};
    Lane single = {"single-doc (100k reps)", DOC_BYTES * (size_t)REPS, {1e300, 0.0}};
    Lane single_batch = {
        "single-doc batch n=1 (100k reps)", DOC_BYTES * (size_t)REPS, {1e300, 0.0}};

    /* One untimed warm-up round per body, then interleaved rounds. */
    per_call_body();
    batch_body();
    single_body();
    single_batch_body();
    for (int r = 0; r < RUNS; r++) {
        per_call.round(round_ms(per_call_body));
        batched.round(round_ms(batch_body));
        single.round(round_ms(single_body));
        single_batch.round(round_ms(single_batch_body));
    }

    double speedup = per_call.best.ms > 0 ? per_call.best.ms / batched.best.ms : 0.0;
    double single_delta_pct =
        single.best.ms > 0 ? (single_batch.best.ms / single.best.ms - 1.0) * 100.0 : 0.0;

    printf("{\n");
    printf("  \"items\": %zu,\n", N);
    printf("  \"doc_bytes\": %zu,\n", DOC_BYTES);
    printf("  \"total_mb\": %.2f,\n", (double)total_bytes / (1024.0 * 1024.0));
    printf("  \"per_call_ms\": %.3f,\n", per_call.best.ms);
    printf("  \"per_call_mbps\": %.1f,\n", per_call.best.mbps);
    printf("  \"batch_ms\": %.3f,\n", batched.best.ms);
    printf("  \"batch_mbps\": %.1f,\n", batched.best.mbps);
    printf("  \"speedup\": %.2f,\n", speedup);
    printf("  \"single_ms\": %.4f,\n", single.best.ms);
    printf("  \"single_batch_ms\": %.4f,\n", single_batch.best.ms);
    printf("  \"single_delta_pct\": %.2f\n", single_delta_pct);
    printf("}\n");

    printf("\n| lane | ms (min of %d, interleaved) | MB/s |\n|---|---|---|\n", RUNS);
    printf("| %s | %.3f | %.1f |\n", per_call.name, per_call.best.ms, per_call.best.mbps);
    printf("| %s | %.3f | %.1f |\n", batched.name, batched.best.ms, batched.best.mbps);
    printf("| single-doc parity | %.4f vs %.4f (%.2f%%) | |\n", single.best.ms,
           single_batch.best.ms, single_delta_pct);
    printf("\ngate: speedup >= 2.0? %s ; single within +-2%%? %s\n",
           speedup >= 2.0 ? "PASS" : "MISS",
           (single_delta_pct >= -2.0 && single_delta_pct <= 2.0) ? "PASS" : "MISS");
    return 0;
}
