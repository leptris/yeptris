// bench_kernels.cpp — the AVX-512 vs AVX2 text-kernel referee (issue #1981).
//
// Same-binary, interleaved alternating pairs: every pair times the AVX2
// table and the AVX-512 table back to back over the same buffer, so the
// host's noise is shared; the verdict is the median of per-pair ratios
// (AVX2 time / AVX-512 time > 1 means the AVX-512 table is faster) with
// the min-max band reported. A band that straddles 1 is a dead end.
//
// usage: bench_kernels [out.md] [pairs=21]
// On an x86 host without AVX-512BW/VL (or a non-x86 host) it prints a
// skip line and exits 0 — bench.yml runs it on every platform.

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "common/cpu.h"
#include "common/simd_text.h"

#if defined(YEP_ARCH_X86)
extern "C" const yep_text_kernels yep_text_kernels_avx2;
extern "C" const yep_text_kernels yep_text_kernels_avx512;

namespace {

typedef std::chrono::steady_clock clk;

double now_us() {
    return std::chrono::duration<double, std::micro>(clk::now().time_since_epoch()).count();
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

/* ---- deterministic corpora ---- */

/* The json-doc shape (the bench_tape_charset users document): one strict
 * JSON array of records carrying strings, numbers and nested objects. */
std::string make_json(int entries) {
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

/* A YAML-ish text buffer: indented pairs, comments, quotes, numbers. */
std::string make_yaml(int lines) {
    std::string s;
    for (int i = 0; i < lines; i++) {
        char buf[256];
        snprintf(buf, sizeof buf, "  item_%05d: value-%d # note %d\n", i, (i * 7) % 1000, i % 17);
        s += buf;
    }
    return s;
}

/* Lines longer than the capped SWAR walk's 128-byte gate — the only
 * line_facts shape that reaches the ISA loops. */
std::string make_longlines(int lines) {
    std::string s;
    for (int i = 0; i < lines; i++) {
        s += "key";
        s += (char)('a' + i % 26);
        s += ": ";
        s.append((size_t)(120 + i % 80), 'v');
        s += (i % 3 == 0) ? " # comment here\n" : "\n";
    }
    return s;
}

/* Plain text: no quote, backslash, C0 or stop-set member until the final
 * "xyz" run — every find/count/stopset/quote/qbc lane scans the whole
 * buffer. */
std::string make_plain(size_t n) {
    std::string s(n, 'a');
    s[n - 3] = 'x';
    s[n - 2] = 'y';
    s[n - 1] = 'z';
    return s;
}

/* One lane's shared fixtures (all cursors pre-sized once). */
struct Ctx {
    std::string json;
    std::string yaml;
    std::string longlines;
    std::string plain;
    std::vector<size_t> line_starts;
    std::vector<uint32_t> idx;
    std::vector<struct yep_s1_block> blocks;
    std::vector<char> dst;
    yep_stopset ss;
};

typedef uint64_t (*KernelFn)(const yep_text_kernels* k, Ctx* c, int reps);

uint64_t lane_json_stage1_masks(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        size_t nb = 0;
        unsigned flags = 0;
        int ok =
            k->json_stage1_masks(c->json.data(), c->json.size(), c->blocks.data(), &nb, &flags);
        acc += (uint64_t)(ok + nb + flags) + (nb ? c->blocks[nb - 1].tokens : 0);
    }
    return acc;
}

uint64_t lane_json_stage1(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        size_t n = 0;
        unsigned flags = 0;
        int ok = k->json_stage1(c->json.data(), c->json.size(), c->idx.data(), &n, &flags);
        acc += (uint64_t)(ok + n + flags) + (n ? c->idx[n - 1] : 0);
    }
    return acc;
}

uint64_t lane_json_chunk(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    const char* p = c->json.data();
    const size_t n = c->json.size();
    for (int r = 0; r < reps; r++) {
        for (size_t off = 0; off + 32 <= n; off += 32) {
            yep_chunk_masks m = k->json_chunk(p + off, 32);
            acc += (uint64_t)(m.quote + m.bs + m.structurals + m.valstart + m.c0);
        }
    }
    return acc;
}

uint64_t lane_scan_stats(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        yep_text_stats st;
        k->scan_stats(c->yaml.data(), c->yaml.size(), &st);
        acc +=
            (uint64_t)(st.nl + st.comma + st.dash + st.colon + st.bracket + st.brace + st.dq +
                       st.sq + st.pipe + st.amp + (size_t)st.nonascii + (size_t)st.bad_printable);
    }
    return acc;
}

uint64_t lane_gate_scan(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        acc += (uint64_t)k->gate_scan(c->yaml.data(), c->yaml.size());
    }
    return acc;
}

uint64_t lane_qbc_find(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        acc += (uint64_t)(k->qbc_find(c->plain.data(), c->plain.size()) + 1);
    }
    return acc;
}

uint64_t lane_stopset_find(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        acc += (uint64_t)(k->stopset_find(&c->ss, c->plain.data(), c->plain.size()) + 1);
    }
    return acc;
}

uint64_t lane_quote_scan(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        int esc = 0;
        acc += (uint64_t)(k->quote_scan(c->plain.data(), c->plain.size(), '"', &esc) + 1) +
               (uint64_t)esc;
    }
    return acc;
}

uint64_t lane_find(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        acc += (uint64_t)(k->find(c->plain.data(), c->plain.size(), 'z') + 1);
    }
    return acc;
}

uint64_t lane_contains(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        acc += (uint64_t)k->contains(c->plain.data(), c->plain.size(), 'z');
    }
    return acc;
}

uint64_t lane_find_not(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        acc += (uint64_t)(k->find_not(c->plain.data(), c->plain.size(), 'a') -
                          (ptrdiff_t)c->plain.size() + 3 + 1);
    }
    return acc;
}

uint64_t lane_find3(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        acc += (uint64_t)(k->find3(c->plain.data(), c->plain.size(), 'x', 'y', 'z') + 1);
    }
    return acc;
}

uint64_t lane_count_char(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        acc += (uint64_t)k->count_char(c->plain.data(), c->plain.size(), 'a');
    }
    return acc;
}

uint64_t lane_count3(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        size_t n0 = 0, n1 = 0, n2 = 0;
        k->count3(c->plain.data(), c->plain.size(), 'a', 'z', ':', &n0, &n1, &n2);
        acc += (uint64_t)(n0 + n1 + n2);
    }
    return acc;
}

uint64_t lane_copy_count3(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    for (int r = 0; r < reps; r++) {
        size_t n0 = 0, n1 = 0, n2 = 0;
        k->copy_count3(c->dst.data(), c->plain.data(), c->plain.size(), 'a', 'z', ':', &n0, &n1,
                       &n2);
        acc += (uint64_t)(n0 + n1 + n2) + (unsigned char)c->dst[c->plain.size() - 1];
    }
    return acc;
}

uint64_t lane_line_facts(const yep_text_kernels* k, Ctx* c, int reps) {
    uint64_t acc = 0;
    const size_t len = c->longlines.size();
    for (int r = 0; r < reps; r++) {
        for (size_t j = 0; j < c->line_starts.size(); j++) {
            yep_line_facts f;
            k->line_facts(c->longlines.data(), len, c->line_starts[j], &f);
            acc += (uint64_t)(f.end + f.indent + f.stop + f.stop_set);
        }
    }
    return acc;
}

struct Lane {
    const char* name;
    const char* corpus;
    KernelFn fn;
};

} // namespace
#endif /* YEP_ARCH_X86 */

int main(int argc, char** argv) {
    const char* out_path = argc > 1 && argv[1][0] != '\0' ? argv[1] : NULL;
    FILE* out = out_path != NULL ? fopen(out_path, "w") : NULL;

    auto emit = [&](const char* fmt, ...) {
        va_list ap;
        va_start(ap, fmt);
        vprintf(fmt, ap);
        va_end(ap);
        if (out != NULL) {
            va_start(ap, fmt);
            vfprintf(out, fmt, ap);
            va_end(ap);
        }
    };

    const yep_cpu_features cpu = yep_cpu_detect();
    emit("# AVX-512 vs AVX2 text kernels (issue #1981)\n\n");
#if !defined(YEP_ARCH_X86)
    emit("skipped: non-x86 host (avx2=%d avx512=%d) — no AVX2/AVX-512 tables compiled\n",
         (int)cpu.avx2, (int)cpu.avx512);
    if (out != NULL) {
        fclose(out);
    }
    return 0;
#else
    if (!cpu.avx2 || !cpu.avx512) {
        emit("skipped: host cannot run both tables (avx=%d avx2=%d avx512=%d)\n", (int)cpu.avx,
             (int)cpu.avx2, (int)cpu.avx512);
        if (out != NULL) {
            fclose(out);
        }
        return 0;
    }
    const int n_pairs = argc > 2 && atoi(argv[2]) > 0 ? atoi(argv[2]) : 21;

    Ctx c;
    c.json = make_json(6000);
    c.yaml = make_yaml(20000);
    c.longlines = make_longlines(2500);
    c.plain = make_plain(1u << 20);
    for (size_t i = 0; i < c.longlines.size();) {
        c.line_starts.push_back(i);
        size_t j = i;
        while (j < c.longlines.size() && c.longlines[j] != '\n') {
            j++;
        }
        i = j + 1;
    }
    c.idx.resize(c.json.size() + 2);
    c.blocks.resize(c.json.size() / 64 + 2);
    c.dst.resize(c.plain.size() + 1);
    unsigned char set[32];
    yep_stopset_clear(set);
    for (unsigned char ch : {':', ',', '[', ']', '{', '}', '\n', '#', '&', '|', '-'}) {
        yep_stopset_add(set, ch);
    }
    yep_stopset_init(&c.ss, set);

    const yep_text_kernels* a = &yep_text_kernels_avx2;
    const yep_text_kernels* b = &yep_text_kernels_avx512;

    emit("host: avx512=1 avx2=1; pairs=%d (alternating order); target ~4 MiB scanned/sample\n",
         n_pairs);
    emit("input: json %zu B, yaml %zu B, longlines %zu B (%zu lines), plain %zu B\n\n",
         c.json.size(), c.yaml.size(), c.longlines.size(), c.line_starts.size(), c.plain.size());

    emit("| kernel | corpus | avx2 us/call | avx512 us/call | speedup (median) | band (min-max) | "
         "verdict |\n");
    emit("|---|---|---:|---:|---:|---:|---|\n");

    const Lane lanes[] = {
        {"json_stage1_masks", "json", lane_json_stage1_masks},
        {"json_stage1", "json", lane_json_stage1},
        {"json_chunk", "json", lane_json_chunk},
        {"scan_stats", "yaml", lane_scan_stats},
        {"gate_scan", "yaml", lane_gate_scan},
        {"line_facts", "longlines", lane_line_facts},
        {"qbc_find", "plain", lane_qbc_find},
        {"stopset_find", "plain", lane_stopset_find},
        {"quote_scan", "plain", lane_quote_scan},
        {"find", "plain", lane_find},
        {"contains", "plain", lane_contains},
        {"find_not", "plain", lane_find_not},
        {"find3", "plain", lane_find3},
        {"count_char", "plain", lane_count_char},
        {"count3", "plain", lane_count3},
        {"copy_count3", "plain", lane_copy_count3},
    };

    int parity_failures = 0;
    for (const Lane& ln : lanes) {
        const size_t bytes = strcmp(ln.corpus, "json") == 0        ? c.json.size()
                             : strcmp(ln.corpus, "yaml") == 0      ? c.yaml.size()
                             : strcmp(ln.corpus, "longlines") == 0 ? c.longlines.size()
                                                                   : c.plain.size();
        int reps = (int)((4u << 20) / (bytes ? bytes : 1));
        if (reps < 1) {
            reps = 1;
        }
        /* warm both tables */
        uint64_t acc_a = ln.fn(a, &c, 1);
        uint64_t acc_b = ln.fn(b, &c, 1);
        if (acc_a != acc_b) {
            parity_failures++;
        }
        std::vector<double> ratios, us_a, us_b;
        for (int p = 0; p < n_pairs; p++) {
            double ta, tb;
            if ((p & 1) == 0) {
                double t0 = now_us();
                acc_a += ln.fn(a, &c, reps);
                ta = now_us() - t0;
                t0 = now_us();
                acc_b += ln.fn(b, &c, reps);
                tb = now_us() - t0;
            } else {
                double t0 = now_us();
                acc_b += ln.fn(b, &c, reps);
                tb = now_us() - t0;
                t0 = now_us();
                acc_a += ln.fn(a, &c, reps);
                ta = now_us() - t0;
            }
            us_a.push_back(ta / reps);
            us_b.push_back(tb / reps);
            ratios.push_back(ta / tb);
        }
        if (acc_a != acc_b) {
            parity_failures++;
        }
        const double med = median(ratios);
        double mn = ratios[0], mx = ratios[0];
        for (double r : ratios) {
            mn = r < mn ? r : mn;
            mx = r > mx ? r : mx;
        }
        const char* verdict = mn > 1.0 ? "WIN" : (mx < 1.0 ? "SLOWER" : "STRADDLE");
        emit("| %s | %s | %.2f | %.2f | %.3fx | %.3f-%.3fx | %s |\n", ln.name, ln.corpus,
             median(us_a), median(us_b), med, mn, mx, verdict);
    }
    emit("\nparity: %s\n", parity_failures == 0
                               ? "OK (every lane's checksum matched across tables)"
                               : "FAILED (checksum mismatch — do not trust these numbers)");
    if (out != NULL) {
        fclose(out);
    }
    return parity_failures == 0 ? 0 : 1;
#endif
}
