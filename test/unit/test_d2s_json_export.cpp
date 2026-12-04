/* test_d2s_json_export.cpp — the exported JSON float printer (#1821).
 *
 * yeptris_d2s_json is the public face of the ONE printer every JSON
 * face rides: writer.c's canonical-scalar arm (the dnode walk) and
 * json_typed_token (the walk and the flat-tape write both). The SSOT
 * pin: for every double in the corpus the export's bytes ARE the bytes
 * yeptris_serialize_json_ex writes for the same double, on both
 * emitter routes — a binding that calls the export can never drift
 * from the library. Pinned alongside: the buffer contract (at most
 * YEPTRIS_D2S_JSON_MAX bytes, no NUL, exact round trip), the
 * non-finite precondition's words, and the json-gem byte shape by
 * table. */

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

#include <yeptris.h>
#include <yeptris/json.h>

namespace {

/* The float gates' boundary corpus (test_float.cpp
 * DoubleRoundtripBoundary) plus the json-gem shape's own corners: the
 * ".0" integral mark, the signed exponent, the plain-notation window
 * edges (1e-9 / 1e15), the grisu2 not-shortest face, the max finite. */
const double kCorpus[] = {
    0.0,
    -0.0, /* the sign survives the ".0" mark */
    1.0,
    -1.0,
    0.5,
    -0.5,
    0.1,
    -0.1,
    3.5,
    -1.5,
    123.456,
    1.0 / 3.0,
    2.0 / 3.0,
    4.9406564584124654e-324, /* min denormal (5e-324) */
    2.2250738585072009e-308, /* max denormal */
    2.2250738585072014e-308, /* min normal */
    1.7976931348623157e308,  /* max finite: the longest spelling */
    1.7976931348623155e308,
    9007199254740992.0, /* 2^53 */
    9007199254740993.0, /* 2^53+1 (rounded on load; still round-trips) */
    1e23,               /* grisu2's not-shortest face */
    1e-23,
    1234567890123456.0,
    5e-310,
    123.4567890123456789,
    3.14159265358979323846264338327950288,
    6.02214076e23,
    1.602176634e-19,
    1e21, /* the signed-exponent window */
    1e308,
    1e14,
    1e15, /* the plain-notation window's top edge */
    1e16,
    1e-4,
    1e-5,
    1e-6,
    1e-7,
    -1e-7,
    1e-9,  /* the plain-notation window's bottom edge */
    1e-10, /* the first signed exponent below it */
    1.2345678901234567e-9,
    -1.2345678901234566e-9, /* the longest finite spelling (28 bytes) */
    1.5e-5,
};

/* One parse, freed with the document (nothing leaks past a failed
 * assert — the parse-outside-EXPECT law). */
struct Doc {
    YeptrisDocument h{nullptr};
    YeptrisStatus status{YEPTRIS_ERROR_INTERNAL};
    explicit Doc(const std::string& src) {
        h = yeptris_parse_json(src.data(), src.size(), &status);
    }
    ~Doc() {
        if (h != nullptr) {
            yeptris_document_free(h);
        }
    }
    Doc(const Doc&) = delete;
    Doc& operator=(const Doc&) = delete;
};

/* One call into a buffer of MAX + 1 zeroed first. ok: the length is
 * positive, inside the documented max, and the sentinel at buf[len]
 * survived (the function writes no terminator of its own). */
struct Printed {
    int len{0};
    bool ok{false};
    std::string bytes;
};

Printed printed(double d) {
    Printed r;
    char buf[YEPTRIS_D2S_JSON_MAX + 1];
    std::memset(buf, 0, sizeof buf);
    r.len = yeptris_d2s_json(d, buf);
    r.ok = r.len > 0 && r.len <= YEPTRIS_D2S_JSON_MAX && buf[r.len] == '\0';
    if (r.ok) {
        r.bytes.assign(buf, (size_t)r.len);
    }
    return r;
}

/* The emitter's input text for the same double: %.17g always round
 * trips; ".0" keeps an integral spelling a JSON float token (the
 * scanner tags "-0" an int and the emitter would keep that text). */
std::string source(double d) {
    char t[64];
    std::snprintf(t, sizeof t, "%.17g", d);
    std::string s(t);
    if (s.find('.') == std::string::npos && s.find('e') == std::string::npos) {
        s += ".0";
    }
    return s;
}

uint64_t next_u64(uint64_t& s) {
    s += 0x9E3779B97F4A7C15ull;
    uint64_t z = s;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/* strtod over the printed bytes must return the very double — the
 * round-trip leg of the contract. */
bool round_trips(const Printed& r, double d) {
    const double back = std::strtod(r.bytes.c_str(), nullptr);
    return std::memcmp(&back, &d, 8) == 0;
}

} // namespace

/* The contract on the declaration: a positive length inside the
 * documented max, no terminator written (the sentinel survives), and
 * the bytes parse back to the exact double — over the corpus and a
 * random sweep of the finite range. */
TEST(D2sJsonExport, BufferContractAndRoundTrip) {
    for (double d : kCorpus) {
        const Printed r = printed(d);
        EXPECT_TRUE(r.ok) << "len " << r.len << " for input " << source(d);
        ASSERT_GT(r.len, 0);
        EXPECT_TRUE(round_trips(r, d)) << r.bytes << " for input " << source(d);
    }

    uint64_t s = 0xD2D2A0B1DE2121ull;
    int worst = 0;
    for (int i = 0; i < 50000; i++) {
        uint64_t bits = next_u64(s);
        double d;
        std::memcpy(&d, &bits, 8);
        if (!std::isfinite(d)) {
            continue;
        }
        const Printed r = printed(d);
        ASSERT_TRUE(r.ok) << "len " << r.len << ", input " << source(d);
        if (r.len > worst) {
            worst = r.len;
        }
        ASSERT_TRUE(round_trips(r, d)) << r.bytes << ", input " << source(d);
    }
    /* the measured maximum over the finite range, derived from the emit
     * windows: the longest plain-notation spelling is a signed value at
     * the window's bottom edge — the sign, "0.", |K| - 17 zeros and 17
     * digits with |K| <= 9 + 17 - 1 ("-0.0000000012345678901234566", 28);
     * the scientific arm tops out at 24. The 32 the contract documents
     * is headroom, never a reached bound. */
    EXPECT_EQ(worst, 28);
}

/* The SSOT pin: the export's bytes ARE the JSON serializer's bytes for
 * the same double — on the lazy flat-tape route (a fresh parse writes
 * from the records) AND on the materialized dnode walk (the tree the
 * first DOM access builds) — the two emitter arms both ride the one
 * printer the export delegates to. */
TEST(D2sJsonExport, SpellsWhatTheJsonSerializerSpells) {
    for (double d : kCorpus) {
        const std::string text = source(d);
        /* the premise: the emitter's strtod of this text is exactly d */
        const double premise = std::strtod(text.c_str(), nullptr);
        ASSERT_EQ(std::memcmp(&premise, &d, 8), 0) << text;

        const Printed r = printed(d);
        ASSERT_TRUE(r.ok) << text;
        const std::string want = "[" + r.bytes + "]\n";
        const std::string src = "[" + text + "]";

        Doc doc(src);
        ASSERT_NE(doc.h, nullptr) << src << ": status " << doc.status;

        size_t len = 0;
        char* lazy = yeptris_serialize_json_ex(doc.h, &len, 1);
        const std::string lazy_bytes = lazy ? std::string(lazy, len) : std::string();
        yeptris_free(lazy);

        /* materializing: the next serialize takes the dnode walk */
        YeptrisNode root = yeptris_document_root(doc.h, 0);
        size_t len2 = 0;
        char* dom = root ? yeptris_serialize_json_ex(doc.h, &len2, 1) : nullptr;
        const std::string dom_bytes = dom ? std::string(dom, len2) : std::string();
        yeptris_free(dom);

        EXPECT_EQ(lazy_bytes, want) << "the tape route, input " << text;
        EXPECT_EQ(dom_bytes, want) << "the dnode walk, input " << text;
    }
}

/* The byte shape by table — the json-gem's (JSON.generate on
 * json >= 2.10): the ".0" integral mark, the signed exponent, the
 * plain-notation window's edges, and grisu2's not-shortest face. */
TEST(D2sJsonExport, PinnedJsonGemShape) {
    struct Pin {
        double d;
        const char* bytes;
    };
    const Pin pins[] = {
        {0.0, "0.0"},
        {-0.0, "-0.0"},
        {1.0, "1.0"},
        {0.1, "0.1"},
        {3.5, "3.5"},
        {-1.5, "-1.5"},
        {123.456, "123.456"},
        {1e21, "1e+21"},
        {1e308, "1e+308"},
        {1e14, "100000000000000.0"},
        {1e15, "1e+15"},
        {1e16, "1e+16"},
        {1e-7, "0.0000001"},
        {1e-6, "0.000001"},
        {1e-5, "0.00001"},
        {1e-9, "0.000000001"},
        {1e-10, "1e-10"},
        {-1.2345678901234566e-9, "-0.0000000012345678901234566"}, /* the longest: 28 */
        {5e-324, "5e-324"},
        {2.2250738585072014e-308, "2.2250738585072014e-308"},
        {1.7976931348623157e308, "1.7976931348623157e+308"},
        {1e23, "9.999999999999999e+22"}, /* grisu2: JSON.generate's own bytes */
    };
    for (const Pin& p : pins) {
        const Printed r = printed(p.d);
        ASSERT_TRUE(r.ok);
        EXPECT_EQ(r.bytes, std::string(p.bytes)) << "input " << source(p.d);
    }
}

/* The documented precondition: non-finite input is the caller's to
 * reject — the printer renders the words, never a JSON number. */
TEST(D2sJsonExport, NonFiniteRendersTheWordsTheCallerMustReject) {
    const Printed inf = printed(std::numeric_limits<double>::infinity());
    const Printed ninf = printed(-std::numeric_limits<double>::infinity());
    const Printed nan = printed(std::numeric_limits<double>::quiet_NaN());
    ASSERT_TRUE(inf.ok && ninf.ok && nan.ok);
    EXPECT_EQ(inf.bytes, "inf");
    EXPECT_EQ(inf.len, 3);
    EXPECT_EQ(ninf.bytes, "-inf");
    EXPECT_EQ(ninf.len, 4);
    EXPECT_EQ(nan.bytes, "nan");
    EXPECT_EQ(nan.len, 3);
}
