/* test_number_kernel.cpp — the 08B fast paths.
 *
 * Contract: the fast paths are indistinguishable from libc — the
 * Clinger-bounded decimals (mantissa < 2^53, adjusted exponent
 * within ±22) convert exactly; everything outside falls back to
 * strtod/strtoll. Randomized cross-checks pin the boundary. */

#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>

#include <yeptris.h>
#include <yeptris/parse.h>

#include "parse/numbers.h"

namespace {

double get(const char* yaml) {
    YeptrisStatus st = YEPTRIS_OK;
    std::string doc = std::string("v: ") + yaml + "\n";
    YeptrisDocument d = yeptris_parse(doc.data(), doc.size(), &st);
    if (d == NULL) {
        return NAN;
    }
    double out = NAN;
    yeptris_node_float(yeptris_node_map_get(yeptris_document_root(d, 0), "v", 1), &out);
    yeptris_document_free(d);
    return out;
}

int64_t geti(const char* yaml) {
    YeptrisStatus st = YEPTRIS_OK;
    std::string doc = std::string("v: ") + yaml + "\n";
    YeptrisDocument d = yeptris_parse(doc.data(), doc.size(), &st);
    if (d == NULL) {
        return 0x7fffffffffffffff;
    }
    int64_t out = 0;
    yeptris_node_int(yeptris_node_map_get(yeptris_document_root(d, 0), "v", 1), &out);
    yeptris_document_free(d);
    return out;
}

} // namespace

TEST(NumberKernel, FastDecimalsExact) {
    EXPECT_DOUBLE_EQ(get("2.5"), 2.5);
    EXPECT_DOUBLE_EQ(get("-0.5"), -0.5);
    EXPECT_DOUBLE_EQ(get("1e3"), 1000.0);
    EXPECT_DOUBLE_EQ(get("1.5e-3"), 0.0015);
    EXPECT_DOUBLE_EQ(get("0.1"), 0.1);
    EXPECT_DOUBLE_EQ(get("3.14159265358979"), 3.14159265358979);
    EXPECT_DOUBLE_EQ(get("100000000000000.0"), 1e14); /* int-typed fails float access */
    EXPECT_DOUBLE_EQ(get("1e14"), 1e14);
    EXPECT_DOUBLE_EQ(get("123.456e10"), 1.23456e12);
}

TEST(NumberKernel, BoundariesFallBackCorrectly) {
    /* 16 significant digits: outside the fast range, strtod decides */
    EXPECT_DOUBLE_EQ(get("3.141592653589793"), 3.141592653589793);
    /* extreme exponents */
    EXPECT_DOUBLE_EQ(get("1e308"), 1e308);
    EXPECT_DOUBLE_EQ(get("1e-308"), 1e-308);
    EXPECT_DOUBLE_EQ(get("5e-324"), 5e-324); /* subnormal */
    EXPECT_TRUE(std::isnan(get(".nan")));
    EXPECT_DOUBLE_EQ(get(".inf"), INFINITY);
    EXPECT_DOUBLE_EQ(get("-.inf"), -INFINITY);
}

TEST(NumberKernel, RandomCrossCheckVsStrtod) {
    std::mt19937_64 rng(42);
    for (int i = 0; i < 20000; i++) {
        int digits = 1 + (int)(rng() % 15);
        int e10 = -25 + (int)(rng() % 51); /* spans in/out of the range */
        char buf[64];
        uint64_t m = rng() % 9 + 1;
        for (int d = 1; d < digits; d++) {
            m = m * 10 + rng() % 10;
        }
        int dot_at = (digits > 1) ? (int)(rng() % digits) : digits;
        std::string mant = std::to_string(m);
        if (dot_at < digits) {
            mant.insert((size_t)dot_at, ".");
        }
        snprintf(buf, sizeof(buf), "%s%s%de%d", (rng() & 1) ? "-" : "", mant.c_str(), 0, e10);
        double want = strtod(buf, NULL);
        double got = get(buf);
        /* identical bits or both same inf */
        if (std::isfinite(want)) {
            ASSERT_EQ(std::memcmp(&got, &want, 8), 0) << buf << " got " << got << " want " << want;
        }
    }
}

TEST(NumberKernel, SexagesimalOverflowIsNotAnInt) {
    /* catch 124 (the nightly's run 39032040511, the first round on
     * the combined ASan+UBSan build): the sexagesimal fold multiplied
     * without a guard -- "2222222222222222222:00" overflowed long
     * long (UBSan) where the plain path returns not-an-int via
     * strtoll's ERANGE. Every fold step now carries the same law. */
    auto int_ok = [](const char* yaml, int64_t* out) {
        /* sexagesimals are a 1.1-compat form: default-schema parses
         * never reach the fold (the negatives would pass vacuously) */
        YeptrisParseOptions o;
        memset(&o, 0, sizeof(o));
        o.schema = YEPTRIS_SCHEMA_11_COMPAT;
        YeptrisStatus st = YEPTRIS_OK;
        std::string doc = std::string("v: ") + yaml + "\n";
        YeptrisDocument d = yeptris_parse_ex(doc.data(), doc.size(), &o, &st);
        if (d == NULL) {
            return false;
        }
        int ok = yeptris_node_int(yeptris_node_map_get(yeptris_document_root(d, 0), "v", 1), out);
        yeptris_document_free(d);
        return ok == YEPTRIS_OK;
    };
    int64_t v = 0;
    EXPECT_FALSE(int_ok("2222222222222222222:00", &v));
    EXPECT_FALSE(
        int_ok("2222222222222222222222222222222222222222222222222216:4", &v)); /* the artifact */
    EXPECT_FALSE(int_ok("1:99999999999999999999", &v));                        /* the GROUP
                                                                                * component rides the same law (catch 129:
                                                                                * the catch-124 fix left this loop raw) */
    EXPECT_FALSE(int_ok("2562047788015216:30", &v));                           /* *3600 overflows */
    EXPECT_TRUE(int_ok("2562047788015215:30", &v)); /* the last that fits */
    EXPECT_EQ(v, 9223372036854775800);
    ASSERT_TRUE(int_ok("1:30", &v));
    EXPECT_EQ(v, 5400);
    ASSERT_TRUE(int_ok("-1:30", &v));
    EXPECT_EQ(v, -1800); /* the sign rides the first component */
}

TEST(NumberKernel, IntFastPaths) {
    EXPECT_EQ(geti("42"), 42);
    EXPECT_EQ(geti("-42"), -42);
    EXPECT_EQ(geti("9223372036854775807"), INT64_MAX);
    EXPECT_EQ(geti("-9223372036854775808"), INT64_MIN);
    /* separators are a YAML 1.1 (compat) form: parse with that schema */
    {
        YeptrisParseOptions o;
        memset(&o, 0, sizeof(o));
        o.schema = YEPTRIS_SCHEMA_11_COMPAT;
        YeptrisStatus st = YEPTRIS_OK;
        const char* y = "v: 1_000\n";
        YeptrisDocument d = yeptris_parse_ex(y, strlen(y), &o, &st);
        ASSERT_NE(d, nullptr);
        int64_t v = 0;
        ASSERT_EQ(yeptris_node_int(yeptris_node_map_get(yeptris_document_root(d, 0), "v", 1), &v),
                  YEPTRIS_OK);
        EXPECT_EQ(v, 1000);
        yeptris_document_free(d);
    }
    EXPECT_EQ(geti("0x1A"), 26);
    EXPECT_EQ(geti("0o17"), 15);
    EXPECT_EQ(geti("017"), 15); /* compat leading-zero octal */
}

TEST(NumberKernel, LongTextNoTruncation) {
    /* #1962: the 80-byte NUM_BUF declined or truncated long text —
     * yep_num_f64 must match strtod on the raw and cleaned bytes */
    std::string s77 = "-0." + std::string(76, '0') + "1";
    double out = 123.0;
    ASSERT_EQ(yep_num_f64(s77.c_str(), (uint32_t)s77.size(), &out), 0);
    double want = strtod(s77.c_str(), NULL);
    ASSERT_EQ(std::memcmp(&out, &want, sizeof(double)), 0);
    EXPECT_DOUBLE_EQ(out, -1.0e-77);

    std::string huge = "1e" + std::string(100, '9');
    ASSERT_EQ(yep_num_f64(huge.c_str(), (uint32_t)huge.size(), &out), 0);
    EXPECT_EQ(out, INFINITY);
    std::string nhuge = "-1e" + std::string(100, '9');
    ASSERT_EQ(yep_num_f64(nhuge.c_str(), (uint32_t)nhuge.size(), &out), 0);
    EXPECT_EQ(out, -INFINITY);

    /* separator-carrying YAML text past NUM_BUF: the cleaned copy must
     * not truncate ('_' every other char on a 120-char mantissa) */
    std::string clean = "1" + std::string(60, '0');
    std::string raw = "1";
    for (int i = 0; i < 60; i++) {
        raw += "_0";
    }
    ASSERT_GT(raw.size(), 80u);
    ASSERT_EQ(yep_num_f64(raw.c_str(), (uint32_t)raw.size(), &out), 0);
    want = strtod(clean.c_str(), NULL);
    ASSERT_EQ(std::memcmp(&out, &want, sizeof(double)), 0);

    /* long fraction with underscores: 78 significant fraction digits */
    std::string fclean = "-0." + std::string(77, '0') + "1";
    std::string fraw = "-0.";
    for (int i = 0; i < 77; i++) {
        fraw += "0_";
    }
    fraw += "1";
    ASSERT_GT(fraw.size(), 80u);
    ASSERT_EQ(yep_num_f64(fraw.c_str(), (uint32_t)fraw.size(), &out), 0);
    want = strtod(fclean.c_str(), NULL);
    ASSERT_EQ(std::memcmp(&out, &want, sizeof(double)), 0);
    EXPECT_DOUBLE_EQ(out, -1.0e-78);

    /* comma separators ride the same cleaned path */
    std::string cclean = "1" + std::string(100, '0');
    std::string craw = "1" + std::string(100, ',') + std::string(100, '0');
    ASSERT_GT(craw.size(), 80u);
    ASSERT_EQ(yep_num_f64(craw.c_str(), (uint32_t)craw.size(), &out), 0);
    want = strtod(cclean.c_str(), NULL);
    ASSERT_EQ(std::memcmp(&out, &want, sizeof(double)), 0);
}
