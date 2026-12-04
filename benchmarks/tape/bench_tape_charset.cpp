// bench_tape_charset.cpp — the JSON tape parse's CHARSET referee (#1818).
//
// The lanes: an ASCII users document and three gate-dirty twins — WIDE
// (the yeptris-ts#78 construction: only the ~2,000 name/city values made
// non-ASCII, +6% bytes), ALLWIDE (every string non-ASCII) and TABS (a tab
// after every structural byte). Interleaved pairs; the verdict is the
// median of per-pair ratios (WIDE / ASCII) with min and p5 lanes.
//
// Before #1818 one high byte rejected the whole document from the fused
// walk to the three-pass strict sequence: WIDE 4.3x, ALLWIDE 4.9x.
//
// usage: bench_tape_charset [entries=1000] [pairs=24] [iters=12]
// The document shape mirrors the serialbench users fixture (1000 users,
// ~186 KB): id / name / email / created_at / profile{age, city,
// preferences{theme, notifications}}.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <yeptris/tape.h>

namespace {

typedef std::chrono::steady_clock clk;

/* The ASCII document (deterministic). */
std::string make_ascii(int entries) {
    std::string doc = "{\"users\":[";
    for (int i = 1; i <= entries; i++) {
        char buf[512];
        snprintf(buf, sizeof buf,
                 "%s{\"id\":%d,\"name\":\"User %d\",\"email\":\"user%d@example.com\","
                 "\"created_at\":\"2023-01-%02dT10:00:00Z\",\"profile\":{\"age\":%d,"
                 "\"city\":\"City %d\",\"preferences\":{\"theme\":\"%s\",\"notifications\":%s}}}",
                 i > 1 ? "," : "", i, i, i, 1 + (i % 28), 20 + (i % 60), i,
                 (i & 1) ? "dark" : "light", (i & 1) ? "false" : "true");
        doc += buf;
    }
    doc += "]}";
    return doc;
}

/* WIDE: "User N" -> "Üsér N 😀 汉", "City N" -> "Cité N" (the ts#78 regex pair). */
std::string make_wide(const std::string& a) {
    static const char kn[] = "\"name\":\"User ";
    static const char kc[] = "\"city\":\"City ";
    std::string out;
    out.reserve(a.size() + a.size() / 16);
    size_t i = 0;
    while (i < a.size()) {
        if (a.compare(i, sizeof kn - 1, kn) == 0) {
            out += "\"name\":\"\xC3\x9Cs\xC3\xA9r ";
            i += sizeof kn - 1;
            size_t j = i;
            while (j < a.size() && a[j] >= '0' && a[j] <= '9') {
                j++;
            }
            out.append(a, i, j - i);
            out += " \xF0\x9F\x98\x80 \xE6\xB1\x89";
            i = j;
        } else if (a.compare(i, sizeof kc - 1, kc) == 0) {
            out += "\"city\":\"Cit\xC3\xA9 ";
            i += sizeof kc - 1;
            size_t j = i;
            while (j < a.size() && a[j] >= '0' && a[j] <= '9') {
                j++;
            }
            out.append(a, i, j - i);
            i = j;
        } else {
            out.push_back(a[i++]);
        }
    }
    return out;
}

/* EVERY string gets a raw é before its close (escapes honored). */
std::string make_allwide(const std::string& a) {
    std::string out;
    out.reserve(a.size() + a.size() / 8);
    bool in = false;
    for (size_t i = 0; i < a.size(); i++) {
        char c = a[i];
        if (!in) {
            if (c == '"') {
                in = true;
            }
            out.push_back(c);
        } else if (c == '\\') {
            out.push_back(c);
            if (i + 1 < a.size()) {
                out.push_back(a[++i]);
            }
        } else if (c == '"') {
            out += "\xC3\xA9\"";
            in = false;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

/* A tab after every structural byte (ASCII, gate-dirty). */
std::string make_tabs(const std::string& a) {
    std::string out;
    out.reserve(a.size() + a.size() / 8);
    bool in = false;
    for (size_t i = 0; i < a.size(); i++) {
        char c = a[i];
        if (!in) {
            if (c == '"') {
                in = true;
            }
            out.push_back(c);
            if (c == ',' || c == ':' || c == '[' || c == '{') {
                out.push_back('\t');
            }
        } else if (c == '\\') {
            out.push_back(c);
            if (i + 1 < a.size()) {
                out.push_back(a[++i]);
            }
        } else if (c == '"') {
            in = false;
            out.push_back(c);
        } else {
            out.push_back(c);
        }
    }
    return out;
}

struct Lane {
    const char* name;
    std::string doc;
    std::vector<double> us; /* per-iteration microseconds */
};

double now_us() {
    return std::chrono::duration<double, std::micro>(clk::now().time_since_epoch()).count();
}

bool run_one(const std::string& doc, double* out) {
    yeptris_json_tape t;
    const double t0 = now_us();
    const YeptrisStatus st = yeptris_parse_json_tape(doc.data(), doc.size(), &t);
    const double t1 = now_us();
    if (st != YEPTRIS_OK) {
        return false;
    }
    yeptris_tape_free(&t);
    *out = t1 - t0;
    return true;
}

double pct(std::vector<double> v, double p) {
    std::sort(v.begin(), v.end());
    return v[(size_t)(p * (double)(v.size() - 1))];
}

} // namespace

int main(int argc, char** argv) {
    const int entries = argc > 1 ? atoi(argv[1]) : 1000;
    const int pairs = argc > 2 ? atoi(argv[2]) : 24;
    const int iters = argc > 3 ? atoi(argv[3]) : 12;
    const std::string ascii = make_ascii(entries);

    Lane lanes[4] = {{"ASCII", ascii, {}},
                     {"WIDE", make_wide(ascii), {}},
                     {"ALLWIDE", make_allwide(ascii), {}},
                     {"TABS", make_tabs(ascii), {}}};
    printf("doc: %zu bytes, %d entries, %d pairs x %d iters\n", ascii.size(), entries, pairs,
           iters);
    for (int l = 0; l < 4; l++) {
        double d;
        for (int w = 0; w < 5; w++) {
            if (!run_one(lanes[l].doc, &d)) {
                printf("%s: parse FAILED\n", lanes[l].name);
                return 1;
            }
        }
    }
    std::vector<double> ratios[4];
    for (int p = 0; p < pairs; p++) {
        double med[4];
        for (int l = 0; l < 4; l++) {
            std::vector<double> v;
            for (int k = 0; k < iters; k++) {
                double d;
                if (!run_one(lanes[l].doc, &d)) {
                    printf("%s: parse FAILED\n", lanes[l].name);
                    return 1;
                }
                lanes[l].us.push_back(d);
                v.push_back(d);
            }
            med[l] = pct(v, 0.5);
        }
        for (int l = 1; l < 4; l++) {
            ratios[l].push_back(med[l] / med[0]);
        }
    }
    printf("\n| lane | bytes | min us | p5 us | median us | MB/s (min) | ratio/ASCII (median of "
           "per-pair) |\n");
    printf("|---|---|---|---|---|---|---|\n");
    for (int l = 0; l < 4; l++) {
        const double mn = pct(lanes[l].us, 0.0);
        printf("| %s | %zu | %.1f | %.1f | %.1f | %.0f | %.2fx |\n", lanes[l].name,
               lanes[l].doc.size(), mn, pct(lanes[l].us, 0.05), pct(lanes[l].us, 0.5),
               lanes[l].doc.size() / mn, l == 0 ? 1.0 : pct(ratios[l], 0.5));
    }
    printf("\nper-pair WIDE/ASCII: min %.2f p5 %.2f median %.2f\n", pct(ratios[1], 0.0),
           pct(ratios[1], 0.05), pct(ratios[1], 0.5));
    return 0;
}
