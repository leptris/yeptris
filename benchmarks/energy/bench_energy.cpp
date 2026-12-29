// benchmarks/energy/bench_energy.cpp — the energy-per-parse axis
// (issue #1957).
//
// Publishes energy alongside time for the canonical bench_mtx shapes.
// Energy source is the platform counter:
//   macOS  — proc_pid_rusage(RUSAGE_INFO_V6).ri_energy_nj (per-process
//            energy, no privileges needed);
//   Linux  — /sys/class/powercap RAPL energy_uj (package domains; root
//            or a readable powercap node is required);
//   other  — unavailable (rows print n/a).
//
// Each lane calibrates a ~150 ms parse loop, then measures wall time
// and the energy-counter delta across the same loop: us/parse, MB/s,
// uJ/parse and nJ/byte. Output is Markdown (stdout; optional file arg).
//
// Usage: bench_energy [out.md] [--seed N]
#include <dirent.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#endif

#include <yeptris.h>
#include <yeptris/json.h>

namespace {

struct Rng {
    unsigned long s;
    explicit Rng(unsigned long seed) : s(seed ? seed : 1) {}
    unsigned long next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned long pick(unsigned long n) {
        return next() % (n ? n : 1);
    }
};

const char* k_words[] = {"alpha",  "beta",    "gamma",  "delta",   "epsilon", "zeta",   "eta",
                         "theta",  "iota",    "kappa",  "value",   "item",    "record", "node",
                         "entry",  "118-222", "0x1A2B", "3.14159", "true",    "null",   "name",
                         "status", "level",   "count",  "ratio"};
const int k_nwords = 25;

std::string word(Rng& r) {
    return k_words[r.pick(k_nwords)];
}

std::string sentence(Rng& r, int words) {
    std::string s = word(r);
    for (int i = 1; i < words; i++) {
        s += " ";
        s += word(r);
    }
    return s;
}

std::string fmt(double v) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%.2f", v);
    return buf;
}

void gen_block(std::string* out, Rng& r, int entries) {
    for (int i = 0; i < entries; i++) {
        out->append(word(r) + "_" + std::to_string(i % 977) + ":\n");
        out->append("  id: " + std::to_string(i) + "\n");
        out->append("  name: " + sentence(r, 3) + "\n");
        out->append("  score: " + fmt(r.next() % 100000 / 100.0) + "\n");
        out->append("  active: " + std::string(r.pick(2) ? "true" : "false") + "\n");
        out->append("  tags:\n    - " + word(r) + "\n    - " + word(r) + "\n");
        if (r.pick(3) == 0) {
            out->append("  meta:\n    origin: " + word(r) +
                        "\n    weight: " + std::to_string(r.pick(100)) + "\n");
        }
    }
}

void gen_flow(std::string* out, Rng& r, int entries) {
    for (int i = 0; i < entries; i++) {
        out->append("- { \"id\": " + std::to_string(i) + ", \"name\": \"" + word(r) +
                    "\", \"vals\": [" + std::to_string(r.pick(1000)) + ", " +
                    std::to_string(r.pick(1000)) + ", " + std::to_string(r.pick(1000)) +
                    "], \"ok\": " + std::string(r.pick(2) ? "true" : "false") + " }\n");
    }
}

void gen_flow_single(std::string* out, Rng& r, int entries) {
    out->append("[");
    for (int i = 0; i < entries; i++) {
        out->append((i ? ", " : "") + std::string("{ \"id\": ") + std::to_string(i) +
                    ", \"name\": \"" + word(r) + "\", \"ok\": " + (r.pick(2) ? "true" : "false") +
                    " }");
    }
    out->append(" ]\n");
}

void gen_json_doc(std::string* out, Rng& r, int entries) {
    out->append("[");
    for (int i = 0; i < entries; i++) {
        out->append((i ? ", " : "") + std::string("{\"id\": ") + std::to_string(i) +
                    ", \"name\": \"" + word(r) + "\", \"vals\": [" + std::to_string(r.pick(1000)) +
                    ", " + std::to_string(r.pick(1000)) + ", " + std::to_string(r.pick(1000)) +
                    "], \"ok\": " + (r.pick(2) ? "true" : "false") + " }");
    }
    out->append("]\n");
}

void gen_json_users(std::string* out, Rng& r, int entries) {
    (void)r;
    out->append("{\"users\":[");
    for (int i = 0; i < entries; i++) {
        out->append(
            (i ? "," : "") + std::string("{\"id\":") + std::to_string(i) + ",\"name\":\"user " +
            std::to_string(i) + "\",\"email\":\"user" + std::to_string(i) +
            "@example.com\",\"active\":" + ((i & 1) ? "true" : "false") +
            ",\"score\":" + std::to_string(i) +
            ".5,\"tags\":[\"a\",\"b\",\"c\"],\"profile\":{\"age\":" + std::to_string(i + 20) +
            ",\"theme\":\"dark\"}}");
    }
    out->append("]}\n");
}

void gen_scalar(std::string* out, Rng& r, int entries) {
    for (int i = 0; i < entries; i++) {
        out->append("k" + std::to_string(i) + ": " + sentence(r, 12) + "\n");
        if (r.pick(4) == 0) {
            out->append("q" + std::to_string(i) + ": \"" + sentence(r, 8) + "\"\n");
        }
        if (r.pick(8) == 0) {
            out->append("b" + std::to_string(i) + ": |\n  " + sentence(r, 4) + "\n  " +
                        sentence(r, 4) + "\n");
        }
    }
}

void gen_anchor(std::string* out, Rng& r, int entries) {
    out->append("defaults: &def0\n  a: 1\n  b: 2\n  c: 3\n");
    for (int i = 0; i < entries; i++) {
        out->append("item" + std::to_string(i) + ":\n  <<: *def0\n");
        out->append("  x: &x" + std::to_string(i) + " " + word(r) + "\n");
        if (r.pick(3) == 0) {
            out->append("  y: *x" + std::to_string(i) + "\n");
        }
    }
}

void gen_deep(std::string* out, Rng& r, int depth, int branches) {
    for (int b = 0; b < branches; b++) {
        for (int d = 0; d < depth; d++) {
            out->append(std::string(d * 2 + 2, ' ') + "l" + std::to_string(d) + ":\n");
        }
        out->append(std::string(depth * 2 + 4, ' ') + "leaf: " + word(r) + "\n");
    }
}

void gen_wide(std::string* out, Rng& r, int keys) {
    for (int i = 0; i < keys; i++) {
        out->append("key_" + std::to_string(i) + ": " + std::to_string(r.pick(1 << 20)) + "\n");
    }
}

/* ---- energy counters ---- */

struct Energy {
    int kind; /* 0 unavailable, 1 macos rusage, 2 linux rapl */
    double last_uj;
};

#if defined(__linux__)
static bool read_double_file(const std::string& path, double* out) {
    FILE* fp = fopen(path.c_str(), "r");
    if (fp == NULL) {
        return false;
    }
    double v = 0;
    int ok = fscanf(fp, "%lf", &v) == 1;
    fclose(fp);
    if (ok) {
        *out = v;
    }
    return ok;
}
#endif

#if defined(__APPLE__)
static bool read_energy_uj(double* out) {
    struct rusage_info_v6 ri;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V6, (rusage_info_t*)&ri) != 0) {
        return false;
    }
    *out = (double)ri.ri_energy_nj / 1000.0; /* nJ -> uJ */
    return true;
}
#elif defined(__linux__)
static bool read_rapl_tree(const char* base, double* sum, int* found) {
    DIR* d = opendir(base);
    if (d == NULL) {
        return false;
    }
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        const char* n = ent->d_name;
        if (strncmp(n, "intel-rapl:", 11) != 0) {
            continue;
        }
        const char* p = n + 11;
        if (*p < '0' || *p > '9') {
            continue;
        }
        int digits = 1;
        while (p[digits] >= '0' && p[digits] <= '9') {
            digits++;
        }
        if (p[digits] != '\0') {
            continue; /* skip subzone names like intel-rapl:0:0 */
        }
        double v = 0;
        if (read_double_file(std::string(base) + "/" + n + "/energy_uj", &v)) {
            *sum += v;
            *found = 1;
        }
    }
    closedir(d);
    return *found != 0;
}
static bool read_energy_uj(double* out) {
    double sum = 0;
    int found = 0;
    read_rapl_tree("/sys/class/powercap", &sum, &found);
    if (!found) {
        read_rapl_tree("/sys/class/powercap/intel-rapl", &sum, &found);
    }
    if (!found) {
        return false;
    }
    *out = sum;
    return true;
}
#else
static bool read_energy_uj(double* out) {
    (void)out;
    return false;
}
#endif

static Energy detect_energy() {
    Energy e = {0, 0};
    double v = 0;
    if (read_energy_uj(&v)) {
#if defined(__APPLE__)
        e.kind = 1;
#else
        e.kind = 2;
#endif
    }
    return e;
}

static double now_s() {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}

/* ---- measurement ---- */

struct Row {
    std::string name;
    std::string route;
    size_t bytes;
    double us;
    double mb_s;
    double uj;
    bool has_energy;
};

typedef YeptrisDocument (*parse_fn)(const char* data, size_t len, YeptrisStatus* st);

static YeptrisDocument parse_dom(const char* d, size_t n, YeptrisStatus* st) {
    return yeptris_parse(d, n, st);
}
static YeptrisDocument parse_json_route(const char* d, size_t n, YeptrisStatus* st) {
    return yeptris_parse_json(d, n, st);
}

static bool measure(const std::string& name, const std::string& route, const std::string& data,
                    parse_fn fn, Energy* en, Row* out) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument probe = fn(data.data(), data.size(), &st);
    if (probe == NULL) {
        return false;
    }
    yeptris_document_free(probe);

    /* calibrate: one timed parse, aim the measured loop at ~150 ms */
    double t0 = now_s();
    YeptrisDocument d = fn(data.data(), data.size(), &st);
    double t1 = now_s();
    yeptris_document_free(d);
    double one = t1 - t0;
    if (one <= 0) {
        one = 1e-6;
    }
    long iters = (long)(0.150 / one);
    if (iters < 20) {
        iters = 20;
    }
    if (iters > 3000) {
        iters = 3000;
    }

    double e0 = 0, e1 = 0;
    bool ok0 = en->kind != 0 && read_energy_uj(&e0);
    t0 = now_s();
    for (long i = 0; i < iters; i++) {
        YeptrisDocument doc = fn(data.data(), data.size(), &st);
        yeptris_document_free(doc);
    }
    t1 = now_s();
    bool ok1 = en->kind != 0 && read_energy_uj(&e1);

    out->name = name;
    out->route = route;
    out->bytes = data.size();
    out->us = (t1 - t0) / (double)iters * 1e6;
    out->mb_s = out->us > 0 ? (double)data.size() / out->us : 0;
    out->has_energy = ok0 && ok1 && e1 >= e0;
    out->uj = out->has_energy ? (e1 - e0) / (double)iters : 0;
    return true;
}

} // namespace

int main(int argc, char** argv) {
    const char* out_path = NULL;
    unsigned long seed = 0xC0FFEE;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoul(argv[++i], NULL, 0);
        } else {
            out_path = argv[i];
        }
    }
    Rng r(seed);
    const int entries = 40000; /* bench_matrix --quick sizes (~2-8 MB) */

    struct Corpus {
        std::string name;
        std::string data;
    };
    std::vector<Corpus> corpora;
    {
        std::string s;
        gen_block(&s, r, entries);
        corpora.push_back({"block-heavy", s});
    }
    {
        std::string s;
        gen_flow(&s, r, entries);
        corpora.push_back({"flow-json", s});
    }
    {
        std::string s;
        gen_flow_single(&s, r, entries / 4);
        corpora.push_back({"flow-single", s});
    }
    {
        std::string s;
        gen_json_doc(&s, r, entries);
        corpora.push_back({"json-doc", s});
    }
    {
        std::string s;
        gen_json_users(&s, r, entries);
        corpora.push_back({"json-users", s});
    }
    {
        std::string s;
        gen_scalar(&s, r, entries);
        corpora.push_back({"scalar-heavy", s});
    }
    {
        std::string s;
        gen_anchor(&s, r, entries);
        corpora.push_back({"anchor-heavy", s});
    }
    {
        std::string s;
        gen_deep(&s, r, 40, entries / 200 + 1);
        corpora.push_back({"deep-nesting", s});
    }
    {
        std::string s;
        gen_wide(&s, r, 200000);
        corpora.push_back({"wide-mapping", s});
    }

    struct utsname u;
    std::string plat = "unknown";
    if (uname(&u) == 0) {
        plat = std::string(u.sysname) + " " + u.machine + " (" + u.release + ")";
    }
    Energy en = detect_energy();
    const char* counter = en.kind == 1   ? "macOS proc_pid_rusage ri_energy_nj"
                          : en.kind == 2 ? "Linux RAPL energy_uj (powercap)"
                                         : "unavailable";

    std::vector<Row> rows;
    for (const Corpus& c : corpora) {
        Row row;
        if (measure(c.name, "yaml DOM parse", c.data, parse_dom, &en, &row)) {
            rows.push_back(row);
        }
        if (c.name == "json-doc" || c.name == "json-users") {
            Row jrow;
            if (measure(c.name, "json parse", c.data, parse_json_route, &en, &jrow)) {
                rows.push_back(jrow);
            }
        }
    }

    std::string md;
    md += "# energy-per-parse — " + plat + "\n\n";
    md += std::string("counter: ") + counter + "\n\n";
    md += "| shape | route | bytes | us/parse | MB/s | uJ/parse | nJ/byte |\n";
    md += "|---|---|---|---|---|---|---|\n";
    for (const Row& row : rows) {
        char line[256];
        if (row.has_energy) {
            double nj_per_byte = row.uj * 1000.0 / (double)row.bytes;
            snprintf(line, sizeof(line), "| %s | %s | %zu | %.1f | %.1f | %.2f | %.3f |\n",
                     row.name.c_str(), row.route.c_str(), row.bytes, row.us, row.mb_s, row.uj,
                     nj_per_byte);
        } else {
            snprintf(line, sizeof(line), "| %s | %s | %zu | %.1f | %.1f | n/a | n/a |\n",
                     row.name.c_str(), row.route.c_str(), row.bytes, row.us, row.mb_s);
        }
        md += line;
    }
    if (en.kind == 0) {
        md += "\nenergy: n/a — no readable counter on this host "
              "(macOS: proc_pid_rusage; Linux: /sys/class/powercap RAPL)\n";
    }
    fputs(md.c_str(), stdout);
    if (out_path != NULL) {
        FILE* fp = fopen(out_path, "w");
        if (fp != NULL) {
            fputs(md.c_str(), fp);
            fclose(fp);
        }
    }
    return 0;
}
