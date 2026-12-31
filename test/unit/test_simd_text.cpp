/* test_simd_text.cpp — the differential suite (TODO.impl/04): the SSOT of
 * kernel correctness. The active ISA table AND the scalar reference are
 * both compared against naive references written HERE (independent code,
 * not library code), over exhaustive lengths, alignments, and adversarial
 * patterns.
 */

#include <gtest/gtest.h>

#include <chrono>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "common/cpu.h"
#include "common/simd_text.h"

extern "C" int yep_json_stage1_scalar(const char* p, size_t len, uint32_t* idx, size_t* nidx,
                                      unsigned* flags);
extern "C" const yep_text_kernels yep_text_kernels_scalar;
#if defined(YEP_ARCH_X86)
extern "C" const yep_text_kernels yep_text_kernels_avx2;
extern "C" const yep_text_kernels yep_text_kernels_avx512;
#elif defined(YEP_ARCH_AARCH64)
extern "C" const yep_text_kernels yep_text_kernels_neon;
#endif

namespace {

/* ---- naive references (test-local, deliberately independent) ---- */

ptrdiff_t naive_find(const char* s, size_t len, char c) {
    for (size_t i = 0; i < len; i++) {
        if (s[i] == c) {
            return (ptrdiff_t)i;
        }
    }
    return -1;
}

ptrdiff_t naive_find_not(const char* s, size_t len, char c) {
    for (size_t i = 0; i < len; i++) {
        if (s[i] != c) {
            return (ptrdiff_t)i;
        }
    }
    return -1;
}

ptrdiff_t naive_find3(const char* s, size_t len, char c0, char c1, char c2) {
    if (len < 3) {
        return -1;
    }
    for (size_t i = 0; i + 2 < len; i++) {
        if (s[i] == c0 && s[i + 1] == c1 && s[i + 2] == c2) {
            return (ptrdiff_t)i;
        }
    }
    return -1;
}

size_t naive_count(const char* s, size_t len, char c) {
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        n += (s[i] == c) ? 1 : 0;
    }
    return n;
}

ptrdiff_t naive_quote_scan(const char* s, size_t len, char q, int* has_escape) {
    int esc = 0;
    for (size_t i = 0; i < len; i++) {
        if (q == '"' && s[i] == '\\') {
            esc = 1; /* backslash escapes exist only in double quotes */
            i++;
            continue;
        }
        if (s[i] == q) {
            if (q == '\'' && i + 1 < len && s[i + 1] == '\'') {
                esc = 1;
                i++;
                continue;
            }
            *has_escape = esc;
            return (ptrdiff_t)i;
        }
    }
    *has_escape = esc;
    return -1;
}

ptrdiff_t naive_stopset_find(const char* s, size_t len, const unsigned char set[32]) {
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((set[c >> 3] >> (c & 7)) & 1) {
            return (ptrdiff_t)i;
        }
    }
    return -1;
}

/* ---- corpus generation ---- */

std::vector<std::string> gen_buffers() {
    std::vector<std::string> out;
    std::mt19937 rng(0xC0FFEE);

    /* Deterministic patterns at every length around the 32/16 boundaries. */
    for (size_t len = 0; len <= 160; len++) {
        out.push_back(std::string(len, 'x'));
        out.push_back(std::string(len, ':'));
        std::string r(len, '\0');
        for (size_t i = 0; i < len; i++) {
            r[i] = (char)(':') == (char)(rng() % 4) ? ':' : (char)('a' + rng() % 26);
        }
        out.push_back(r);
        /* Adversarial: hit chars exactly at chunk boundaries. */
        std::string b(len, '.');
        for (size_t i = 31; i < len; i += 32) {
            b[i] = ':';
        }
        for (size_t i = 15; i < len; i += 16) {
            b[i] = '"';
        }
        out.push_back(b);
    }

    /* Adversarial for quote_scan: a quote-free span whose last byte is
     * a lone backslash (or doubled quote), straddling the 32/16 chunk
     * boundaries. The AVX2 block loop skips the escape past len; the
     * tail delegation must not underflow (nightly fuzz_parse catch,
     * 2026-10-08). */
    for (size_t len : {15, 16, 17, 31, 32, 33, 47, 48, 63, 64, 65, 96, 97}) {
        std::string t(len - 1, 'a');
        t += '\\';
        out.push_back(t);
        std::string u(len - 2, 'a');
        u += "''";
        out.push_back(u);
    }
    /* Quote-heavy corpus for quote_scan. */
    for (size_t len = 0; len <= 100; len++) {
        std::string q(len, '\0');
        for (size_t i = 0; i < len; i++) {
            int dice = rng() % 5;
            q[i] = dice == 0 ? '"' : dice == 1 ? '\\' : dice == 2 ? '\'' : 'a';
        }
        out.push_back(q);
    }
    return out;
}

const std::vector<std::string>& buffers() {
    static std::vector<std::string> b = gen_buffers();
    return b;
}

} // namespace

TEST(SimdText, DispatchPicksATable) {
    const yep_text_kernels* k = yep_text_active();
    ASSERT_NE(k, nullptr);
    EXPECT_EQ(yep_text_active(), k) << "active() must be stable";
    /* The table must be fully populated. */
    EXPECT_NE(k->find, nullptr);
    EXPECT_NE(k->count3, nullptr);
    EXPECT_NE(k->quote_scan, nullptr);
    EXPECT_NE(k->json_str_find, nullptr);
    /* the pick order: AVX-512 ahead of AVX2 ahead of scalar on x86 */
#if defined(YEP_ARCH_X86) || defined(YEP_ARCH_AARCH64)
    const yep_cpu_features cpu = yep_cpu_detect();
#endif
#if defined(YEP_ARCH_X86)
    if (cpu.avx512) {
        EXPECT_EQ(k, &yep_text_kernels_avx512);
    } else if (cpu.avx2) {
        EXPECT_EQ(k, &yep_text_kernels_avx2);
    } else {
        EXPECT_EQ(k, &yep_text_kernels_scalar);
    }
#elif defined(YEP_ARCH_AARCH64)
    if (cpu.neon) {
        EXPECT_EQ(k, &yep_text_kernels_neon);
    } else {
        EXPECT_EQ(k, &yep_text_kernels_scalar);
    }
#endif
}

TEST(SimdText, FindAndContainsAndCount) {
    const yep_text_kernels* k = yep_text_active();
    for (const std::string& b : buffers()) {
        for (char c : {'x', ':', '"', '\0', 'z'}) {
            ptrdiff_t want = naive_find(b.data(), b.size(), c);
            EXPECT_EQ(k->find(b.data(), b.size(), c), want);
            EXPECT_EQ(yep_text_find_scalar(b.data(), b.size(), c), want);
            EXPECT_EQ(k->contains(b.data(), b.size(), c), want >= 0 ? 1 : 0);
            EXPECT_EQ(k->count_char(b.data(), b.size(), c), naive_count(b.data(), b.size(), c));
        }
    }
}

TEST(SimdText, FindNot) {
    const yep_text_kernels* k = yep_text_active();
    for (const std::string& b : buffers()) {
        for (char c : {'x', ':', '.', '\0'}) {
            ptrdiff_t want = naive_find_not(b.data(), b.size(), c);
            EXPECT_EQ(k->find_not(b.data(), b.size(), c), want);
            EXPECT_EQ(yep_text_find_not_scalar(b.data(), b.size(), c), want);
        }
    }
}

TEST(SimdText, Find3) {
    const yep_text_kernels* k = yep_text_active();
    for (const std::string& b : buffers()) {
        for (auto t : {std::make_tuple(':', '"', '\''), std::make_tuple('x', 'x', 'x'),
                       std::make_tuple('a', 'b', 'c')}) {
            char c0, c1, c2;
            std::tie(c0, c1, c2) = t;
            ptrdiff_t want = naive_find3(b.data(), b.size(), c0, c1, c2);
            EXPECT_EQ(k->find3(b.data(), b.size(), c0, c1, c2), want) << "b=" << b.size();
            EXPECT_EQ(yep_text_find3_scalar(b.data(), b.size(), c0, c1, c2), want);
        }
    }
}

TEST(SimdText, Count3AndCopyCount3) {
    const yep_text_kernels* k = yep_text_active();
    for (const std::string& b : buffers()) {
        char c0 = ':', c1 = '"', c2 = '\'';
        size_t a1, b1, c1n, a2, b2, c2n;
        k->count3(b.data(), b.size(), c0, c1, c2, &a1, &b1, &c1n);
        EXPECT_EQ(a1, naive_count(b.data(), b.size(), c0));
        EXPECT_EQ(b1, naive_count(b.data(), b.size(), c1));
        EXPECT_EQ(c1n, naive_count(b.data(), b.size(), c2));

        /* +1: an empty input must not hand the kernel a NULL dst
         * (nonnull attribute: the call itself is UB at size 0) */
        std::vector<char> dst(b.size() + 1);
        k->copy_count3(dst.data(), b.data(), b.size(), c0, c1, c2, &a2, &b2, &c2n);
        EXPECT_EQ(0, memcmp(dst.data(), b.data(), b.size())) << "copy corrupted data";
        EXPECT_EQ(a2, a1);
        EXPECT_EQ(b2, b1);
        EXPECT_EQ(c2n, c1n);
    }
}

static void naive_scan_stats(const char* s, size_t len, yep_text_stats* out) {
    memset(out, 0, sizeof(*out));
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x80) {
            out->nonascii = 1;
        } else if ((c < 0x20 && c != 9 && c != 10 && c != 13) || c == 0x7F) {
            out->bad_printable = 1;
        }
        switch (c) {
        case '\n':
            out->nl++;
            break;
        case ',':
            out->comma++;
            break;
        case '-':
            out->dash++;
            break;
        case ':':
            out->colon++;
            break;
        case '[':
            out->bracket++;
            break;
        case '{':
            out->brace++;
            break;
        case '"':
            out->dq++;
            break;
        case '\'':
            out->sq++;
            break;
        case '|':
            out->pipe++;
            break;
        case '&':
            out->amp++;
            break;
        default:
            break;
        }
    }
}

TEST(SimdText, ScanStats) {
    const yep_text_kernels* k = yep_text_active();
    for (const std::string& b : buffers()) {
        yep_text_stats got, want, ref;
        k->scan_stats(b.data(), b.size(), &got);
        naive_scan_stats(b.data(), b.size(), &want);
        yep_text_scan_stats_scalar(b.data(), b.size(), &ref);
        EXPECT_EQ(got.nl, want.nl);
        EXPECT_EQ(got.comma, want.comma);
        EXPECT_EQ(got.dash, want.dash);
        EXPECT_EQ(got.colon, want.colon);
        EXPECT_EQ(got.bracket, want.bracket);
        EXPECT_EQ(got.brace, want.brace);
        EXPECT_EQ(got.dq, want.dq);
        EXPECT_EQ(got.sq, want.sq);
        EXPECT_EQ(got.pipe, want.pipe);
        EXPECT_EQ(got.amp, want.amp);
        EXPECT_EQ(got.nonascii, want.nonascii);
        EXPECT_EQ(got.bad_printable, want.bad_printable);
        EXPECT_EQ(0, memcmp(&ref, &want, sizeof(want))) << "scalar reference diverges";
    }
    /* targeted shapes: every count char, controls, DEL, non-ASCII, empty */
    struct {
        const char* s;
        size_t nl, comma, dash, colon, bracket, brace, dq, sq, pipe, amp;
        int nonascii, bad;
    } cases[] = {
        {"", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {"\n,-:[]{}\"'|&", 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0},
        {"a\tb\nc\rd ok", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
        {"caf\xc3\xa9", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0},
        {"x\x01y\x02", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
        {"&v0 &v1 *v0", 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0},
    };
    for (const auto& c : cases) {
        yep_text_stats got;
        k->scan_stats(c.s, strlen(c.s), &got);
        EXPECT_EQ(got.nl, c.nl);
        EXPECT_EQ(got.comma, c.comma);
        EXPECT_EQ(got.dash, c.dash);
        EXPECT_EQ(got.colon, c.colon);
        EXPECT_EQ(got.bracket, c.bracket);
        EXPECT_EQ(got.brace, c.brace);
        EXPECT_EQ(got.dq, c.dq);
        EXPECT_EQ(got.sq, c.sq);
        EXPECT_EQ(got.pipe, c.pipe);
        EXPECT_EQ(got.amp, c.amp);
        EXPECT_EQ(got.nonascii, c.nonascii);
        EXPECT_EQ(got.bad_printable, c.bad);
    }
    /* The NEON kernel batches 64KB before draining its vertical u16
     * accumulators: pin the batch boundary exactness and dense counts
     * (every byte a count char — max per-lane accumulation). */
    for (size_t len : {65520u, 65535u, 65536u, 65551u, 65552u, 131072u, 131088u}) {
        std::string all(len, '\n');
        yep_text_stats got, want;
        k->scan_stats(all.data(), all.size(), &got);
        naive_scan_stats(all.data(), all.size(), &want);
        EXPECT_EQ(want.nl, len) << "naive broke on len=" << len;
        EXPECT_EQ(0, memcmp(&got, &want, sizeof(want))) << "all-newline len=" << len;

        std::string mix(len, '\0');
        static const char cc[] = "\n,-:[]{}\"'|&";
        for (size_t i = 0; i < len; i++) {
            mix[i] = cc[i % 10];
        }
        k->scan_stats(mix.data(), mix.size(), &got);
        naive_scan_stats(mix.data(), mix.size(), &want);
        EXPECT_EQ((len + 9) / 10, want.nl) << "naive broke on len=" << len;
        EXPECT_EQ(0, memcmp(&got, &want, sizeof(want))) << "dense-mix len=" << len;
    }
}

TEST(SimdText, QuoteScan) {
    const yep_text_kernels* k = yep_text_active();
    for (const std::string& b : buffers()) {
        for (char q : {'"', '\''}) {
            int want_esc = 0, got_esc = 0, got_esc2 = 0;
            ptrdiff_t want = naive_quote_scan(b.data(), b.size(), q, &want_esc);
            ptrdiff_t got = k->quote_scan(b.data(), b.size(), q, &got_esc);
            EXPECT_EQ(got, want) << "len=" << b.size() << " q=" << q;
            EXPECT_EQ(got_esc, want_esc);
            ptrdiff_t got2 = yep_text_quote_scan_scalar(b.data(), b.size(), q, &got_esc2);
            EXPECT_EQ(got2, want);
            EXPECT_EQ(got_esc2, want_esc);
        }
    }
}

TEST(SimdText, QuoteScanSemantics) {
    const yep_text_kernels* k = yep_text_active();
    int esc = -1;
    /* content after opening quote: abc"def */
    EXPECT_EQ(k->quote_scan("abc\"def", 7, '"', &esc), 3);
    EXPECT_EQ(esc, 0);
    /* escaped quote: ab\"c then real " */
    EXPECT_EQ(k->quote_scan("ab\\\"c\"", 6, '"', &esc), 5);
    EXPECT_EQ(esc, 1);
    /* escaped backslash then close */
    EXPECT_EQ(k->quote_scan("a\\\\\"", 4, '"', &esc), 3);
    EXPECT_EQ(esc, 1);
    /* unterminated */
    EXPECT_EQ(k->quote_scan("abc", 3, '"', &esc), -1);
    EXPECT_EQ(esc, 0);
    /* trailing lone backslash */
    EXPECT_EQ(k->quote_scan("abc\\", 4, '"', &esc), -1);
    EXPECT_EQ(esc, 1);
}

TEST(SimdText, QuoteScanBoundaryEscapeExactBuffer) {
    /* the nightly fuzz_parse crasher (2026-10-08): quote_scan's AVX2
     * tail delegation computed len - i with i > len when an escape sat
     * at the last byte, handing the scalar kernel a huge length.
     * Exact-size heap buffers (no NUL slack) so ASAN builds see any
     * read past the end on every ISA. */
    const yep_text_kernels* k = yep_text_active();
    for (size_t len : {31, 32, 33, 63, 64, 65, 96, 97}) {
        char* s = (char*)malloc(len);
        ASSERT_NE(s, nullptr) << "len=" << len;
        memset(s, 'a', len);
        s[len - 1] = '\\';
        int esc = 0;
        EXPECT_EQ(k->quote_scan(s, len, '"', &esc), -1) << "len=" << len;
        EXPECT_EQ(esc, 1) << "len=" << len;
        free(s);
    }
}

TEST(SimdText, QbcFind) {
    /* TODO.restructure/46: the JSON string-stop kernel. The
     * milestone-55 lesson applied: every stop byte alone at EVERY
     * lane position (including deep past chunk boundaries), mixed
     * stops, and pure non-stop runs — active() vs scalar vs naive. */
    const yep_text_kernels* k = yep_text_active();
    auto naive = [](const char* s, size_t len) -> ptrdiff_t {
        for (size_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c == '"' || c == '\\' || c < 0x20)
                return (ptrdiff_t)i;
        }
        return -1;
    };
    /* every stop byte alone at every offset (0..71), padded */
    for (int c : {0x00, 0x01, 0x09, 0x0A, 0x1F, (int)'"', (int)'\\'}) {
        for (size_t pos = 0; pos < 72; pos++) {
            std::string b(72, 'x');
            b[pos] = (char)c;
            EXPECT_EQ(k->qbc_find(b.data(), b.size()), (ptrdiff_t)pos)
                << "c=" << c << " pos=" << pos;
            EXPECT_EQ(yep_text_qbc_find_scalar(b.data(), b.size()), (ptrdiff_t)pos);
            EXPECT_EQ(naive(b.data(), b.size()), (ptrdiff_t)pos);
        }
    }
    /* non-stop bytes never hit (incl. DEL 0x7F — legal in JSON) */
    for (int c : {(int)'a', (int)' ', 0x7F, 0x80, 0xFF}) {
        std::string b(100, (char)c);
        EXPECT_EQ(k->qbc_find(b.data(), b.size()), (ptrdiff_t)-1) << "c=" << c;
    }
    /* exactly at chunk boundaries (31/32, 15/16) and one past */
    for (size_t pos : {(size_t)15, (size_t)16, (size_t)31, (size_t)32, (size_t)47, (size_t)48,
                       (size_t)63, (size_t)64}) {
        for (int c : {0x0A, (int)'"', (int)'\\'}) {
            std::string b(80, 'x');
            b[pos] = (char)c;
            EXPECT_EQ(k->qbc_find(b.data(), b.size()), (ptrdiff_t)pos)
                << "c=" << c << " pos=" << pos;
        }
    }
    /* all-prefix sweep: a stop at pos, every length >= pos+1 */
    for (size_t pos = 0; pos < 70; pos++) {
        std::string b(70, 'x');
        b[pos] = '\\';
        for (size_t l = 0; l <= 70; l++) {
            ptrdiff_t want = (ptrdiff_t)pos < (ptrdiff_t)l ? (ptrdiff_t)pos : (ptrdiff_t)-1;
            EXPECT_EQ(k->qbc_find(b.data(), l), want) << "pos=" << pos << " len=" << l;
            EXPECT_EQ(yep_text_qbc_find_scalar(b.data(), l), want);
        }
    }
    /* randomized mixed corpus vs naive (deterministic) */
    std::mt19937 rng(46);
    for (int t = 0; t < 500; t++) {
        size_t len = rng() % 200;
        std::string b(len, '\0');
        for (size_t i = 0; i < len; i++) {
            unsigned char c = rng() % 256;
            if (c >= 0x20 && c != '"' && c != '\\')
                c = 'a' + (rng() % 26);
            b[i] = (char)c;
        }
        EXPECT_EQ(k->qbc_find(b.data(), b.size()), naive(b.data(), b.size()));
        EXPECT_EQ(yep_text_qbc_find_scalar(b.data(), b.size()), naive(b.data(), b.size()));
    }
}

TEST(SimdText, JsonStrFind) {
    /* #2016: the JSON string-arm stop kernel — qbc_find's classes
     * ('"', '\\', C0) plus the optional high-byte stop (reject_high=1).
     * Every stop byte alone at every lane position, high bytes that
     * only reject under reject_high, chunk boundaries, an all-prefix
     * sweep, and a randomized mixed corpus — active() vs scalar vs
     * naive, on both reject_high settings. */
    const yep_text_kernels* k = yep_text_active();
    auto naive = [](const char* s, size_t len, int reject_high) -> ptrdiff_t {
        for (size_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c == '"' || c == '\\' || c < 0x20 || (reject_high && c >= 0x80))
                return (ptrdiff_t)i;
        }
        return -1;
    };
    for (int low = 0; low < 2; low++) {
        for (int c : {0x00, 0x01, 0x09, 0x0A, 0x1F, (int)'"', (int)'\\', 0x80, 0xC3, 0xFF}) {
            for (size_t pos = 0; pos < 72; pos++) {
                std::string b(72, 'x');
                b[pos] = (char)c;
                ptrdiff_t want = naive(b.data(), b.size(), low);
                EXPECT_EQ(k->json_str_find(b.data(), b.size(), low), want)
                    << "c=" << c << " pos=" << pos << " reject_high=" << low;
                EXPECT_EQ(yep_text_json_str_find_scalar(b.data(), b.size(), low), want);
            }
        }
        /* non-stop bytes never hit (DEL 0x7F is legal in JSON on both
         * settings; high bytes are legal when reject_high == 0) */
        for (int c : {(int)'a', (int)' ', 0x7F, 0x80, 0xFF}) {
            std::string b(100, (char)c);
            ptrdiff_t want = (low == 1 && (c == 0x80 || c == 0xFF)) ? 0 : -1;
            EXPECT_EQ(k->json_str_find(b.data(), b.size(), low), want)
                << "c=" << c << " reject_high=" << low;
        }
        /* exactly at chunk boundaries (15/16, 31/32, 47/48, 63/64) — both
         * the vector chunks and the scalar tail own a hit there */
        for (size_t pos : {(size_t)15, (size_t)16, (size_t)31, (size_t)32, (size_t)47, (size_t)48,
                           (size_t)63, (size_t)64}) {
            for (int c : {0x0A, (int)'"', (int)'\\', 0xE2}) {
                std::string b(80, 'x');
                b[pos] = (char)c;
                EXPECT_EQ(k->json_str_find(b.data(), b.size(), low), naive(b.data(), b.size(), low))
                    << "c=" << c << " pos=" << pos << " reject_high=" << low;
            }
        }
        /* all-prefix sweep: a stop at pos, every length 0..pos+1 */
        for (size_t pos = 0; pos < 70; pos++) {
            std::string b(70, 'x');
            b[pos] = (char)(pos % 3 == 0 ? 0xC3 : (pos % 3 == 1 ? '"' : 0x07));
            for (size_t l = 0; l <= 70; l++) {
                ptrdiff_t want = naive(b.data(), l, low);
                EXPECT_EQ(k->json_str_find(b.data(), l, low), want)
                    << "pos=" << pos << " len=" << l << " reject_high=" << low;
                EXPECT_EQ(yep_text_json_str_find_scalar(b.data(), l, low), want);
            }
        }
        std::mt19937 rng(2016);
        for (int t = 0; t < 500; t++) {
            size_t len = rng() % 200;
            std::string b(len, '\0');
            for (size_t i = 0; i < len; i++) {
                unsigned char c = rng() % 256;
                if (c >= 0x20 && c < 0x80 && c != '"' && c != '\\')
                    c = 'a' + (rng() % 26);
                b[i] = (char)c;
            }
            EXPECT_EQ(k->json_str_find(b.data(), b.size(), low), naive(b.data(), b.size(), low));
            EXPECT_EQ(yep_text_json_str_find_scalar(b.data(), b.size(), low),
                      naive(b.data(), b.size(), low));
        }
    }
}

TEST(SimdText, StopsetFind) {
    const yep_text_kernels* k = yep_text_active();
    /* the set MUST contain bytes that actually OCCUR in the probe
     * buffers at every lane position — a set of rare bytes once let a
     * broken vector path pass (the probes never hit in full chunks) */
    unsigned char set[32];
    yep_stopset_clear(set);
    for (unsigned char c : {':', ',', '[', ']', '{', '}', '\n', 'a', 'e', 'x', '0', ' '}) {
        yep_stopset_add(set, c);
    }
    yep_stopset ss;
    yep_stopset_init(&ss, set);
    for (const std::string& b : buffers()) {
        ptrdiff_t want = naive_stopset_find(b.data(), b.size(), set);
        EXPECT_EQ(k->stopset_find(&ss, b.data(), b.size()), want);
        EXPECT_EQ(yep_text_stopset_find_scalar(&ss, b.data(), b.size()), want);
    }
    /* every prefix length: the first hit must track the span's edge */
    const std::string probe = "base: &b\n  x: 1\nsame: *b\n";
    for (size_t L = 0; L <= probe.size(); L++) {
        EXPECT_EQ(k->stopset_find(&ss, probe.data(), L), naive_stopset_find(probe.data(), L, set))
            << "len=" << L;
    }
    /* all 256 bytes as single probes, alone and embedded past lane 15 */
    for (unsigned c = 0; c < 256; c++) {
        unsigned char one[2] = {(unsigned char)c, 'z'};
        unsigned char late[18] = {'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  'q',
                                  (unsigned char)c,
                                  'z'};
        EXPECT_EQ(k->stopset_find(&ss, (const char*)one, 2),
                  naive_stopset_find((const char*)one, 2, set))
            << "byte " << c;
        EXPECT_EQ(k->stopset_find(&ss, (const char*)late, 18),
                  naive_stopset_find((const char*)late, 18, set))
            << "byte " << c << " late";
    }
    /* Empty set never matches (groups == 0 takes the scalar walk). */
    unsigned char none[32] = {0};
    yep_stopset ss_none;
    yep_stopset_init(&ss_none, none);
    EXPECT_EQ(k->stopset_find(&ss_none, "abc", 3), -1);
}

TEST(SimdText, LineFacts) {
    const yep_text_kernels* k = yep_text_active();
    auto naive = [](const char* p, size_t len, size_t pos, yep_line_facts* out) {
        size_t i = pos;
        while (i < len && p[i] != '\n' && p[i] != '\r')
            i++;
        out->end = (uint32_t)i;
        size_t j = pos;
        while (j < i && p[j] == ' ')
            j++;
        out->indent = (uint32_t)j;
        out->stop_set = 0;
        out->stop = out->end;
        out->stop2 = out->end;
        out->flags = 0;
        for (size_t x = j; x < i; x++) {
            char c = p[x];
            if (c == '\n' || c == '\r' || c == '#' || c == ':') {
                out->stop = (uint32_t)x;
                out->stop_set = 1;
                for (size_t y = x + 1; y < i; y++) {
                    if (p[y] == '#' || p[y] == ':') {
                        out->stop2 = (uint32_t)y;
                        out->flags |= YEP_FACTS_STOP2;
                        break;
                    }
                }
                break;
            }
        }
        for (size_t x = pos; x < i; x++) {
            if ((unsigned char)p[x] & 0x80) {
                out->flags |= YEP_FACTS_HIGH;
                break;
            }
        }
    };
    auto eq = [](const yep_line_facts& a, const yep_line_facts& b) {
        return a.end == b.end && a.indent == b.indent && a.stop == b.stop &&
               a.stop_set == b.stop_set && a.stop2 == b.stop2 && a.flags == b.flags;
    };
    const std::string probes[] = {
        "",
        "a",
        "key: value",
        "  indented: v",
        "spaces   then   :  v",
        ":x: v",
        "interior:colon: v",
        "a: b: c",
        "a # comment",
        "#lead",
        "value to eol",
        "  ",
        "  \t  x: 1",
        "k:v",
        "key:",
        ":-",
        "- item",
        "\n",
        "a\r\nb",
        "long key with spaces and more words: v",
        std::string(40, ' ') + "deep: 1",
        std::string("padpad") + std::string(20, ' ') + "x: y",
        /* consecutive stops in one 8-byte SWAR chunk (the stop2 mask) */
        "a: b: c#d",
        /* a stop in a vector chunk with the second and third stops in the
         * tail: the tail's FIRST stop is the line's second */
        std::string("x:") + std::string(130, 'a') + ":" + std::string(6, 'a') + "#\n",
        /* a stop-less ASCII line > 128 bytes followed by a non-ASCII line:
         * the next line's high byte must not reach this line's HIGH flag */
        std::string(140, 'a') + "\n" + std::string(10, 'b') + "\xc3\xa9" + "c\n",
        /* a non-ASCII line itself (HIGH set, byte inside [pos, end)) */
        "k\xc3\xa9y: v\n",
    };
    for (const std::string& pr : probes) {
        for (size_t L = 0; L <= pr.size(); L++) {
            yep_line_facts a, b, c;
            k->line_facts(pr.data(), L, 0, &a);
            naive(pr.data(), L, 0, &b);
            yep_text_line_facts_scalar(pr.data(), L, 0, &c);
            EXPECT_TRUE(eq(a, b)) << "kernel vs naive len=" << L;
            EXPECT_TRUE(eq(a, c)) << "kernel vs scalar len=" << L;
            EXPECT_TRUE(eq(c, b)) << "scalar vs naive len=" << L;
        }
    }
    /* from a nonzero pos (mid-line entries) */
    const std::string m = "xx\n  key: val\nnext";
    for (size_t pos = 0; pos < m.size(); pos++) {
        yep_line_facts a, b;
        k->line_facts(m.data(), m.size(), pos, &a);
        naive(m.data(), m.size(), pos, &b);
        EXPECT_TRUE(eq(a, b)) << "pos=" << pos;
    }
    /* random buffers, every pos */
    std::mt19937_64 rng(0xFAC75);
    for (int t = 0; t < 100; t++) {
        std::string b(rng() % 400 + 1, ' ');
        for (auto& ch : b) {
            unsigned r = (unsigned)(rng() % 11);
            ch = r == 0   ? '\n'
                 : r == 1 ? ' '
                 : r == 2 ? ':'
                 : r == 3 ? '#'
                 : r == 4 ? '\t'
                 : r == 5 ? 'a'
                 : r == 6 ? '\r'
                 : r == 7 ? '!' /* 0x21 ^ ' ' = 0x01: the SWAR borrow-chain case */
                 : r == 8 ? (char)(0xc0 | (rng() & 0x3f)) /* a multibyte lead: the HIGH flag */
                          : 'z';
        }
        for (size_t pos = 0; pos < b.size(); pos += 7) {
            yep_line_facts x, y, z;
            k->line_facts(b.data(), b.size(), pos, &x);
            naive(b.data(), b.size(), pos, &y);
            yep_text_line_facts_scalar(b.data(), b.size(), pos, &z);
            EXPECT_TRUE(eq(x, y)) << "random t=" << t << " pos=" << pos;
            EXPECT_TRUE(eq(z, y)) << "random scalar t=" << t << " pos=" << pos;
        }
    }
}

static int naive_gate_safe(const unsigned char* s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned char c = s[i];
        if (!((c >= 0x20 && c <= 0x7E) || c == 0x09 || c == 0x0A || c == 0x0D)) {
            return 1;
        }
    }
    return 0;
}

static bool chunk_masks_eq(const yep_chunk_masks& a, const yep_chunk_masks& b) {
    return a.quote == b.quote && a.bs == b.bs && a.structurals == b.structurals &&
           a.valstart == b.valstart && a.c0 == b.c0 && a.valid == b.valid;
}

static yep_chunk_masks naive_json_chunk(const char* p, size_t n) {
    yep_chunk_masks m = {0, 0, 0, 0, 0, 0};
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        uint32_t bit = 1u << i;
        m.valid |= bit;
        if (c == '"') {
            m.quote |= bit;
        } else if (c == '\\') {
            m.bs |= bit;
        } else if (c == '{' || c == '}' || c == '[' || c == ']' || c == ',' || c == ':') {
            m.structurals |= bit;
        } else if (c == '-' || (c >= '0' && c <= '9') || c == 't' || c == 'f' || c == 'n') {
            m.valstart |= bit;
        } else if (c < 0x20) {
            m.c0 |= bit;
        }
    }
    return m;
}

TEST(SimdText, GateScan) {
    const yep_text_kernels* k = yep_text_active();
    /* the gate bytes that distinguish the vector masks: TAB/LF/CR are
     * ALLOWED (both shipped kernels got this wrong in different ways —
     * one OR'd ~allow in, one ANDed allow with zero), 0x1F is a
     * violation (the <0x1F bound missed it), DEL and >=0x80 rule */
    const std::string probes[] = {
        "",
        "plain text 123",
        "\t\n\r",
        "a\tb\nc\rd",
        "with 0x1f: \x1f",
        "del: \x7F",
        "utf8: \xC3\xA9",
        std::string("nul: ") + char(0),
        "mixed \x1F then \xC3\xA9",
        "line\nwith\ttabs\r",
        std::string("\x1F") + "bad\n",
    };
    for (const std::string& p : probes) {
        EXPECT_EQ(k->gate_scan(p.data(), p.size()),
                  naive_gate_safe((const unsigned char*)p.data(), p.size()))
            << "probe len " << p.size();
        EXPECT_EQ(yep_text_gate_scan_scalar(p.data(), p.size()),
                  naive_gate_safe((const unsigned char*)p.data(), p.size()))
            << "scalar probe len " << p.size();
    }
    /* every prefix length: a clean line must stay clean at any cut,
     * a dirty one must stay dirty */
    const std::string clean = "key: value 123\nnext: line\n";
    const std::string dirty = std::string("key: value\n\x1F") + "bad\n";
    const size_t dirty_at = 11; /* index of the 0x1F */
    for (size_t L = 0; L <= clean.size(); L++) {
        EXPECT_EQ(k->gate_scan(clean.data(), L), 0) << "clean len=" << L;
    }
    for (size_t L = 0; L <= dirty.size(); L++) {
        EXPECT_EQ(k->gate_scan(dirty.data(), L), L > dirty_at ? 1 : 0) << "dirty len=" << L;
    }
    /* random buffers vs naive */
    std::mt19937_64 rng(0xDA7E);
    for (int t = 0; t < 200; t++) {
        std::string b(rng() % 300, ' ');
        for (auto& c : b) {
            c = (char)(rng() % 256);
        }
        EXPECT_EQ(k->gate_scan(b.data(), b.size()),
                  naive_gate_safe((const unsigned char*)b.data(), b.size()))
            << "random t=" << t;
    }
}

TEST(SimdText, ChunkClassify) {
    const yep_text_kernels* k = yep_text_active();
    /* the class bytes plus the boundary probes: 0x20 is NOT c0,
     * 0x1F is, and every >=0x80 byte must stay unclassified (the
     * unsigned-vs-signed compare trap — a signed < would flag UTF-8).
     * High bytes as plain signed constants (0x80=-128, 0xC3=-61,
     * 0xFF=-1): MSVC C4310 flags narrowing constant casts. */
    const char probes[] = {'"', '\\', '{',   '}',  '[',    ']', ',',        ':',       'a',
                           ' ', '\0', '\x1', '\n', '\x1F', ' ', '\x7F',     '0',       '5',
                           '9', '-',  't',   'f',  'n',    'x', (char)-128, (char)-61, (char)-1};
    for (char pc : probes) {
        /* the probe byte at EVERY position of a full chunk */
        for (size_t at = 0; at < 32; at++) {
            std::string chunk(32, 'a');
            chunk[at] = pc;
            yep_chunk_masks want = naive_json_chunk(chunk.data(), chunk.size());
            EXPECT_TRUE(chunk_masks_eq(k->json_chunk(chunk.data(), chunk.size()), want))
                << "probe byte " << (int)(unsigned char)pc << " at " << at;
            EXPECT_TRUE(
                chunk_masks_eq(yep_text_json_chunk_scalar(chunk.data(), chunk.size()), want))
                << "scalar probe byte " << (int)(unsigned char)pc << " at " << at;
        }
        /* all-probe chunks (dense class pressure) */
        std::string dense(32, pc);
        yep_chunk_masks want = naive_json_chunk(dense.data(), dense.size());
        EXPECT_TRUE(chunk_masks_eq(k->json_chunk(dense.data(), dense.size()), want))
            << "dense probe byte " << (int)(unsigned char)pc;
    }
    /* every prefix length of a mixed buffer — tails included */
    const std::string mixed = "{\"k\\\\ey\": [1,-2.5e3],\"n\":true}\t\n \x01\x7F\xC3\xA9";
    for (size_t L = 0; L <= 32 && L <= mixed.size(); L++) {
        yep_chunk_masks want = naive_json_chunk(mixed.data(), L);
        EXPECT_TRUE(chunk_masks_eq(k->json_chunk(mixed.data(), L), want)) << "prefix len=" << L;
        EXPECT_TRUE(chunk_masks_eq(yep_text_json_chunk_scalar(mixed.data(), L), want))
            << "scalar prefix len=" << L;
    }
    /* random chunks over both alphabets, deterministic */
    std::mt19937_64 rng(0x50ACE);
    const std::string jalpha = "\"\\{}[],:ab01 \t\n\x01\x1F\x7F\x80\xC3\xA9";
    for (int t = 0; t < 2000; t++) {
        size_t n = (size_t)(rng() % 33);
        bool jsonish = (rng() & 1) != 0;
        std::string c(n, '\0');
        for (size_t i = 0; i < n; i++) {
            c[i] = jsonish ? jalpha[rng() % jalpha.size()] : (char)(rng() % 256);
        }
        yep_chunk_masks want = naive_json_chunk(c.data(), n);
        EXPECT_TRUE(chunk_masks_eq(k->json_chunk(c.data(), n), want))
            << "random t=" << t << " n=" << n;
        EXPECT_TRUE(chunk_masks_eq(yep_text_json_chunk_scalar(c.data(), n), want))
            << "scalar random t=" << t << " n=" << n;
    }
}

/* naive stage-1: an independent byte-machine formulation of the
 * structural-indexer contract — operators and string open quotes only
 * (escape parity: the escape mask suppresses quotes alone, so an
 * escaped operator still emits and \\ pairs cancel); unterminated
 * string = reject */
static std::vector<uint32_t> naive_stage1(const char* p, size_t len, int* ok) {
    std::vector<uint32_t> out;
    bool in_str = false, esc = false;
    *ok = 1;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        bool is_op = c == '{' || c == '}' || c == '[' || c == ']' || c == ',' || c == ':';
        if (esc) {
            esc = false;
            if (!in_str && is_op) {
                out.push_back((uint32_t)i);
            }
            continue;
        }
        if (c == '\\') {
            esc = true;
            continue;
        }
        if (in_str) {
            if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (is_op) {
            out.push_back((uint32_t)i);
        } else if (c == '"') {
            out.push_back((uint32_t)i);
            in_str = true;
        }
    }
    *ok = in_str ? 0 : 1;
    return out;
}

static void expect_stage1_eq(const char* p, size_t len) {
    static uint32_t a[8192], b[8192];
    ASSERT_LE(len, (size_t)8000);
    int ok_a = -1, ok_b = -1;
    size_t na = 0, nb = 0;
    int want = -1;
    std::vector<uint32_t> want_idx = naive_stage1(p, len, &want);
    unsigned fa = 0, fb = 0;
    ok_a = yep_text_active()->json_stage1(p, len, a, &na, &fa);
    ok_b = yep_json_stage1_scalar(p, len, b, &nb, &fb);
    ASSERT_EQ(fa, fb) << "flag divergence buf=[" << std::string(p, len) << "]";
    ASSERT_EQ(ok_a, want);
    ASSERT_EQ(ok_b, want);
    ASSERT_EQ(na, want_idx.size()) << "active count buf=[" << std::string(p, len) << "]";
    ASSERT_EQ(nb, want_idx.size()) << "scalar count";
    for (size_t i = 0; i < want_idx.size(); i++) {
        ASSERT_EQ(a[i], want_idx[i]) << "active at " << i;
        ASSERT_EQ(b[i], want_idx[i]) << "scalar at " << i;
    }
}

static const char* long_x_run() {
    static const std::string x(40, 'x');
    return x.c_str();
}

TEST(SimdText, JsonStage1) {
    const char* probes[] = {
        "",
        "[1, 2.5, \"k\", true, false, null]",
        "{\"a\": {\"b\": [1, 2]}, \"c\": \"x\"}",
        "[\"a\\\"b\", \"c\\\\d\", \"e\\n\"]",
        "[1 2]",
        "[1 a]",
        "[\t1]",
        "a\"b\"",
        "\\\\ \"x\"",
        "[,\",\",,,,]",
        "[\"unterminated",
        "\"\\\"",
        "0123abcdEFG ,-:",
        long_x_run(), /* a static buffer: a temporary would dangle */
    };
    for (const char* s : probes) {
        ASSERT_NO_FATAL_FAILURE(expect_stage1_eq(s, strlen(s))) << s;
    }
    /* every length around the 64B seams, mixed content */
    for (size_t L = 0; L <= 200; L++) {
        std::string s(L, '\0');
        const char* alpha = "[]{}:, \"\\t123abcXYZ"; // deliberate tab escape forms below
        static const char mix[] = "\\\\[]{}:\", \"a\\\"b\\n\\\\c\", 1.5e3, [";
        for (size_t i = 0; i < L; i++) {
            s[i] = (i % 3 == 0) ? mix[i % (sizeof(mix) - 1)]
                                : ((unsigned char*)alpha)[(i * 7 + L) % 16];
        }
        ASSERT_NO_FATAL_FAILURE(expect_stage1_eq(s.data(), s.size())) << "L=" << L;
    }
    /* random two-alphabet fuzz */
    std::mt19937_64 rng(0x57A6E1);
    const std::string jalpha = "\\\\[]{}:\", \"0189tfn-\\\"x\t\n";
    for (int t = 0; t < 3000; t++) {
        size_t n = (size_t)(rng() % 400);
        std::string s(n, '\0');
        for (size_t i = 0; i < n; i++) {
            s[i] = (rng() & 1) ? jalpha[rng() % jalpha.size()] : (char)(rng() % 256);
        }
        ASSERT_NO_FATAL_FAILURE(expect_stage1_eq(s.data(), s.size())) << "t=" << t << " n=" << n;
    }
}

/* Every compiled slot this host can execute: scalar always, plus the
 * ISA tables the CPUID + OS-state detection admits (so an AVX-512 host
 * runs all three; an AVX2-only host runs two). */
static std::vector<const yep_text_kernels*> runnable_slots() {
    std::vector<const yep_text_kernels*> slots;
    slots.push_back(&yep_text_kernels_scalar);
#if defined(YEP_ARCH_X86) || defined(YEP_ARCH_AARCH64)
    const yep_cpu_features cpu = yep_cpu_detect();
#endif
#if defined(YEP_ARCH_X86)
    if (cpu.avx2) {
        slots.push_back(&yep_text_kernels_avx2);
    }
    if (cpu.avx512) {
        slots.push_back(&yep_text_kernels_avx512);
    }
#elif defined(YEP_ARCH_AARCH64)
    if (cpu.neon) {
        slots.push_back(&yep_text_kernels_neon);
    }
#endif
    return slots;
}

TEST(SimdText, EveryRunnableSlotMatchesScalar) {
    /* The dispatch seam picks ONE table; every compiled slot the host
     * can execute must answer byte-identically on every kernel — the
     * route law across tables, not just the pick. The scalar table's
     * own parity with the naive references is the dedicated tests'
     * job; this test anchors each vector slot to it over a shared
     * corpus. */
    const std::vector<const yep_text_kernels*> slots = runnable_slots();
    ASSERT_GE(slots.size(), 1u);
    const yep_text_kernels* ref = &yep_text_kernels_scalar;

    unsigned char set[32];
    yep_stopset_clear(set);
    for (unsigned char c : {':', ',', '[', ']', '{', '}', '\n', 'a', 'e', 'x', '0', ' '}) {
        yep_stopset_add(set, c);
    }
    yep_stopset ss;
    yep_stopset_init(&ss, set);

    std::vector<std::string> corpus = buffers();
    std::mt19937_64 rng(0x512A11);
    for (int t = 0; t < 64; t++) {
        std::string b(rng() % 300, '\0');
        for (size_t i = 0; i < b.size(); i++) {
            unsigned r = (unsigned)(rng() % 8);
            b[i] = r == 0   ? '"'
                   : r == 1 ? '\\'
                   : r == 2 ? '\''
                   : r == 3 ? '\n'
                   : r == 4 ? ':'
                   : r == 5 ? ' '
                            : (char)(rng() % 256);
        }
        corpus.push_back(b);
    }
    /* #1986 parity shapes: a >128-byte line whose second stop sits in the
     * final <16/32-byte tail (the vector chunks found the first stop, the
     * tail carries stop2), and a stop-less >128-byte ASCII line followed
     * by a non-ASCII line (a settled break must not sweep the next line's
     * bytes into YEP_FACTS_HIGH). */
    {
        std::string tail_stop(143, 'x');
        tail_stop[3] = ':';
        tail_stop[140] = ':';
        tail_stop[142] = '\n';
        corpus.push_back(tail_stop);
        std::string ascii_then_wide(150, 'a');
        ascii_then_wide += '\n';
        for (int i = 0; i < 6; i++) {
            ascii_then_wide += "caf\xC3\xA9 line\n";
        }
        corpus.push_back(ascii_then_wide);
    }

    for (const yep_text_kernels* k : slots) {
        for (const std::string& b : corpus) {
            const char* d = b.data();
            const size_t n = b.size();
            for (char c : {'x', ':', '"', '\\', '\0', (char)-1}) {
                EXPECT_EQ(k->find(d, n, c), ref->find(d, n, c));
                EXPECT_EQ(k->contains(d, n, c), ref->contains(d, n, c));
                EXPECT_EQ(k->count_char(d, n, c), ref->count_char(d, n, c));
                EXPECT_EQ(k->find_not(d, n, c), ref->find_not(d, n, c));
            }
            EXPECT_EQ(k->find3(d, n, ':', '"', '\''), ref->find3(d, n, ':', '"', '\''));
            EXPECT_EQ(k->find3(d, n, 'a', 'b', 'c'), ref->find3(d, n, 'a', 'b', 'c'));

            size_t a0, a1, a2, b0, b1, b2;
            k->count3(d, n, ':', '"', '\'', &a0, &a1, &a2);
            ref->count3(d, n, ':', '"', '\'', &b0, &b1, &b2);
            EXPECT_EQ(a0, b0);
            EXPECT_EQ(a1, b1);
            EXPECT_EQ(a2, b2);
            if (n > 0) {
                std::vector<char> da(n + 1), db(n + 1);
                k->copy_count3(da.data(), d, n, ':', '"', '\'', &a0, &a1, &a2);
                ref->copy_count3(db.data(), d, n, ':', '"', '\'', &b0, &b1, &b2);
                EXPECT_EQ(0, memcmp(da.data(), db.data(), n)) << "copy len=" << n;
                EXPECT_EQ(a0, b0);
                EXPECT_EQ(a1, b1);
                EXPECT_EQ(a2, b2);
            }
            for (char q : {'"', '\''}) {
                int ea = -1, eb = -1;
                EXPECT_EQ(k->quote_scan(d, n, q, &ea), ref->quote_scan(d, n, q, &eb));
                EXPECT_EQ(ea, eb);
            }
            EXPECT_EQ(k->stopset_find(&ss, d, n), ref->stopset_find(&ss, d, n));

            yep_text_stats sa, sb;
            k->scan_stats(d, n, &sa);
            ref->scan_stats(d, n, &sb);
            EXPECT_EQ(0, memcmp(&sa, &sb, sizeof(sa))) << "scan_stats len=" << n;
            EXPECT_EQ(k->qbc_find(d, n), ref->qbc_find(d, n));
            EXPECT_EQ(k->json_str_find(d, n, 0), ref->json_str_find(d, n, 0));
            EXPECT_EQ(k->json_str_find(d, n, 1), ref->json_str_find(d, n, 1));
            EXPECT_EQ(k->gate_scan(d, n), ref->gate_scan(d, n));
            for (size_t pos = 0; pos <= n; pos += 13) {
                yep_line_facts la, lb;
                k->line_facts(d, n, pos, &la);
                ref->line_facts(d, n, pos, &lb);
                EXPECT_EQ(la.end, lb.end) << "line_facts len=" << n << " pos=" << pos;
                EXPECT_EQ(la.indent, lb.indent) << "line_facts len=" << n << " pos=" << pos;
                EXPECT_EQ(la.stop, lb.stop) << "line_facts len=" << n << " pos=" << pos;
                EXPECT_EQ(la.stop_set, lb.stop_set) << "line_facts len=" << n << " pos=" << pos;
                EXPECT_EQ(la.stop2, lb.stop2) << "line_facts len=" << n << " pos=" << pos;
                EXPECT_EQ(la.flags, lb.flags) << "line_facts len=" << n << " pos=" << pos;
            }
            for (size_t L = 0; L <= 32 && L <= n; L++) {
                EXPECT_TRUE(chunk_masks_eq(k->json_chunk(d, L), ref->json_chunk(d, L)))
                    << "json_chunk L=" << L;
            }
            std::vector<uint32_t> ia(n + 2), ib(n + 2);
            size_t na = 0, nb = 0;
            unsigned fa = 0, fb = 0;
            int oka = k->json_stage1(d, n, ia.data(), &na, &fa);
            int okb = ref->json_stage1(d, n, ib.data(), &nb, &fb);
            EXPECT_EQ(oka, okb);
            EXPECT_EQ(na, nb);
            EXPECT_EQ(fa, fb);
            for (size_t i = 0; i < na && i < nb; i++) {
                EXPECT_EQ(ia[i], ib[i]) << "stage1 idx " << i;
            }
            std::vector<struct yep_s1_block> ba(n / 64 + 2), bb(n / 64 + 2);
            size_t nba = 0, nbb = 0;
            fa = fb = 0;
            oka = k->json_stage1_masks(d, n, ba.data(), &nba, &fa);
            okb = ref->json_stage1_masks(d, n, bb.data(), &nbb, &fb);
            EXPECT_EQ(oka, okb);
            EXPECT_EQ(nba, nbb);
            EXPECT_EQ(fa, fb);
            for (size_t i = 0; i < nba && i < nbb; i++) {
                EXPECT_EQ(ba[i].q, bb[i].q);
                EXPECT_EQ(ba[i].bs, bb[i].bs);
                EXPECT_EQ(ba[i].op, bb[i].op);
                EXPECT_EQ(ba[i].c0, bb[i].c0);
                EXPECT_EQ(ba[i].tokens, bb[i].tokens);
            }
        }
    }
}

TEST(SimdText, Count3PerfSmoke) {
    /* Informational, NOT a gate: on shared CI runners the compiler
     * auto-vectorizes the scalar reference hard enough that the ratio
     * flirts with any threshold — correctness is the differential suite's
     * job; performance gates belong to the benchmark harness (item 18).
     * The ratio lands in the test XML via RecordProperty and in the log. */
    const yep_text_kernels* k = yep_text_active();
    std::string buf(64 * 1024, 'a');
    std::mt19937 rng(7);
    for (size_t i = 0; i < buf.size(); i++) {
        if (rng() % 8 == 0) {
            buf[i] = ':';
        } else if (rng() % 16 == 0) {
            buf[i] = '"';
        }
    }

    size_t a, b, c;
    auto t0 = std::chrono::steady_clock::now();
    for (int r = 0; r < 64; r++) {
        k->count3(buf.data(), buf.size(), ':', '"', '\'', &a, &b, &c);
    }
    auto t1 = std::chrono::steady_clock::now();
    for (int r = 0; r < 64; r++) {
        yep_text_count3_scalar(buf.data(), buf.size(), ':', '"', '\'', &a, &b, &c);
    }
    auto t2 = std::chrono::steady_clock::now();

    double simd_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double scalar_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
    double ratio = scalar_ms / simd_ms;
    RecordProperty("simd_ms", simd_ms);
    RecordProperty("scalar_ms", scalar_ms);
    RecordProperty("ratio", ratio);
    printf("[ perf ] active count3 %.3fx vs scalar (%.2fms vs %.2fms)\n", ratio, simd_ms,
           scalar_ms);
    SUCCEED() << "count3 ratio " << ratio << "x (informational)";
}

TEST(SimdText, CopyCount3RejectsNullTail) {
    /* count-only callers hand len 0 with a NULL dst: forming dst+0 is
     * UB even though nothing is dereferenced. The AVX2 tail guarded
     * the scalar callee like NEON always had (the audit's item 8). */
    const yep_text_kernels* k = yep_text_active();
    size_t n0 = 7, n1 = 7, n2 = 7;
    k->copy_count3(NULL, "x", 0, ':', '"', '\'', &n0, &n1, &n2);
    EXPECT_EQ(n0, 0u);
    EXPECT_EQ(n1, 0u);
    EXPECT_EQ(n2, 0u);
}
