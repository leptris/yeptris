// bench_plan.cpp — the plan projection referee (#1947): selecting 2
// columns of 12-field records over the JSON tape vs FULL materialization
// (the eager DOM build + the 12-column plan walk).
//
// Interleaved alternating pairs (the measure-and-revert convention):
// each pair runs select-then-full or full-then-select alternately, the
// ratio is select/full, and the verdict is the median of per-pair
// ratios. Lower is better; < 1 means projection beats materialization.
//
// usage: bench_plan [records=5000] [pairs=24] [iters=8]

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/plan.h>
#include <yeptris/tape.h>

namespace {

typedef std::chrono::steady_clock clk;

std::string make_doc(int n) {
    std::string s = "[";
    s.reserve((size_t)n * 220);
    for (int i = 0; i < n; i++) {
        char buf[512];
        snprintf(buf, sizeof buf,
                 "%s{\"id\":%d,\"name\":\"User %d\",\"email\":\"user%d@example.com\","
                 "\"city\":\"City %d\",\"country\":\"CC%d\",\"age\":%d,\"score\":%d.5,"
                 "\"active\":%s,\"notes\":\"note %d\",\"url\":\"https://example.com/%d\","
                 "\"ip\":\"10.0.%d.%d\",\"ts\":\"2026-01-%02dT10:00:00Z\"}",
                 i > 0 ? "," : "", i, i, i, i, i, 20 + i % 60, i, (i & 1) ? "true" : "false", i, i,
                 i / 250, i % 250, 1 + i % 28);
        s += buf;
    }
    s += "]";
    return s;
}

const char* const kSelectSpec = R"({"kind":"seq","children":[
    {"name":"id","kind":"int"},{"name":"email","kind":"str"}]})";

const char* const kFullSpec = R"({"kind":"seq","children":[
    {"name":"id","kind":"int"},{"name":"name","kind":"str"},
    {"name":"email","kind":"str"},{"name":"city","kind":"str"},
    {"name":"country","kind":"str"},{"name":"age","kind":"int"},
    {"name":"score","kind":"float"},{"name":"active","kind":"bool"},
    {"name":"notes","kind":"str"},{"name":"url","kind":"str"},
    {"name":"ip","kind":"str"},{"name":"ts","kind":"str"}]})";

struct Lane {
    const std::string* doc;
    yeptris_plan* sel;
    yeptris_plan* full;
    yeptris_json_tape tape;
    long checksum;

    void select_once() {
        yeptris_json_tape t;
        if (yeptris_parse_json_tape(doc->data(), doc->size(), &t) != YEPTRIS_OK) {
            abort();
        }
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = yeptris_tape_plan_walk(&t, sel, &st);
        if (st != YEPTRIS_OK || r == nullptr) {
            abort();
        }
        const int64_t* ids = yeptris_plan_result_ints(r, 0);
        size_t rows = yeptris_plan_result_rows(r);
        checksum += rows > 0 ? ids[rows - 1] : 0;
        yeptris_plan_result_free(r);
        yeptris_tape_free(&t);
    }

    void full_once() {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(doc->data(), doc->size(), &st);
        if (st != YEPTRIS_OK || d == nullptr) {
            abort();
        }
        yeptris_plan_result* r = yeptris_document_plan_walk(d, full, &st);
        if (st != YEPTRIS_OK || r == nullptr) {
            abort();
        }
        const int64_t* ids = yeptris_plan_result_ints(r, 0);
        size_t rows = yeptris_plan_result_rows(r);
        checksum += rows > 0 ? ids[rows - 1] : 0;
        yeptris_plan_result_free(r);
        yeptris_document_free(d);
    }
};

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    if (n == 0) {
        return 0.0;
    }
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

} // namespace

int main(int argc, char** argv) {
    int records = argc > 1 ? atoi(argv[1]) : 5000;
    int pairs = argc > 2 ? atoi(argv[2]) : 24;
    int iters = argc > 3 ? atoi(argv[3]) : 8;
    if (records < 1) {
        records = 1;
    }
    if (pairs < 1) {
        pairs = 1;
    }
    if (iters < 1) {
        iters = 1;
    }
    std::string doc = make_doc(records);
    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan* sel = yeptris_plan_compile(kSelectSpec, strlen(kSelectSpec), &st);
    if (st != YEPTRIS_OK || sel == nullptr) {
        fprintf(stderr, "bench_plan: select spec failed\n");
        return 1;
    }
    yeptris_plan* full = yeptris_plan_compile(kFullSpec, strlen(kFullSpec), &st);
    if (st != YEPTRIS_OK || full == nullptr) {
        fprintf(stderr, "bench_plan: full spec failed\n");
        return 1;
    }
    Lane lane = {&doc, sel, full, {}, 0};
    double sel_secs = 0;
    double full_secs = 0;
    std::vector<double> ratios;
    for (int p = 0; p < pairs; p++) {
        double stime = 0;
        double ftime = 0;
        if (p % 2 == 0) {
            clk::time_point a = clk::now();
            for (int i = 0; i < iters; i++) {
                lane.select_once();
            }
            stime = std::chrono::duration<double>(clk::now() - a).count();
            clk::time_point b = clk::now();
            for (int i = 0; i < iters; i++) {
                lane.full_once();
            }
            ftime = std::chrono::duration<double>(clk::now() - b).count();
        } else {
            clk::time_point b = clk::now();
            for (int i = 0; i < iters; i++) {
                lane.full_once();
            }
            ftime = std::chrono::duration<double>(clk::now() - b).count();
            clk::time_point a = clk::now();
            for (int i = 0; i < iters; i++) {
                lane.select_once();
            }
            stime = std::chrono::duration<double>(clk::now() - a).count();
        }
        sel_secs += stime;
        full_secs += ftime;
        ratios.push_back(stime / ftime);
    }
    double rmed = median(ratios);
    double rmin = *std::min_element(ratios.begin(), ratios.end());
    double rmax = *std::max_element(ratios.begin(), ratios.end());
    printf("records=%d fields=12 select=2 pairs=%d iters=%d\n", records, pairs, iters);
    printf("select_ms=%.3f full_ms=%.3f\n", sel_secs * 1e3 / (pairs * iters),
           full_secs * 1e3 / (pairs * iters));
    printf("select/full median=%.3f [min=%.3f max=%.3f]\n", rmed, rmin, rmax);
    printf("verdict: projection %s full materialization (ratio %.3f, checksum %ld)\n",
           rmed < 1.0 ? "beats" : "does not beat", rmed, lane.checksum);
    yeptris_plan_free(sel);
    yeptris_plan_free(full);
    return rmed < 1.0 ? 0 : 1;
}
