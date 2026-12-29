/* simd_text_avx512.c — AVX-512BW/VL kernels (issue #1981).
 *
 * Compiled with -mavx512f -mavx512bw -mavx512vl -mpopcnt on x86
 * (src/CMakeLists.txt); MSVC exposes the AVX-512 intrinsics with no
 * /arch switch. 64-byte chunk processing with scalar tails: reads never
 * pass len. Mask registers carry the byte-class verdicts (VPCMP and VPTESTMB
 * -> __mmask64, no movemask round-trip); the differential suite proves
 * equivalence with the scalar reference on every slot.
 *
 * The table mirrors the AVX2 one member for member — same scalar
 * declines (stopset classes > 2 groups, partial json chunks, tails) so
 * the two vector tables differ only in width and mask plumbing.
 */

#include "port.h" /* defines YEP_ARCH_* — must precede the guard below */

#if defined(YEP_ARCH_X86)

#include <immintrin.h>
#include <stdint.h>
#include <string.h>

#include "simd_text.h"

#define YEP_AVX512_CHUNK 64

static inline __m512i yep_avx512_load(const char* p) {
    return _mm512_loadu_si512((const void*)p);
}

static inline uint64_t yep_avx512_eq_mask_v(__m512i v, char c) {
    return (uint64_t)_mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(c));
}

static inline uint64_t yep_avx512_eq_mask(const char* p, char c) {
    return yep_avx512_eq_mask_v(yep_avx512_load(p), c);
}

static int yep_avx512_contains(const char* s, size_t len, char c) {
    size_t i = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        if (yep_avx512_eq_mask(s + i, c) != 0) {
            return 1;
        }
    }
    return yep_text_contains_scalar(s + i, len - i, c);
}

static ptrdiff_t yep_avx512_find(const char* s, size_t len, char c) {
    size_t i = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        uint64_t m = yep_avx512_eq_mask(s + i, c);
        if (m != 0) {
            return (ptrdiff_t)(i + (size_t)yep_ctz64(m));
        }
    }
    ptrdiff_t tail = yep_text_find_scalar(s + i, len - i, c);
    return tail < 0 ? -1 : (ptrdiff_t)i + tail;
}

static size_t yep_avx512_count(const char* s, size_t len, char c) {
    size_t n = 0, i = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        n += (size_t)yep_popcount64(yep_avx512_eq_mask(s + i, c));
    }
    return n + yep_text_count_char_scalar(s + i, len - i, c);
}

static void yep_avx512_count3(const char* s, size_t len, char c0, char c1, char c2, size_t* n0,
                              size_t* n1, size_t* n2) {
    size_t a = 0, b = 0, d = 0, i = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        __m512i v = yep_avx512_load(s + i);
        a += (size_t)yep_popcount64(yep_avx512_eq_mask_v(v, c0));
        b += (size_t)yep_popcount64(yep_avx512_eq_mask_v(v, c1));
        d += (size_t)yep_popcount64(yep_avx512_eq_mask_v(v, c2));
    }
    size_t ta = 0, tb = 0, td = 0;
    yep_text_count3_scalar(s + i, len - i, c0, c1, c2, &ta, &tb, &td);
    *n0 = a + ta;
    *n1 = b + tb;
    *n2 = d + td;
}

static void yep_avx512_copy_count3(char* dst, const char* src, size_t len, char c0, char c1,
                                   char c2, size_t* n0, size_t* n1, size_t* n2) {
    size_t a = 0, b = 0, d = 0, i = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        __m512i v = yep_avx512_load(src + i);
        _mm512_storeu_si512((void*)(dst + i), v);
        a += (size_t)yep_popcount64(yep_avx512_eq_mask_v(v, c0));
        b += (size_t)yep_popcount64(yep_avx512_eq_mask_v(v, c1));
        d += (size_t)yep_popcount64(yep_avx512_eq_mask_v(v, c2));
    }
    if (i < len) {
        memcpy(dst + i, src + i, len - i);
    }
    size_t ta = 0, tb = 0, td = 0;
    if (i < len) { /* NULL dst + 0 offset is still UB to form */
        yep_text_count3_scalar(dst + i, len - i, c0, c1, c2, &ta, &tb, &td);
    }
    *n0 = a + ta;
    *n1 = b + tb;
    *n2 = d + td;
}

static ptrdiff_t yep_avx512_find_not(const char* s, size_t len, char c) {
    size_t i = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        uint64_t m = yep_avx512_eq_mask(s + i, c) ^ ~(uint64_t)0;
        if (m != 0) {
            return (ptrdiff_t)(i + (size_t)yep_ctz64(m));
        }
    }
    ptrdiff_t tail = yep_text_find_not_scalar(s + i, len - i, c);
    return tail < 0 ? -1 : (ptrdiff_t)i + tail;
}

static ptrdiff_t yep_avx512_find3(const char* s, size_t len, char c0, char c1, char c2) {
    if (len < 3) {
        return -1;
    }
    size_t i = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        uint64_t m = yep_avx512_eq_mask(s + i, c0);
        while (m != 0) {
            size_t k = (size_t)yep_ctz64(m);
            size_t at = i + k;
            if (at + 2 < len && s[at + 1] == c1 && s[at + 2] == c2) {
                return (ptrdiff_t)at;
            }
            m &= m - 1;
        }
    }
    ptrdiff_t tail = yep_text_find3_scalar(s + i, len - i, c0, c1, c2);
    return tail < 0 ? -1 : (ptrdiff_t)i + tail;
}

static ptrdiff_t yep_avx512_qbc_find(const char* s, size_t len) {
    size_t i = 0;
    const __m512i dq = _mm512_set1_epi8('"');
    const __m512i bs = _mm512_set1_epi8('\\');
    const __m512i c20 = _mm512_set1_epi8(0x20);
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        __m512i v = yep_avx512_load(s + i);
        /* unsigned v < 0x20 (VPCMPUB — cmplt_epi8 is a signed compare) */
        uint64_t bits = (uint64_t)_mm512_cmpeq_epi8_mask(v, dq) |
                        (uint64_t)_mm512_cmpeq_epi8_mask(v, bs) |
                        (uint64_t)_mm512_cmplt_epu8_mask(v, c20);
        if (bits != 0) {
            return (ptrdiff_t)(i + (size_t)yep_ctz64(bits));
        }
    }
    ptrdiff_t r = yep_text_qbc_find_scalar(s + i, len - i);
    return r < 0 ? r : (ptrdiff_t)i + r;
}

static ptrdiff_t yep_avx512_quote_scan(const char* s, size_t len, char q, int* has_escape) {
    int esc = 0;
    size_t i = 0;
    while (i < len) {
        for (; i + YEP_AVX512_CHUNK <= len;) {
            __m512i v = yep_avx512_load(s + i);
            uint64_t m = yep_avx512_eq_mask_v(v, q);
            if (q == '"') {
                m |= yep_avx512_eq_mask_v(v, '\\');
            }
            if (!m) {
                i += YEP_AVX512_CHUNK;
                continue;
            }
            size_t k = (size_t)yep_ctz64(m);
            if (q == '"' && s[i + k] == '\\') {
                esc = 1;
                i += k + 2; /* skip the escaped byte */
                break;
            }
            if (q == '\'' && i + k + 1 < len && s[i + k + 1] == '\'') {
                esc = 1;
                i += k + 2; /* doubled quote inside a single-quoted scalar */
                break;
            }
            if (has_escape != NULL) {
                *has_escape = esc;
            }
            return (ptrdiff_t)(i + k);
        }
        if (i >= len) {
            break; /* an escape at the boundary consumed the rest: unterminated
                    * (a lone '\' as the last byte pushed i past len; the tail
                    * call would underflow len - i and read out of bounds) */
        }
        if (i + YEP_AVX512_CHUNK > len) {
            int tail_esc = 0;
            ptrdiff_t r = yep_text_quote_scan_scalar(s + i, len - i, q, &tail_esc);
            esc |= tail_esc;
            if (r >= 0) {
                if (has_escape != NULL) {
                    *has_escape = esc;
                }
                return (ptrdiff_t)i + r;
            }
            break;
        }
    }
    if (has_escape != NULL) {
        *has_escape = esc;
    }
    return -1;
}

static void yep_avx512_scan_stats(const char* s, size_t len, yep_text_stats* out) {
    if (s == NULL || len == 0) {
        memset(out, 0, sizeof(*out));
        return;
    }

    const __m512i ktab = _mm512_set1_epi8('\n'), kcomma = _mm512_set1_epi8(','),
                  kdash = _mm512_set1_epi8('-'), kcolon = _mm512_set1_epi8(':'),
                  kbrk = _mm512_set1_epi8('['), kbrce = _mm512_set1_epi8('{'),
                  kdq = _mm512_set1_epi8('"'), ksq = _mm512_set1_epi8('\''),
                  kpipe = _mm512_set1_epi8('|'), kamp = _mm512_set1_epi8('&');
    const __m512i kflip = _mm512_set1_epi8((char)(unsigned char)0x80),
                  klow = _mm512_set1_epi8((char)(unsigned char)0xA0),
                  ktab9 = _mm512_set1_epi8('\t'), klf = _mm512_set1_epi8('\n'),
                  kcr = _mm512_set1_epi8('\r'), kdel = _mm512_set1_epi8((char)(unsigned char)0x7F),
                  kzero = _mm512_setzero_si512();
    size_t c_nl = 0, c_co = 0, c_da = 0, c_cl = 0, c_br = 0, c_bc = 0, c_dq = 0, c_sq = 0, c_pi = 0,
           c_am = 0;
    uint64_t bad = 0, hi = 0;
    size_t i = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        __m512i v = yep_avx512_load(s + i);
        hi |= (uint64_t)_mm512_movepi8_mask(v); /* sign bit = bit7 = non-ASCII */
        c_nl += (size_t)yep_popcount64((uint64_t)_mm512_cmpeq_epi8_mask(v, ktab));
        c_co += (size_t)yep_popcount64((uint64_t)_mm512_cmpeq_epi8_mask(v, kcomma));
        c_da += (size_t)yep_popcount64((uint64_t)_mm512_cmpeq_epi8_mask(v, kdash));
        c_cl += (size_t)yep_popcount64((uint64_t)_mm512_cmpeq_epi8_mask(v, kcolon));
        c_br += (size_t)yep_popcount64((uint64_t)_mm512_cmpeq_epi8_mask(v, kbrk));
        c_bc += (size_t)yep_popcount64((uint64_t)_mm512_cmpeq_epi8_mask(v, kbrce));
        c_dq += (size_t)yep_popcount64((uint64_t)_mm512_cmpeq_epi8_mask(v, kdq));
        c_sq += (size_t)yep_popcount64((uint64_t)_mm512_cmpeq_epi8_mask(v, ksq));
        c_pi += (size_t)yep_popcount64((uint64_t)_mm512_cmpeq_epi8_mask(v, kpipe));
        c_am += (size_t)yep_popcount64((uint64_t)_mm512_cmpeq_epi8_mask(v, kamp));
        /* c-printable ASCII violations: b < 0x20 (signed trick: flip
         * the sign bit, then b < 0x20 <=> w < 0xA0), except TAB/LF/CR;
         * plus DEL. Non-ASCII is tracked separately in `hi`. */
        __m512i flipped = _mm512_xor_si512(v, kflip);
        uint64_t lo = (uint64_t)_mm512_cmpgt_epi8_mask(klow, flipped); /* w < 0xA0 signed */
        uint64_t allowed = (uint64_t)_mm512_cmpeq_epi8_mask(v, ktab9) |
                           (uint64_t)_mm512_cmpeq_epi8_mask(v, klf) |
                           (uint64_t)_mm512_cmpeq_epi8_mask(v, kcr);
        /* non-ASCII bytes are the validator's business, not the
         * c-printable-ASCII rule — mask them out (flipped < 0 <=> b < 0x80) */
        uint64_t is_ascii = (uint64_t)_mm512_cmpgt_epi8_mask(kzero, flipped);
        uint64_t del = (uint64_t)_mm512_cmpeq_epi8_mask(v, kdel);
        bad |= is_ascii & (((~allowed) & lo) | del);
    }
    yep_text_stats tail = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    yep_text_scan_stats_scalar(s + i, len - i, &tail);
    out->nl = c_nl + tail.nl;
    out->comma = c_co + tail.comma;
    out->dash = c_da + tail.dash;
    out->colon = c_cl + tail.colon;
    out->bracket = c_br + tail.bracket;
    out->brace = c_bc + tail.brace;
    out->dq = c_dq + tail.dq;
    out->sq = c_sq + tail.sq;
    out->pipe = c_pi + tail.pipe;
    out->amp = c_am + tail.amp;
    out->nonascii = (hi != 0) || tail.nonascii;
    out->bad_printable = (bad != 0) || tail.bad_printable;
}

static int yep_avx512_gate_scan(const char* s, size_t len) {
    const __m512i sp = _mm512_set1_epi8(0x20), del = _mm512_set1_epi8(0x7F);
    const __m512i tab = _mm512_set1_epi8(0x09), lf = _mm512_set1_epi8(0x0A),
                  cr = _mm512_set1_epi8(0x0D);
    size_t i = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        __m512i x = yep_avx512_load(s + i);
        /* ctrl is SIGNED 0x20 > x: catches C0 (0x00-0x1F, the full
         * range — 0x1F included) AND every byte >= 0x80 (they read
         * negative); allow clears TAB/LF/CR only; DEL is separate */
        uint64_t ctrl = (uint64_t)_mm512_cmpgt_epi8_mask(sp, x);
        uint64_t allow = (uint64_t)_mm512_cmpeq_epi8_mask(x, tab) |
                         (uint64_t)_mm512_cmpeq_epi8_mask(x, lf) |
                         (uint64_t)_mm512_cmpeq_epi8_mask(x, cr);
        uint64_t bad = (ctrl & ~allow) | (uint64_t)_mm512_cmpeq_epi8_mask(x, del);
        if (bad != 0) {
            return 1;
        }
    }
    return yep_text_gate_scan_scalar(s + i, len - i);
}

/* First member byte via two vpshufb lookups per nibble-class group
 * (the AVX2 kernel's nibble algorithm at 64-byte width): lane matches
 * iff lo[b&15] & hi[b>>4] != 0 — exact for the whole class, so the
 * first nonzero lane IS the answer. Tables broadcast to all four
 * 128-bit lanes (vpshufb is per-lane); indices are 0-15 by
 * construction, so no zeroing surprises. Groups > 2 take the scalar
 * bitmap walk (the AVX2 sweet spot). */
static ptrdiff_t yep_avx512_stopset_find(const yep_stopset* ss, const char* s, size_t len) {
    if (ss->groups == 0 || ss->groups > 2) {
        return yep_text_stopset_find_scalar(ss, s, len);
    }
    const __m512i tlo0 =
        _mm512_broadcast_i32x4(_mm_loadu_si128((const __m128i*)(const void*)ss->lo[0]));
    const __m512i thi0 =
        _mm512_broadcast_i32x4(_mm_loadu_si128((const __m128i*)(const void*)ss->hi[0]));
    const __m512i tlo1 =
        _mm512_broadcast_i32x4(_mm_loadu_si128((const __m128i*)(const void*)ss->lo[1]));
    const __m512i thi1 =
        _mm512_broadcast_i32x4(_mm_loadu_si128((const __m128i*)(const void*)ss->hi[1]));
    const __m512i f = _mm512_set1_epi8(15);
    const int two = ss->groups > 1;
    size_t i = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        __m512i v = yep_avx512_load(s + i);
        __m512i lo = _mm512_and_si512(v, f);
        __m512i hi = _mm512_and_si512(_mm512_srli_epi16(v, 4), f);
        __m512i m = _mm512_and_si512(_mm512_shuffle_epi8(tlo0, lo), _mm512_shuffle_epi8(thi0, hi));
        if (two) {
            m = _mm512_or_si512(
                m, _mm512_and_si512(_mm512_shuffle_epi8(tlo1, lo), _mm512_shuffle_epi8(thi1, hi)));
        }
        /* VPTESTMB: a lane's bitmask can be 0x80 — the byte is still
         * nonzero, so test-against-self (no signed compare trap) */
        uint64_t nz = (uint64_t)_mm512_test_epi8_mask(m, m);
        if (nz != 0) {
            return (ptrdiff_t)(i + (size_t)yep_ctz64(nz));
        }
    }
    ptrdiff_t tail = yep_text_stopset_find_scalar(ss, s + i, len - i);
    return tail < 0 ? -1 : (ptrdiff_t)i + tail;
}

/* The fused line-facts sweep (TODO.restructure/76), AVX-512 flavor:
 * k-mask compares + ctz64 extract the hit lanes with no spill. Gated
 * to >=64B remaining spans like NEON/AVX2 (short lines keep the capped
 * SWAR walk). */
static void yep_avx512_line_facts(const char* s, size_t len, size_t pos, yep_line_facts* out) {
    /* the capped SWAR walk settles short lines in one pass — it is
     * BOTH the test and the answer (TODO 84's probe-then-rescan paid
     * the line content twice) */
    if (yep_text_line_facts_capped(s, len, pos, 128, out)) {
        return;
    }
    const __m512i knl = _mm512_set1_epi8('\n'), kcr = _mm512_set1_epi8('\r'),
                  kco = _mm512_set1_epi8(':'), khash = _mm512_set1_epi8('#');
    size_t i = pos;
    int have_end = 0, have_indent = 0, have_stop = 0, have_stop2 = 0, has_high = 0;
    uint32_t end = 0, indent = 0, stop = 0, stop2 = 0;
    for (; i + YEP_AVX512_CHUNK <= len; i += YEP_AVX512_CHUNK) {
        if (have_end) {
            break; /* indent <= end, stop < end: settled or absent */
        }
        __m512i v = yep_avx512_load(s + i);
        uint64_t br =
            (uint64_t)_mm512_cmpeq_epi8_mask(v, knl) | (uint64_t)_mm512_cmpeq_epi8_mask(v, kcr);
        if (!have_indent) {
            uint64_t nsp = ~yep_avx512_eq_mask_v(v, ' ');
            if (nsp != 0) {
                indent = (uint32_t)(i + (size_t)yep_ctz64(nsp));
                have_indent = 1;
            }
        }
        if (br != 0) {
            end = (uint32_t)(i + (size_t)yep_ctz64(br));
            have_end = 1;
        }
        if (!has_high) {
            /* any multibyte lead below the break (canon of the
             * facts-consumer fast path: the lead probe rides only on
             * non-ASCII lines). Full chunks test via the sign-bit mask
             * (VPMOVB2M); the break chunk's tail (>= end) must not
             * count. */
            if (!have_end) {
                if (_mm512_movepi8_mask(v) != 0) {
                    has_high = 1;
                }
            } else {
                uint32_t hlim = (uint32_t)(end - i);
                for (uint32_t k = 0; k < hlim; k++) {
                    if ((uint8_t)s[i + k] & 0x80) {
                        has_high = 1;
                        break;
                    }
                }
            }
        }
        if (!have_stop && have_indent) {
            uint64_t st = br | (uint64_t)_mm512_cmpeq_epi8_mask(v, kco) |
                          (uint64_t)_mm512_cmpeq_epi8_mask(v, khash);
            if (st != 0) {
                /* bytes left of the indent are spaces — no set lane can
                 * sit before `from`; a set lane at/after end means every
                 * later one is too: one ctz answers exactly */
                uint64_t from = indent > i ? (uint64_t)(indent - i) : 0;
                uint64_t at = (uint64_t)yep_ctz64(st);
                if (at >= from && (!have_end || (uint32_t)(i + at) < end)) {
                    stop = (uint32_t)(i + at);
                    have_stop = 1;
                    /* the value-side stop (TODO.max-perf/03): the next
                     * stop lane in the same chunk */
                    uint64_t rest = st & (st - 1);
                    if (rest != 0) {
                        uint64_t at2 = (uint64_t)yep_ctz64(rest);
                        if (!have_end || (uint32_t)(i + at2) < end) {
                            stop2 = (uint32_t)(i + at2);
                            have_stop2 = 1;
                        }
                    }
                }
            }
        } else if (have_stop && !have_stop2 && have_indent) {
            uint64_t st = br | (uint64_t)_mm512_cmpeq_epi8_mask(v, kco) |
                          (uint64_t)_mm512_cmpeq_epi8_mask(v, khash);
            if (st != 0) {
                uint64_t at = (uint64_t)yep_ctz64(st);
                if (!have_end || (uint32_t)(i + at) < end) {
                    stop2 = (uint32_t)(i + at);
                    have_stop2 = 1;
                }
            }
        }
    }
    uint32_t stop_set = 0;
    if (!have_end) {
        /* only the line that continues past the vector chunks sweeps the
         * scalar tail — when the break is already settled the cursor sits
         * past the line and the scalar call would read the NEXT line */
        yep_line_facts t;
        yep_text_line_facts_scalar(s, len, i, &t);
        end = t.end;
        if (!have_indent) {
            indent = t.indent;
        }
        if (!have_stop) {
            stop = t.stop;
            stop_set = t.stop_set;
            if (!have_stop2 && (t.flags & YEP_FACTS_STOP2)) {
                stop2 = t.stop2;
                have_stop2 = 1;
            }
        } else if (!have_stop2 && t.stop_set) {
            /* the vector stop came first: the tail's FIRST stop is stop2
             * (t.stop2 would skip it) */
            stop2 = t.stop;
            have_stop2 = 1;
        }
        has_high |= (t.flags & YEP_FACTS_HIGH) != 0;
    } else if (!have_stop) {
        stop = end; /* end settled: no stop existed before it */
        stop_set = 0;
        if (!have_indent) {
            indent = end;
        }
    }
    if (!have_stop2) {
        stop2 = end; /* no second stop before the break */
    }
    out->end = end;
    out->indent = indent;
    out->stop = stop;
    out->stop_set = have_stop ? 1u : stop_set;
    out->stop2 = stop2;
    out->flags = (uint32_t)((have_stop2 ? YEP_FACTS_STOP2 : 0) | (has_high ? YEP_FACTS_HIGH : 0));
}

/* The flow-kernel chunk classifier: one 32-byte pass through the VL
 * 256-bit compare masks (BW+VL — the reason the dispatch requires VL).
 * Chunks are exactly 32 bytes except the final partial one, which the
 * scalar reference settles (reads exactly n bytes). The c0 class is
 * an UNSIGNED < 0x20 (VPCMPUB — a signed < would flag every >= 0x80
 * byte, the AVX2 audit catch). */
yep_chunk_masks yep_text_json_chunk_avx512(const char* p, size_t n) {
    if (n < 32) {
        return yep_text_json_chunk_scalar(p, n);
    }
    yep_chunk_masks m;
    const __m256i v = _mm256_loadu_si256((const __m256i*)(const void*)p);
    const __m256i d0 = _mm256_set1_epi8('0'), d9 = _mm256_set1_epi8('9');
    m.quote = (uint32_t)_mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8('"'));
    m.bs = (uint32_t)_mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8('\\'));
    m.structurals = (uint32_t)(_mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8('{')) |
                               _mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8('}')) |
                               _mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8('[')) |
                               _mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8(']')) |
                               _mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8(',')) |
                               _mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8(':')));
    /* valstart: the unsigned digit range '0'..'9' via VPCMPUB */
    uint32_t dig = (uint32_t)(_mm256_cmp_epu8_mask(v, d0, _MM_CMPINT_NLT) &
                              _mm256_cmp_epu8_mask(v, d9, _MM_CMPINT_LE));
    m.valstart = dig | (uint32_t)(_mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8('-')) |
                                  _mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8('t')) |
                                  _mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8('f')) |
                                  _mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8('n')));
    m.c0 = (uint32_t)_mm256_cmp_epu8_mask(v, _mm256_set1_epi8(0x20), _MM_CMPINT_LT);
    m.valid = 0xFFFFFFFFu;
    return m;
}

/* One 64-byte block's four class masks (QUOTE/BS/OP/C0): ONE 64-byte
 * load, VPCMP* masks — the width win over the AVX2 twin's two 32-byte
 * lane passes. */
static inline void yep_avx512_block64(__m512i v, uint64_t* q, uint64_t* bs, uint64_t* op,
                                      uint64_t* c0) {
    *q = (uint64_t)_mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('"'));
    *bs = (uint64_t)_mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('\\'));
    *op = (uint64_t)(_mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('{')) |
                     _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('}')) |
                     _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('[')) |
                     _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(']')) |
                     _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(',')) |
                     _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(':')));
    *c0 = (uint64_t)_mm512_cmplt_epu8_mask(v, _mm512_set1_epi8(0x20));
}

static inline uint64_t yep_avx512_ws_mask(__m512i v) {
    return (uint64_t)(_mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(' ')) |
                      _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('\t')) |
                      _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('\n')) |
                      _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('\r')));
}

/* The JSON structural indexer (the simdjson stage-1 shape, the
 * token-contract front): one 64-byte block per loop step (a single
 * load, VPCMP* masks), then the shared mask resolver (simd_text.h).
 * The final partial block builds its masks byte-wise — no loads past
 * len. */
int yep_text_json_stage1_avx512(const char* p, size_t len, uint32_t* idx, size_t* nidx,
                                unsigned* flags) {
    size_t n = 0;
    uint64_t prev_in_string = 0, esc_carry = 0;
    size_t off = 0;
    for (; off + 64 <= len; off += 64) {
        __m512i v = yep_avx512_load(p + off);
        uint64_t q, bs, op, c0;
        yep_avx512_block64(v, &q, &bs, &op, &c0);
        uint64_t ws = yep_avx512_ws_mask(v);
        n = yep_json_stage1_resolve(q, bs, op, ws, c0, ~0ull, &prev_in_string, &esc_carry, off, idx,
                                    n, flags);
    }
    if (off < len) {
        size_t cn = len - off;
        uint64_t q = 0, bs = 0, op = 0, ws = 0, c0 = 0;
        for (size_t k = 0; k < cn; k++) {
            unsigned char c = (unsigned char)p[off + k];
            uint64_t bit = 1ull << k;
            if (c == '"') {
                q |= bit;
            } else if (c == '\\') {
                bs |= bit;
            } else if (c == '{' || c == '}' || c == '[' || c == ']' || c == ',' || c == ':') {
                op |= bit;
            } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ws |= bit;
            }
            if (c < 0x20) {
                c0 |= bit;
            }
        }
        n = yep_json_stage1_resolve(q, bs, op, ws, c0, (1ull << cn) - 1ull, &prev_in_string,
                                    &esc_carry, off, idx, n, flags);
    }
    *nidx = n;
    return prev_in_string ? 0 : 1;
}

/* The classification half of the structural indexer (AVX-512 twin of
 * the AVX2 masks slot): one 64-byte load per block. */
int yep_text_json_stage1_masks_avx512(const char* p, size_t len, struct yep_s1_block* blocks,
                                      size_t* nblocks, unsigned* flags) {
    size_t nb = 0;
    uint64_t prev_in_string = 0, esc_carry = 0;
    size_t off = 0;
    for (; off + 64 <= len; off += 64) {
        uint64_t q, bs, op, c0;
        yep_avx512_block64(yep_avx512_load(p + off), &q, &bs, &op, &c0);
        blocks[nb].q = q;
        blocks[nb].bs = bs;
        blocks[nb].op = op;
        blocks[nb].c0 = c0;
        blocks[nb].tokens =
            yep_json_stage1_tokens(q, bs, op, c0, ~0ull, &prev_in_string, &esc_carry, flags);
        nb++;
    }
    if (off < len) {
        size_t cn = len - off;
        uint64_t q = 0, bs = 0, op = 0, c0 = 0;
        for (size_t k = 0; k < cn; k++) {
            unsigned char c = (unsigned char)p[off + k];
            uint64_t bit = 1ull << k;
            if (c == '"') {
                q |= bit;
            } else if (c == '\\') {
                bs |= bit;
            } else if (c == '{' || c == '}' || c == '[' || c == ']' || c == ',' || c == ':') {
                op |= bit;
            }
            if (c < 0x20) {
                c0 |= bit;
            }
        }
        uint64_t valid = (1ull << cn) - 1ull;
        blocks[nb].q = q;
        blocks[nb].bs = bs;
        blocks[nb].op = op;
        blocks[nb].c0 = c0;
        blocks[nb].tokens =
            yep_json_stage1_tokens(q, bs, op, c0, valid, &prev_in_string, &esc_carry, flags);
        nb++;
    }
    *nblocks = nb;
    return prev_in_string ? 0 : 1;
}

const yep_text_kernels yep_text_kernels_avx512 = {
    yep_avx512_contains,
    yep_avx512_find,
    yep_avx512_find3,
    yep_avx512_count,
    yep_avx512_count3,
    yep_avx512_copy_count3,
    yep_avx512_find_not,
    yep_avx512_stopset_find,
    yep_avx512_quote_scan,
    yep_avx512_scan_stats,
    yep_avx512_qbc_find,
    yep_avx512_gate_scan,
    yep_avx512_line_facts,
    yep_text_json_chunk_avx512,
    yep_text_json_stage1_avx512,
    yep_text_json_stage1_masks_avx512,
};

#endif /* YEP_ARCH_X86 */
