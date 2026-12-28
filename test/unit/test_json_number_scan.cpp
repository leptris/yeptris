/* test_json_number_scan.cpp — the fused number kernel's gate
 * (TODO.restructure/26). Verdicts must match the plain validator
 * byte-for-byte (the wrapper IS the same walk), and the converted
 * values must be exact (INT64_MIN included, overflow promoted). */

#include <gtest/gtest.h>
#include <math.h>
#include <string.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>

#include "scan/json.h"
#include <yeptris/dom.h>
#include <yeptris/json.h>

namespace {

struct Case {
    const char* in;
    int ok;       /* expected verdict */
    int is_float; /* meaningful when ok */
    int64_t iv;   /* when !is_float */
    double dv;    /* when is_float */
};

namespace {

/* TODO.restructure/46: the vector string scanner must reject raw C0
 * controls INSIDE strings deep past chunk boundaries — the exact
 * blind-spot class the old differential missed (milestone 55). */
TEST(JsonString, C0DeepInVectorPath) {
    std::string body(200, 'a'); /* > 6 chunks on every ISA */
    for (size_t pos : {(size_t)5, (size_t)33, (size_t)40, (size_t)70, (size_t)130, (size_t)199}) {
        std::string doc = "\"" + body + "\"";
        doc[pos + 1] = (char)0x0A; /* inside the string content */
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(doc.data(), doc.size(), &st);
        EXPECT_EQ(st != YEPTRIS_OK || d == nullptr, true) << "pos=" << pos;
        if (d != nullptr)
            yeptris_document_free(d);
    }
    /* the clean long string parses */
    std::string doc = "\"" + body + "\"";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json(doc.data(), doc.size(), &st);
    EXPECT_EQ(st, YEPTRIS_OK);
    if (d != nullptr)
        yeptris_document_free(d);
    /* DEL is legal inside JSON strings (not a C0 control) */
    std::string del = "\"" + body + "\"";
    del[50] = (char)0x7F;
    st = YEPTRIS_OK;
    d = yeptris_parse_json(del.data(), del.size(), &st);
    EXPECT_EQ(st, YEPTRIS_OK) << "DEL must stay legal (RFC 8259)";
    if (d != nullptr)
        yeptris_document_free(d);
}

} // namespace

TEST(JsonNumberScan, Table) {
    static const Case cases[] = {
        {"0", 1, 0, 0, 0},
        {"-0", 1, 0, 0, 0},
        {"7", 1, 0, 7, 0},
        {"-7", 1, 0, -7, 0},
        {"1234567890123456789", 1, 0, 1234567890123456789LL, 0},
        {"-9223372036854775808", 1, 0, INT64_MIN, 0},
        {"9223372036854775807", 1, 0, INT64_MAX, 0},
        /* integer text beyond int64: shape 2, approximate dv */
        {"9223372036854775808", 1, 2, 0, 9223372036854775808.0},
        {"-9223372036854775809", 1, 2, 0, -9223372036854775809.0},
        {"1.5", 1, 1, 0, 1.5},
        {"-0.25", 1, 1, 0, -0.25},
        {"1e5", 1, 1, 0, 100000.0},
        {"1E+5", 1, 1, 0, 100000.0},
        {"2.5e-8", 1, 1, 0, 2.5e-8},
        /* grammar rejects */
        {"01", 0, 0, 0, 0},
        {"1.", 0, 0, 0, 0},
        {".5", 0, 0, 0, 0},
        {"1e", 0, 0, 0, 0},
        {"1e+", 0, 0, 0, 0},
        {"-", 0, 0, 0, 0},
        {"x1", 0, 0, 0, 0},
    };
    for (const Case& c : cases) {
        size_t i = 0;
        int flt = -1;
        int64_t iv = 0xdeadbeef;
        double dv = -1.0;
        int ok = yep_json_number_scan(c.in, strlen(c.in), &i, &flt, &iv, &dv);
        ASSERT_EQ(ok, c.ok) << c.in;
        if (!c.ok) {
            continue;
        }
        EXPECT_EQ(flt, c.is_float) << c.in;
        if (c.is_float) {
            EXPECT_DOUBLE_EQ(dv, c.dv) << c.in;
        } else {
            EXPECT_EQ(iv, c.iv) << c.in;
        }
        /* the wrapper agrees on the verdict (same walk, no conversion) */
        size_t j = 0;
        EXPECT_EQ(yep_json_number(c.in, strlen(c.in), &j), c.ok) << c.in;
        if (c.ok) {
            EXPECT_EQ(j, i) << c.in;
        }
    }
}

TEST(JsonNumberScan, DelimiterRule) {
    /* "1x" is YAML, not JSON — the byte after a number must delimit */
    const char* bad[] = {"1x", "1true", "1null", "1\"s\""};
    for (const char* b : bad) {
        size_t i = 0;
        EXPECT_EQ(yep_json_number_scan(b, strlen(b), &i, NULL, NULL, NULL), 0) << b;
    }
    const char* good[] = {"1,", "1]", "1}", "1:", "1 ", "1\n"};
    for (const char* g : good) {
        size_t i = 0;
        EXPECT_EQ(yep_json_number_scan(g, strlen(g), &i, NULL, NULL, NULL), 1) << g;
    }
}

} // namespace

// The eight-digits SWAR path (simdjson's parse_eight_digits_unrolled,
// ported verbatim): long integers ride the 8-digit blocks.
TEST(JsonNumberScan, EightDigitSwarExactness) {
    struct {
        const char* src;
        int64_t iv;
        int shape;
    } cases[] = {
        {"12345678", 12345678, 0},
        {"9223372036854775807", INT64_MAX, 0},
        {"-9223372036854775808", INT64_MIN, 0},
        {"123456789012345678", 123456789012345678, 0},
        {"9999999999999999999999", 0, 2},      /* beyond int64: shape 2 */
        {"123456789012345678901234567", 0, 2}, /* >8 and >16 digits */
    };
    for (const auto& c : cases) {
        size_t i = 0;
        int64_t iv = 0;
        double dv = 0;
        int shape = -1;
        ASSERT_EQ(yep_json_number_scan(c.src, strlen(c.src), &i, &shape, &iv, &dv), 1) << c.src;
        EXPECT_EQ(shape, c.shape) << c.src;
        if (c.shape == 0) {
            EXPECT_EQ(iv, c.iv) << c.src;
        }
        if (c.shape == 2) {
            EXPECT_EQ(i, strlen(c.src)) << c.src; /* the full span scanned */
        }
    }
    /* the beyond-int64 double is the correctly-rounded approximation */
    size_t i = 0;
    int64_t iv = 0;
    double dv = 0;
    int shape = 0;
    ASSERT_EQ(yep_json_number_scan("9999999999999999999999", 22, &i, &shape, &iv, &dv), 1);
    EXPECT_DOUBLE_EQ(dv, 9999999999999999999999.0);
}

TEST(JsonNumberScan, IndexAtEndRejectsWithoutTouchingPastTheBuffer) {
    /* the exported primitives read p[*i] before any bounds check: a
     * caller handing *i == len (a number-typed token ending exactly at
     * the buffer end) walked one past. The guard is at ENTRY now. */
    char buf[] = {'1', '2', '3'};
    size_t i = 3; /* == len */
    EXPECT_EQ(yep_json_number_scan(buf, 3, &i, NULL, NULL, NULL), 0);
    EXPECT_EQ(yep_json_number_shape(buf, 3, &i, NULL), 0);
    EXPECT_EQ(yep_json_number(buf, 3, &i), 0);
    i = 2; /* the '-' slot of a bare '-' sentinel */
    buf[2] = '-';
    EXPECT_EQ(yep_json_number_scan(buf, 3, &i, NULL, NULL, NULL), 0);
    EXPECT_EQ(yep_json_number_shape(buf, 3, &i, NULL), 0);
}

/* issue #1962: the 80-byte NUM_BUF declined longer tokens and the scan
 * ignored the conversion verdict, leaving 0.0. A grammar-valid JSON
 * float must always convert like strtod — long fractions and huge
 * exponents included. */
TEST(JsonNumberScan, LongFractionAndExponentIssue1962) {
    /* the issue repro: 77 fraction digits -> -1.0e-77 (76 stays exact) */
    struct {
        const char* tag;
        std::string text;
        double want;
    } cases[] = {
        {"76-digit fraction", "-0." + std::string(75, '0') + "1", -1e-76},
        {"77-digit fraction", "-0." + std::string(76, '0') + "1", -1e-77},
        {"100-digit exponent", "1e" + std::string(100, '9'), INFINITY},
        {"negative 100-digit exponent", "-1e" + std::string(100, '9'), -INFINITY},
        /* JSONTestSuite i_number_huge_exp.json: 0.4e00669...999006 */
        {"json-suite huge_exp", "0.4e0066" + std::string(100, '9') + "6999000000", INFINITY},
        /* JSONTestSuite y_number_double_close_to_zero.json (-1.0e-78) */
        {"json-suite double_close_to_zero", "-0." + std::string(77, '0') + "1", -1e-78},
    };
    for (const auto& c : cases) {
        std::string doc = "[" + c.text + "]";
        size_t i = 1;
        int shape = -1;
        int64_t iv = 0;
        double dv = 0.0;
        ASSERT_EQ(yep_json_number_scan(doc.data(), doc.size(), &i, &shape, &iv, &dv), 1) << c.tag;
        EXPECT_EQ(shape, 1) << c.tag;
        EXPECT_EQ(i, doc.size() - 1) << c.tag;
        double want = strtod(c.text.c_str(), NULL);
        EXPECT_EQ(std::memcmp(&dv, &want, sizeof(double)), 0)
            << c.tag << " got " << dv << " want " << want;
        if (std::isinf(c.want)) {
            EXPECT_EQ(dv, c.want) << c.tag;
            EXPECT_EQ(std::signbit(dv), std::signbit(c.want)) << c.tag;
        } else {
            EXPECT_DOUBLE_EQ(dv, c.want) << c.tag;
        }
    }
    /* the DOM route (`Yeptris::JSON.load` rides parse_json): the 77-digit
     * fraction yields the tiny double, not 0.0 */
    {
        std::string doc = "[-0." + std::string(76, '0') + "1]";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(doc.data(), doc.size(), &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(d, nullptr);
        YeptrisNode root = yeptris_document_root(d, 0);
        ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_SEQUENCE);
        YeptrisNode elem = yeptris_node_seq_at(root, 0);
        double out = 0.0;
        ASSERT_EQ(yeptris_node_float(elem, &out), YEPTRIS_OK);
        EXPECT_EQ(out, -1.0e-77);
        yeptris_document_free(d);
    }
}

/* issue #1962: every length past the old NUM_BUF boundary converts to
 * the same double strtod does. */
TEST(JsonNumberScan, LongTokenMatchesStrtod) {
    auto check = [](const std::string& text) {
        size_t i = 0;
        int shape = -1;
        int64_t iv = 0;
        double dv = 0.0;
        ASSERT_EQ(yep_json_number_scan(text.c_str(), text.size(), &i, &shape, &iv, &dv), 1) << text;
        EXPECT_EQ(i, text.size()) << text;
        EXPECT_EQ(shape, 1) << text;
        double want = strtod(text.c_str(), NULL);
        if (std::isnan(want)) {
            EXPECT_TRUE(std::isnan(dv)) << text;
        } else {
            EXPECT_EQ(std::memcmp(&dv, &want, sizeof(double)), 0)
                << text << " got " << dv << " want " << want;
        }
    };
    /* fraction lengths around the old 80-byte boundary and beyond */
    for (int n : {70, 75, 76, 77, 78, 79, 80, 81, 100, 200, 600}) {
        check("-0." + std::string((size_t)n - 1, '0') + "1");
        check("0." + std::string((size_t)n - 1, '0') + "1");
    }
    /* 100-digit integer part with a fraction */
    check(std::string(100, '9') + ".5");
    check("-" + std::string(100, '9') + ".5");
    /* exponent digit counts 1..400 */
    for (int n = 1; n <= 400; n++) {
        std::string e((size_t)n, '9');
        check("1e" + e);
        check("1e-" + e);
        check("-1e+" + e);
    }
    /* randomized long mantissas/exponents */
    std::mt19937_64 rng(1962);
    for (int t = 0; t < 500; t++) {
        int intlen = 1 + (int)(rng() % 50);
        int fraclen = (int)(rng() % 200);
        std::string s = (rng() & 1) ? "-" : "";
        s += (char)('1' + (rng() % 9));
        for (int d = 1; d < intlen; d++) {
            s += (char)('0' + (rng() % 10));
        }
        if (fraclen > 0) {
            s += '.';
            for (int d = 0; d < fraclen; d++) {
                s += (char)('0' + (rng() % 10));
            }
        }
        int elen = (rng() % 5) == 0 ? 1 + (int)(rng() % 40) : 1 + (int)(rng() % 3);
        s += (rng() & 1) ? "e" : "E";
        s += (rng() & 1) ? "-" : "+";
        s += (char)('0' + (rng() % 10));
        for (int d = 1; d < elen; d++) {
            s += (char)('0' + (rng() % 10));
        }
        check(s);
    }
}
