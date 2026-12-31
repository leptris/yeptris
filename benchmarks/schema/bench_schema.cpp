// bench_schema.cpp — the JSON Schema 2020-12 validation benchmark
// (issue #2021): the yeptris lane, sharing the CLI contract and output
// keys with the neutral reference drivers under refs/ (jsonschema-rs,
// ajv):
//
//   validate <schema.json> <instance.json> [passes=7] [budget_ms=20]
//   suite <draft2020-12-tests-dir> [passes=7] [budget_ms=20]
//
// validate mode measures four lanes over the compile-once economy:
//   compile_ns  schema bytes -> compiled handle (fresh compile per op)
//   parse_ns    instance bytes -> parsed document (the byte face's own
//               instance parse: strict JSON through yeptris_parse_json,
//               anything else the eager core12 YAML parse)
//   validate_ns the compiled handle over an already-parsed document
//               (yeptris_schema_validate_document + report free)
//   e2e_ns      bytes -> verdict (yeptris_schema_validate + report free)
//
// suite mode extracts the RAW schema/data spans of the official
// JSON-Schema-Test-Suite draft2020-12 files (the bounded span scanner
// from test/conformance/jsonschema/js_suite.c — no re-serialization),
// compiles each group's schema once, checks every case's verdict, and
// times a full pass over all cases.
//
// Clock: process CPU time (CLOCK_PROCESS_CPUTIME_ID) — descheduling on
// a contended shared box is excluded (the neutral-harness instrument).
// A measurement is `passes` passes of a fixed CPU-time budget; a
// pass's value is its mean per op; the reported number is the median
// of the passes.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <string>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>

#include <yeptris/dom.h>
#include <yeptris/error.h>
#include <yeptris/json.h>
#include <yeptris/parse.h>
#include <yeptris/validate.h>

#include "tape_in.h" // yeptris_parse_eager_ex — the byte face's own parse

/* The base-build switch for the measure-and-revert A/B: the pre-#2021
 * library has no yeptris_schema_validate_document / _cbor /
 * _streamable — the harness compiled against it drops the
 * validate_ns lane (the e2e_ns lane is the comparable one). */
#ifdef YEP_BENCH_BASE_NO_INSTANCE_FACES
#define validate_document_or_e2e(rep, schema, doc, bytes, st)                                      \
    st = yeptris_schema_validate(schema, (bytes).data(), (bytes).size(), &(rep))
#else
#define validate_document_or_e2e(rep, schema, doc, bytes, st)                                      \
    st = yeptris_schema_validate_document(schema, doc, &(rep))
#endif

namespace {

double cpu_seconds() {
#if defined(CLOCK_PROCESS_CPUTIME_ID)
    struct timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0) {
        return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
    }
#endif
    return (double)std::clock() / (double)CLOCKS_PER_SEC;
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    if (n == 0) {
        return 0.0;
    }
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

// One measured lane: `passes` passes, each running `fn` until the
// pass's CPU time reaches `budget`; returns (median ns/op, mean ops).
template <typename Fn>
void measure(int passes, double budget, Fn&& fn, double* ns_out, double* ops_out) {
    for (int i = 0; i < 3; i++) {
        fn();
    }
    std::vector<double> means;
    double ops_total = 0;
    for (int p = 0; p < passes; p++) {
        double start = cpu_seconds();
        unsigned long long ops = 0;
        for (;;) {
            fn();
            ops++;
            double now = cpu_seconds();
            if (now - start >= budget) {
                means.push_back((now - start) / (double)ops * 1e9);
                ops_total += (double)ops;
                break;
            }
        }
    }
    *ns_out = median(means);
    *ops_out = ops_total / passes;
}

bool read_file(const std::string& path, std::string* out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return false;
    }
    out->clear();
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        out->append(buf, n);
    }
    fclose(f);
    return true;
}

std::string dirname_of(const std::string& p) {
    size_t i = p.find_last_of('/');
    if (i == std::string::npos) {
        return ".";
    }
    return p.substr(0, i);
}

std::string basename_of(const std::string& p) {
    size_t i = p.find_last_of('/');
    return i == std::string::npos ? p : p.substr(i + 1);
}

/* The byte face's own instance parse: strict JSON rides the JSON fast
 * path (the gate proves the input is pure JSON, the tape-derived DOM
 * carries the same values); anything else falls to the eager core12
 * parse. The base build predates the fast path and keeps the eager
 * parse only. */
YeptrisDocument parse_instance(const std::string& bytes, YeptrisStatus* st) {
#ifndef YEP_BENCH_BASE_NO_INSTANCE_FACES
    if (!bytes.empty()) {
        YeptrisStatus jst = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(bytes.data(), bytes.size(), &jst);
        if (d != nullptr) {
            *st = YEPTRIS_OK;
            return d;
        }
    }
#endif
    YeptrisParseOptions opts;
    memset(&opts, 0, sizeof opts);
    return yeptris_parse_eager_ex(bytes.data(), bytes.size(), &opts, st);
}

void run_validate(const std::string& schema_path, const std::string& instance_path, int passes,
                  double budget) {
    std::string schema_str, instance_str;
    if (!read_file(schema_path, &schema_str) || !read_file(instance_path, &instance_str)) {
        fprintf(stderr, "bench_schema: cannot read %s or %s\n", schema_path.c_str(),
                instance_path.c_str());
        exit(2);
    }
    std::string fixture = basename_of(dirname_of(schema_path));

    double compile_ns = 0, compile_ops = 0;
    measure(
        passes, 0.005,
        [&]() {
            yeptris_schema* s = yeptris_schema_compile(schema_str.data(), schema_str.size());
            if (s == nullptr) {
                fprintf(stderr, "bench_schema: schema does not compile\n");
                exit(2);
            }
            yeptris_schema_free(s);
        },
        &compile_ns, &compile_ops);

    yeptris_schema* schema = yeptris_schema_compile(schema_str.data(), schema_str.size());
    if (schema == nullptr) {
        fprintf(stderr, "bench_schema: schema does not compile\n");
        exit(2);
    }
    YeptrisStatus pst = YEPTRIS_OK;
    YeptrisDocument doc = parse_instance(instance_str, &pst);
    if (doc == nullptr) {
        fprintf(stderr, "bench_schema: instance does not parse\n");
        yeptris_schema_free(schema);
        exit(2);
    }
    yeptris_validate_report* rep = nullptr;
    YeptrisStatus vst = YEPTRIS_OK;
    vst = yeptris_schema_validate(schema, instance_str.data(), instance_str.size(), &rep);
    const char* verdict = vst == YEPTRIS_OK ? "valid" : "invalid";
    yeptris_validate_report_free(rep);

    double parse_ns = 0, parse_ops = 0;
    measure(
        passes, budget,
        [&]() {
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument d = parse_instance(instance_str, &st);
            if (d == nullptr) {
                exit(2);
            }
            yeptris_document_free(d);
        },
        &parse_ns, &parse_ops);

    // warm every lane before measuring any (the same refusal to price
    // lane order that the reference drivers keep)
    {
        double t0 = cpu_seconds();
        while (cpu_seconds() - t0 < 0.002) {
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument d = parse_instance(instance_str, &st);
            if (d == nullptr) {
                exit(2);
            }
            yeptris_document_free(d);
        }
        t0 = cpu_seconds();
        while (cpu_seconds() - t0 < 0.002) {
            yeptris_validate_report* r = nullptr;
            YeptrisStatus st =
                yeptris_schema_validate(schema, instance_str.data(), instance_str.size(), &r);
            if (st != YEPTRIS_OK && st != YEPTRIS_ERROR_SCHEMA) {
                exit(2);
            }
            yeptris_validate_report_free(r);
        }
#ifndef YEP_BENCH_BASE_NO_INSTANCE_FACES
        t0 = cpu_seconds();
        while (cpu_seconds() - t0 < 0.002) {
            yeptris_validate_report* r = nullptr;
            YeptrisStatus st = yeptris_schema_validate_document(schema, doc, &r);
            if (st != YEPTRIS_OK && st != YEPTRIS_ERROR_SCHEMA) {
                exit(2);
            }
            yeptris_validate_report_free(r);
        }
#endif
    }
#ifndef YEP_BENCH_BASE_NO_INSTANCE_FACES
    double validate_ns = 0, validate_ops = 0;
    measure(
        passes, budget,
        [&]() {
            yeptris_validate_report* r = nullptr;
            YeptrisStatus st = yeptris_schema_validate_document(schema, doc, &r);
            if (st != YEPTRIS_OK && st != YEPTRIS_ERROR_SCHEMA) {
                exit(2);
            }
            yeptris_validate_report_free(r);
        },
        &validate_ns, &validate_ops);
#endif

    double e2e_ns = 0, e2e_ops = 0;
    measure(
        passes, budget,
        [&]() {
            yeptris_validate_report* r = nullptr;
            YeptrisStatus st =
                yeptris_schema_validate(schema, instance_str.data(), instance_str.size(), &r);
            if (st != YEPTRIS_OK && st != YEPTRIS_ERROR_SCHEMA) {
                exit(2);
            }
            yeptris_validate_report_free(r);
        },
        &e2e_ns, &e2e_ops);

    printf("driver=yeptris mode=validate fixture=%s instance=%s schema_bytes=%zu "
           "instance_bytes=%zu verdict=%s compile_ns=%.0f parse_ns=%.0f validate_ns=%.0f "
           "e2e_ns=%.0f ops=%.0f passes=%d\n",
           fixture.c_str(), basename_of(instance_path).c_str(), schema_str.size(),
           instance_str.size(), verdict, compile_ns, parse_ns,
#ifdef YEP_BENCH_BASE_NO_INSTANCE_FACES
           0.0,
#else
           validate_ns,
#endif
           e2e_ns, e2e_ops, passes);
    yeptris_document_free(doc);
    yeptris_schema_free(schema);
}

// ---- the suite span scanner (js_suite.c's bounded scanner) ----------------

const int kMaxDepth = 512;

const char* jws(const char* p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    return p;
}

size_t jspan(const char* p, const char* end, int depth) {
    if (depth > kMaxDepth) {
        return 0;
    }
    p = jws(p, end);
    if (p >= end) {
        return 0;
    }
    const char* start = p;
    if (*p == '"') {
        p++;
        while (p < end && *p != '"') {
            if (*p == '\\' && p + 1 < end) {
                p += 2;
            } else {
                p++;
            }
        }
        if (p >= end) {
            return 0;
        }
        return (size_t)(p - start) + 1;
    }
    if (*p == '[' || *p == '{') {
        int lvl = 0;
        while (p < end) {
            char b = *p;
            if (b == '"') {
                p++;
                while (p < end && *p != '"') {
                    if (*p == '\\' && p + 1 < end) {
                        p += 2;
                    } else {
                        p++;
                    }
                }
                if (p >= end) {
                    return 0;
                }
            } else if (b == '[' || b == '{') {
                if (++lvl > kMaxDepth) {
                    return 0;
                }
            } else if (b == ']' || b == '}') {
                lvl--;
                if (lvl == 0) {
                    return (size_t)(p - start) + 1;
                }
                if (lvl < 0) {
                    return 0;
                }
            }
            p++;
        }
        return 0;
    }
    static const char* lits[] = {"true", "false", "null"};
    for (int i = 0; i < 3; i++) {
        size_t ll = strlen(lits[i]);
        if ((size_t)(end - p) >= ll && memcmp(p, lits[i], ll) == 0) {
            return ll;
        }
    }
    if (*p == '-' || *p == '+' || (*p >= '0' && *p <= '9')) {
        p++;
        while (p < end && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' || *p == 'E' ||
                           *p == '+' || *p == '-')) {
            p++;
        }
        return (size_t)(p - start);
    }
    return 0;
}

int j_member(const char* p, const char* end, const char* key, const char** vp, const char** ve) {
    p = jws(p, end);
    if (p >= end || *p != '{') {
        return -1;
    }
    p++;
    for (;;) {
        p = jws(p, end);
        if (p >= end || *p == '}') {
            return -1;
        }
        size_t kl = jspan(p, end, 0);
        if (kl == 0) {
            return -1;
        }
        const char* kp = p;
        p = jws(p + kl, end);
        if (p >= end || *p != ':') {
            return -1;
        }
        p = jws(p + 1, end);
        size_t vl = jspan(p, end, 0);
        if (vl == 0) {
            return -1;
        }
        if (kl == strlen(key) + 2 && memcmp(kp + 1, key, kl - 2) == 0) {
            *vp = p;
            *ve = p + vl;
            return 0;
        }
        p = jws(p + vl, end);
        if (p < end && *p == ',') {
            p++;
        }
    }
}

// One suite case: the raw data bytes and the expected verdict.
struct SuiteCase {
    std::string data;
    bool valid;
    YeptrisDocument doc; // pre-parsed (validate_ns lane)
};

struct SuiteGroup {
    std::string schema;
    yeptris_schema* compiled;
    /* deque: each case's document borrows its own data buffer, so the
     * case storage must never move (vector growth would invalidate the
     * borrowed pointers) */
    std::deque<SuiteCase> cases;
};

void run_suite(const std::string& dir, int passes, double budget) {
    DIR* d = opendir(dir.c_str());
    if (d == nullptr) {
        fprintf(stderr, "bench_schema: cannot open suite dir %s\n", dir.c_str());
        exit(2);
    }
    std::vector<std::string> files;
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        std::string n = ent->d_name;
        if (n.size() > 5 && n.compare(n.size() - 5, 5, ".json") == 0) {
            files.push_back(dir + "/" + n);
        }
    }
    closedir(d);
    std::sort(files.begin(), files.end());

    /* deque, not vector: a SuiteCase's parsed document borrows the
     * case's own data buffer, so the strings must never move (vector
     * growth would invalidate the borrowed pointers — ASan's
     * stack-use-after-scope on the SSO buffers caught exactly that) */
    std::deque<SuiteGroup> groups;
    double compile_ns_total = 0;
    for (const std::string& f : files) {
        std::string text;
        if (!read_file(f, &text)) {
            continue;
        }
        const char* p = text.data();
        const char* end = p + text.size();
        p = jws(p, end);
        if (p >= end || *p != '[') {
            continue;
        }
        p++;
        for (;;) {
            p = jws(p, end);
            if (p >= end || *p == ']') {
                break;
            }
            size_t gl = jspan(p, end, 0);
            if (gl == 0) {
                break;
            }
            const char* gs = p;
            const char* ge = p + gl;
            const char* sp = nullptr;
            const char* se = nullptr;
            if (j_member(gs, ge, "schema", &sp, &se) != 0) {
                p = jws(ge, end);
                if (p < end && *p == ',') {
                    p++;
                }
                continue;
            }
            SuiteGroup g;
            g.schema.assign(sp, (size_t)(se - sp));
            g.compiled = nullptr;
            double t0 = cpu_seconds();
            g.compiled = yeptris_schema_compile(g.schema.data(), g.schema.size());
            compile_ns_total += (cpu_seconds() - t0) * 1e9;
            const char* tp = nullptr;
            const char* te = nullptr;
            if (g.compiled == nullptr || j_member(gs, ge, "tests", &tp, &te) != 0) {
                yeptris_schema_free(g.compiled);
                p = jws(ge, end);
                if (p < end && *p == ',') {
                    p++;
                }
                continue;
            }
            // tests: [ {description, data, valid}, ... ]
            const char* q = jws(tp, te);
            if (q < te && *q == '[') {
                q++;
                for (;;) {
                    q = jws(q, te);
                    if (q >= te || *q == ']') {
                        break;
                    }
                    size_t tl = jspan(q, te, 0);
                    if (tl == 0) {
                        break;
                    }
                    const char* ts = q;
                    const char* tz = q + tl;
                    const char* dp = nullptr;
                    const char* de = nullptr;
                    const char* vp = nullptr;
                    const char* ve = nullptr;
                    if (j_member(ts, tz, "data", &dp, &de) == 0 &&
                        j_member(ts, tz, "valid", &vp, &ve) == 0) {
                        SuiteCase c;
                        c.data.assign(dp, (size_t)(de - dp));
                        c.valid = ((size_t)(ve - vp) == 4 && memcmp(vp, "true", 4) == 0);
                        c.doc = nullptr;
                        g.cases.push_back(std::move(c));
                        SuiteCase& stored = g.cases.back();
                        YeptrisStatus st = YEPTRIS_OK;
                        stored.doc = parse_instance(stored.data, &st); /* borrows stored.data */
                        if (stored.doc == nullptr) {
                            g.cases.pop_back();
                        }
                    }
                    q = jws(tz, te);
                    if (q < te && *q == ',') {
                        q++;
                    }
                }
            }
            groups.push_back(std::move(g));
            p = jws(ge, end);
            if (p < end && *p == ',') {
                p++;
            }
        }
    }

    size_t cases_n = 0;
    size_t mismatches = 0;
    for (const SuiteGroup& g : groups) {
        for (const SuiteCase& c : g.cases) {
            cases_n++;
            yeptris_validate_report* r = nullptr;
            YeptrisStatus st = YEPTRIS_OK;
#ifdef YEP_BENCH_BASE_NO_INSTANCE_FACES
            st = yeptris_schema_validate(g.compiled, c.data.data(), c.data.size(), &r);
#else
            st = yeptris_schema_validate_document(g.compiled, c.doc, &r);
#endif
            bool ok = st == YEPTRIS_OK;
            if (st != YEPTRIS_OK && st != YEPTRIS_ERROR_SCHEMA) {
                mismatches++;
            } else if (ok != c.valid) {
                mismatches++;
            }
            yeptris_validate_report_free(r);
        }
    }

    double validate_ns = 0, validate_ops = 0;
    double validate_case_ns = 0;
#ifndef YEP_BENCH_BASE_NO_INSTANCE_FACES
    measure(
        passes, budget,
        [&]() {
            for (const SuiteGroup& g : groups) {
                for (const SuiteCase& c : g.cases) {
                    yeptris_validate_report* r = nullptr;
                    YeptrisStatus st = yeptris_schema_validate_document(g.compiled, c.doc, &r);
                    if (st != YEPTRIS_OK && st != YEPTRIS_ERROR_SCHEMA) {
                        exit(2);
                    }
                    yeptris_validate_report_free(r);
                }
            }
        },
        &validate_ns, &validate_ops);
    // measure()'s op is ONE FULL CORPUS PASS here: per case = pass / cases
    (void)validate_ops;
    validate_case_ns = cases_n > 0 ? validate_ns / (double)cases_n : 0;
#endif

    double e2e_ns = 0, e2e_ops = 0;
    measure(
        passes, budget,
        [&]() {
            for (const SuiteGroup& g : groups) {
                for (const SuiteCase& c : g.cases) {
                    yeptris_validate_report* r = nullptr;
                    YeptrisStatus st =
                        yeptris_schema_validate(g.compiled, c.data.data(), c.data.size(), &r);
                    if (st != YEPTRIS_OK && st != YEPTRIS_ERROR_SCHEMA) {
                        exit(2);
                    }
                    yeptris_validate_report_free(r);
                }
            }
        },
        &e2e_ns, &e2e_ops);
    (void)e2e_ops;
    double e2e_case_ns = cases_n > 0 ? e2e_ns / (double)cases_n : 0;

    printf("driver=yeptris mode=suite suite=%s cases=%zu groups=%zu mismatches=%zu "
           "compile_ns=%.0f validate_ns=%.0f e2e_ns=%.0f passes=%d\n",
           dir.c_str(), cases_n, groups.size(), mismatches, compile_ns_total, validate_case_ns,
           e2e_case_ns, passes);

    for (SuiteGroup& g : groups) {
        for (SuiteCase& c : g.cases) {
            yeptris_document_free(c.doc);
        }
        yeptris_schema_free(g.compiled);
    }
}

void usage() {
    fprintf(stderr,
            "usage: bench_schema validate <schema.json> <instance.json> [passes] [budget_ms]\n"
            "       bench_schema suite <draft2020-12-tests-dir> [passes] [budget_ms]\n");
    exit(2);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        usage();
    }
    std::string mode = argv[1];
    if (mode == "validate") {
        if (argc < 4) {
            usage();
        }
        int passes = argc > 4 ? atoi(argv[4]) : 7;
        double budget_ms = argc > 5 ? atof(argv[5]) : 20.0;
        if (passes < 1) {
            passes = 1;
        }
        if (budget_ms <= 0) {
            budget_ms = 20.0;
        }
        run_validate(argv[2], argv[3], passes, budget_ms / 1000.0);
        return 0;
    }
    if (mode == "suite") {
        if (argc < 3) {
            usage();
        }
        int passes = argc > 3 ? atoi(argv[3]) : 7;
        double budget_ms = argc > 4 ? atof(argv[4]) : 20.0;
        if (passes < 1) {
            passes = 1;
        }
        if (budget_ms <= 0) {
            budget_ms = 20.0;
        }
        run_suite(argv[2], passes, budget_ms / 1000.0);
        return 0;
    }
    usage();
    return 2;
}
