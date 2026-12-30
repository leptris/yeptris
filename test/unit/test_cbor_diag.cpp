/* test_cbor_diag.cpp — RFC 8949 s8 diagnostic notation (#1998):
 * yeptris_cbor_diag / yeptris_cbor_diag_into (bytes -> text) and
 * yeptris_cbor_diag_parse (text -> bytes, the round-trip twin).
 *
 * Pins the s8/s8.1 examples verbatim, the Appendix A diagnostic column
 * (every row), the exact round-trip parse(diag(x)) == x (Appendix A
 * rows; the non-preferred float widths normalize to the preferred
 * half form), the Appendix F rejects on both faces, the depth guard,
 * the argument/sizing contracts, and the fuzz corpus sweep. */
#include <gtest/gtest.h>

#ifndef _WIN32
#include <dirent.h>
#endif

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <string>
#include <vector>

#include <yeptris.h>
#include <yeptris/cbor.h>

#ifndef TEST_CBOR_FUZZ_CORPUS_DIR
#define TEST_CBOR_FUZZ_CORPUS_DIR ""
#endif

namespace {

std::vector<uint8_t> hx(const std::string& s) {
    std::vector<uint8_t> out;
    auto v = [](char c) -> int {
        return c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c - '0';
    };
    for (size_t i = 0; i + 1 < s.size(); i += 2) {
        out.push_back((uint8_t)((v(s[i]) << 4) | v(s[i + 1])));
    }
    return out;
}

std::string to_hex(const std::string& b) {
    static const char H[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < b.size(); i++) {
        unsigned char c = (unsigned char)b[i];
        s.push_back(H[c >> 4]);
        s.push_back(H[c & 15]);
    }
    return s;
}

std::string to_hex(const std::vector<uint8_t>& b) {
    return to_hex(std::string(b.begin(), b.end()));
}

struct D {
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    std::string text;
    bool ok = false;
};

D run_diag(const std::vector<uint8_t>& bytes, uint32_t opts = 0) {
    D r;
    size_t len = 0;
    char* out = yeptris_cbor_diag(bytes.data(), bytes.size(), opts, &len, &r.st);
    if (out != nullptr) {
        r.text.assign(out, len);
        r.ok = true;
        free(out);
    }
    return r;
}

struct P {
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    std::string bytes;
    bool ok = false;
};

P run_parse(const std::string& text) {
    P r;
    size_t len = 0;
    char* out = yeptris_cbor_diag_parse(text.data(), text.size(), 0, &len, &r.st);
    if (out != nullptr) {
        r.bytes.assign(out, len);
        r.ok = true;
        free(out);
    }
    return r;
}

void expect_diag(const char* in_hex, const char* want, uint32_t opts = 0) {
    D r = run_diag(hx(in_hex), opts);
    ASSERT_TRUE(r.ok) << in_hex << " status " << (int)r.st;
    EXPECT_EQ(r.text, want) << in_hex;
}

void expect_diag_err(const char* in_hex, YeptrisStatus want) {
    D r = run_diag(hx(in_hex));
    EXPECT_FALSE(r.ok) << in_hex;
    EXPECT_EQ(r.st, want) << in_hex;
    uint32_t line = 0, col = 0;
    const char* msg = yeptris_last_error(&line, &col);
    ASSERT_NE(msg, nullptr);
    EXPECT_NE(strlen(msg), 0u) << in_hex;
}

void expect_parse(const char* text, const char* want_hex) {
    P r = run_parse(text);
    ASSERT_TRUE(r.ok) << text << " status " << (int)r.st;
    EXPECT_EQ(to_hex(r.bytes), want_hex) << text;
}

void expect_parse_err(const char* text, YeptrisStatus want) {
    P r = run_parse(text);
    EXPECT_FALSE(r.ok) << text;
    EXPECT_EQ(r.st, want) << text;
    uint32_t line = 0, col = 0;
    const char* msg = yeptris_last_error(&line, &col);
    ASSERT_NE(msg, nullptr);
    EXPECT_NE(strlen(msg), 0u) << text;
}

} // namespace

// ---- RFC 8949 s8 / s8.1 examples verbatim ------------------------------

TEST(CborDiag, Rfc8949Section8Examples) {
    // s8: the tag examples
    expect_diag("c074323031332d30332d32315432303a30343a30305a", "0(\"2013-03-21T20:04:00Z\")");
    expect_diag("c11a514b67b0", "1(1363896240)");
    // s8: the byte string base16 spelling, and the unassigned simple value
    expect_diag("4412345678", "h'12345678'");
    expect_diag("f82a", "simple(42)");
    // s8.1: the indefinite-length array indicator
    expect_diag("9f0102ff", "[_ 1, 2]");
    // s8.1: the detailed chunk forms
    expect_diag("5f420123424567ff", "(_ h'0123', h'4567')");
    expect_diag("7f63666f6f63626172ff", "(_ \"foo\", \"bar\")");
    // s8.1: the zero-chunk indefinite spellings
    expect_diag("5fff", "''_");
    expect_diag("7fff", "\"\"_");
    // s8.1: the empty-chunk encodings are not the zero-chunk spellings
    expect_diag("5f40ff", "(_ h'')");
    expect_diag("7f60ff", "(_ \"\")");
}

TEST(CborDiagParse, Rfc8949Section8Examples) {
    // s8: tags, byte strings (all four base encodings), simple values
    expect_parse("0(\"2013-03-21T20:04:00Z\")", "c074323031332d30332d32315432303a30343a30305a");
    expect_parse("1(1363896240)", "c11a514b67b0");
    expect_parse("h'12345678'", "4412345678");
    expect_parse("b32'CI2FM6A'", "4412345678");
    expect_parse("b64'EjRWeA'", "4412345678");
    expect_parse("simple(42)", "f82a");
    // s8.1: the indefinite array form
    expect_parse("[_ 1, 2]", "9f0102ff");
    // s8.1: the width indicators of the 1.5 example
    expect_parse("1.5_1", "f93e00");
    expect_parse("1.5_3", "fb3ff8000000000000");
    // s8.1: the chunk forms and the zero-chunk spellings
    expect_parse("(_ h'0123', h'4567')", "5f420123424567ff");
    expect_parse("(_ \"foo\", \"bar\")", "7f63666f6f63626172ff");
    expect_parse("''_", "5fff");
    expect_parse("\"\"_", "7fff");
    expect_parse("(_ '')", "5f40ff");
    expect_parse("(_ \"\")", "7f60ff");
}

// ---- RFC 8949 Appendix A (Table 6) diagnostic column --------------------

TEST(CborDiag, AppendixA) {
    struct Row {
        const char* in;
        const char* diag;
    };
    // The Appendix A diagnostic column. Two float rows use the house
    // shortest printer's JSON-equivalent spellings where the RFC table
    // prints another equivalent form ("5.960464477539063e-8" /
    // "0.00006103515625" — both parse to the same bytes; see
    // AppendixADiagnosticSpellings below).
    const Row rows[] = {
        // integers
        {"00", "0"},
        {"01", "1"},
        {"0a", "10"},
        {"17", "23"},
        {"1818", "24"},
        {"1819", "25"},
        {"1864", "100"},
        {"1903e8", "1000"},
        {"1a000f4240", "1000000"},
        {"1b000000e8d4a51000", "1000000000000"},
        {"1bffffffffffffffff", "18446744073709551615"},
        {"c249010000000000000000", "2(h'010000000000000000')"},
        {"3bffffffffffffffff", "-18446744073709551616"},
        {"c349010000000000000000", "3(h'010000000000000000')"},
        {"20", "-1"},
        {"29", "-10"},
        {"3863", "-100"},
        {"3903e7", "-1000"},
        // floats
        {"f90000", "0.0"},
        {"f98000", "-0.0"},
        {"f93c00", "1.0"},
        {"fb3ff199999999999a", "1.1"},
        {"f93e00", "1.5"},
        {"f97bff", "65504.0"},
        {"fa47c35000", "100000.0"},
        {"fa7f7fffff", "3.4028234663852886e+38"},
        {"fb7e37e43c8800759c", "1.0e+300"},
        {"f90001", "5.960464477539063e-08"},
        {"f90400", "6.103515625e-05"},
        {"f9c400", "-4.0"},
        {"fbc010666666666666", "-4.1"},
        {"f97c00", "Infinity"},
        {"f97e00", "NaN"},
        {"f9fc00", "-Infinity"},
        {"fa7f800000", "Infinity"},
        {"fa7fc00000", "NaN"},
        {"faff800000", "-Infinity"},
        {"fb7ff0000000000000", "Infinity"},
        {"fb7ff8000000000000", "NaN"},
        {"fbfff0000000000000", "-Infinity"},
        // simple values
        {"f4", "false"},
        {"f5", "true"},
        {"f6", "null"},
        {"f7", "undefined"},
        {"f0", "simple(16)"},
        {"f8ff", "simple(255)"},
        // tagged
        {"c074323031332d30332d32315432303a30343a30305a", "0(\"2013-03-21T20:04:00Z\")"},
        {"c11a514b67b0", "1(1363896240)"},
        {"c1fb41d452d9ec200000", "1(1363896240.5)"},
        {"d74401020304", "23(h'01020304')"},
        {"d818456449455446", "24(h'6449455446')"},
        {"d82076687474703a2f2f7777772e6578616d706c652e636f6d", "32(\"http://www.example.com\")"},
        // strings
        {"40", "h''"},
        {"4401020304", "h'01020304'"},
        {"60", "\"\""},
        {"6161", "\"a\""},
        {"6449455446", "\"IETF\""},
        {"62225c", "\"\\\"\\\\\""},
        {"62c3bc", "\"\xc3\xbc\""},
        {"63e6b0b4", "\"\xe6\xb0\xb4\""},
        {"64f0908591", "\"\xf0\x90\x85\x91\""},
        // arrays
        {"80", "[]"},
        {"83010203", "[1, 2, 3]"},
        {"8301820203820405", "[1, [2, 3], [4, 5]]"},
        {"98190102030405060708090a0b0c0d0e0f101112131415161718181819",
         "[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, "
         "25]"},
        // maps
        {"a0", "{}"},
        {"a201020304", "{1: 2, 3: 4}"},
        {"a26161016162820203", "{\"a\": 1, \"b\": [2, 3]}"},
        {"826161a161626163", "[\"a\", {\"b\": \"c\"}]"},
        {"a56161614161626142616361436164614461656145",
         "{\"a\": \"A\", \"b\": \"B\", \"c\": \"C\", \"d\": \"D\", \"e\": \"E\"}"},
        // indefinite-length
        {"5f42010243030405ff", "(_ h'0102', h'030405')"},
        {"7f657374726561646d696e67ff", "(_ \"strea\", \"ming\")"},
        {"9fff", "[_ ]"},
        {"9f018202039f0405ffff", "[_ 1, [2, 3], [_ 4, 5]]"},
        {"9f01820203820405ff", "[_ 1, [2, 3], [4, 5]]"},
        {"83018202039f0405ff", "[1, [2, 3], [_ 4, 5]]"},
        {"83019f0203ff820405", "[1, [_ 2, 3], [4, 5]]"},
        {"9f0102030405060708090a0b0c0d0e0f101112131415161718181819ff",
         "[_ 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, "
         "24, 25]"},
        {"bf61610161629f0203ffff", "{_ \"a\": 1, \"b\": [_ 2, 3]}"},
        {"826161bf61626163ff", "[\"a\", {_ \"b\": \"c\"}]"},
        {"bf6346756ef563416d7421ff", "{_ \"Fun\": true, \"Amt\": -2}"},
        // the empty indefinite map
        {"bfff", "{_ }"},
    };
    for (const Row& r : rows) {
        expect_diag(r.in, r.diag);
    }
}

TEST(CborDiag, AppendixAAsciiMode) {
    // RFC 8949 Appendix A's ASCII-only \uXXXX forms (the default emits
    // the same strings as native UTF-8 — see AppendixA).
    expect_diag("62c3bc", "\"\\u00fc\"", YEPTRIS_CBOR_DIAG_ASCII);
    expect_diag("63e6b0b4", "\"\\u6c34\"", YEPTRIS_CBOR_DIAG_ASCII);
    expect_diag("64f0908591", "\"\\ud800\\udd51\"", YEPTRIS_CBOR_DIAG_ASCII);
    // ASCII-only input is unchanged by the flag
    expect_diag("62225c", "\"\\\"\\\\\"", YEPTRIS_CBOR_DIAG_ASCII);
    expect_diag("6449455446", "\"IETF\"", YEPTRIS_CBOR_DIAG_ASCII);
}

TEST(CborDiag, AppendixARoundTripExact) {
    // parse(diag(x)) == x for every Appendix A row, except the
    // non-preferred float widths (the parser emits the preferred
    // half form, as the canonical encoder does).
    struct Row {
        const char* in;
        const char* out;
    };
    const Row rows[] = {
        {"00", "00"},
        {"01", "01"},
        {"0a", "0a"},
        {"17", "17"},
        {"1818", "1818"},
        {"1819", "1819"},
        {"1864", "1864"},
        {"1903e8", "1903e8"},
        {"1a000f4240", "1a000f4240"},
        {"1b000000e8d4a51000", "1b000000e8d4a51000"},
        {"1bffffffffffffffff", "1bffffffffffffffff"},
        {"c249010000000000000000", "c249010000000000000000"},
        {"3bffffffffffffffff", "3bffffffffffffffff"},
        {"c349010000000000000000", "c349010000000000000000"},
        {"20", "20"},
        {"29", "29"},
        {"3863", "3863"},
        {"3903e7", "3903e7"},
        {"f90000", "f90000"},
        {"f98000", "f98000"},
        {"f93c00", "f93c00"},
        {"fb3ff199999999999a", "fb3ff199999999999a"},
        {"f93e00", "f93e00"},
        {"f97bff", "f97bff"},
        {"fa47c35000", "fa47c35000"},
        {"fa7f7fffff", "fa7f7fffff"},
        {"fb7e37e43c8800759c", "fb7e37e43c8800759c"},
        {"f90001", "f90001"},
        {"f90400", "f90400"},
        {"f9c400", "f9c400"},
        {"fbc010666666666666", "fbc010666666666666"},
        {"f97c00", "f97c00"},
        {"f97e00", "f97e00"},
        {"f9fc00", "f9fc00"},
        {"fa7f800000", "f97c00"},
        {"fa7fc00000", "f97e00"},
        {"faff800000", "f9fc00"},
        {"fb7ff0000000000000", "f97c00"},
        {"fb7ff8000000000000", "f97e00"},
        {"fbfff0000000000000", "f9fc00"},
        {"f4", "f4"},
        {"f5", "f5"},
        {"f6", "f6"},
        {"f7", "f7"},
        {"f0", "f0"},
        {"f8ff", "f8ff"},
        {"c074323031332d30332d32315432303a30343a30305a",
         "c074323031332d30332d32315432303a30343a30305a"},
        {"c11a514b67b0", "c11a514b67b0"},
        {"c1fb41d452d9ec200000", "c1fb41d452d9ec200000"},
        {"d74401020304", "d74401020304"},
        {"d818456449455446", "d818456449455446"},
        {"d82076687474703a2f2f7777772e6578616d706c652e636f6d",
         "d82076687474703a2f2f7777772e6578616d706c652e636f6d"},
        {"40", "40"},
        {"4401020304", "4401020304"},
        {"60", "60"},
        {"6161", "6161"},
        {"6449455446", "6449455446"},
        {"62225c", "62225c"},
        {"62c3bc", "62c3bc"},
        {"63e6b0b4", "63e6b0b4"},
        {"64f0908591", "64f0908591"},
        {"80", "80"},
        {"83010203", "83010203"},
        {"8301820203820405", "8301820203820405"},
        {"98190102030405060708090a0b0c0d0e0f101112131415161718181819",
         "98190102030405060708090a0b0c0d0e0f101112131415161718181819"},
        {"a0", "a0"},
        {"a201020304", "a201020304"},
        {"a26161016162820203", "a26161016162820203"},
        {"826161a161626163", "826161a161626163"},
        {"a56161614161626142616361436164614461656145",
         "a56161614161626142616361436164614461656145"},
        {"5f42010243030405ff", "5f42010243030405ff"},
        {"7f657374726561646d696e67ff", "7f657374726561646d696e67ff"},
        {"9fff", "9fff"},
        {"9f018202039f0405ffff", "9f018202039f0405ffff"},
        {"9f01820203820405ff", "9f01820203820405ff"},
        {"83018202039f0405ff", "83018202039f0405ff"},
        {"83019f0203ff820405", "83019f0203ff820405"},
        {"9f0102030405060708090a0b0c0d0e0f101112131415161718181819ff",
         "9f0102030405060708090a0b0c0d0e0f101112131415161718181819ff"},
        {"bf61610161629f0203ffff", "bf61610161629f0203ffff"},
        {"826161bf61626163ff", "826161bf61626163ff"},
        {"bf6346756ef563416d7421ff", "bf6346756ef563416d7421ff"},
        {"bfff", "bfff"},
    };
    for (const Row& r : rows) {
        D d = run_diag(hx(r.in));
        ASSERT_TRUE(d.ok) << r.in;
        P p = run_parse(d.text);
        ASSERT_TRUE(p.ok) << r.in << " text=" << d.text;
        EXPECT_EQ(to_hex(p.bytes), r.out) << r.in << " text=" << d.text;
    }
}

TEST(CborDiag, AppendixADiagnosticSpellings) {
    // The RFC 8949 Appendix A verbatim float spellings that differ from
    // the house shortest printer parse to the same bytes.
    expect_parse("5.960464477539063e-8", "f90001");
    expect_parse("0.00006103515625", "f90400");
    expect_parse("3.4028234663852886e+38", "fa7f7fffff");
    expect_parse("1.0e+300", "fb7e37e43c8800759c");
}

// ---- indefinite forms, chunk streaming ---------------------------------

TEST(CborDiag, IndefiniteForms) {
    // empty containers of both shapes
    expect_diag("9fff", "[_ ]");
    expect_diag("bfff", "{_ }");
    expect_diag("80", "[]");
    expect_diag("a0", "{}");
    // chunk streaming preserves the chunk boundaries
    expect_diag("5f40420102ff", "(_ h'', h'0102')");
    expect_diag("7f606161ff", "(_ \"\", \"a\")");
    expect_diag("5f420102420304420506ff", "(_ h'0102', h'0304', h'0506')");
    // nested indefinite containers
    expect_diag("9f9f01ffff", "[_ [_ 1]]");
    expect_diag("bf61619f00ffff", "{_ \"a\": [_ 0]}");
    // the forms round-trip exactly
    const char* rows[] = {"5f40420102ff", "7f606161ff",     "5f420102420304420506ff",
                          "9f9f01ffff",   "bf61619f00ffff", "5f40ff",
                          "7f60ff"};
    for (const char* in : rows) {
        D d = run_diag(hx(in));
        ASSERT_TRUE(d.ok) << in;
        P p = run_parse(d.text);
        ASSERT_TRUE(p.ok) << in << " text=" << d.text;
        EXPECT_EQ(to_hex(p.bytes), in) << in << " text=" << d.text;
    }
}

TEST(CborDiag, IndefiniteRejects) {
    // malformed indefinite forms (Appendix F.1 subkinds 3-4)
    for (const char* h : {"5f00ff", "5f21ff", "5f6100ff", "5f80ff", "5fa0ff", "5fc000ff", "5fe0ff",
                          "7f4100ff", "5f5f4100ffff", "7f7f6100ffff", "5f4100", "7f6100"}) {
        expect_diag_err(h, YEPTRIS_ERROR_PARSE);
    }
    for (const char* h : {"ff", "81ff", "8200ff", "a1ff", "a1ff00", "a100ff", "a20000ff", "9f81ff",
                          "bf00ff", "bf000000ff"}) {
        expect_diag_err(h, YEPTRIS_ERROR_PARSE);
    }
    // the parser's parallel rejects
    expect_parse_err("(_ )", YEPTRIS_ERROR_PARSE);
    expect_parse_err("(_ h'01',)", YEPTRIS_ERROR_PARSE);
    expect_parse_err("(_ h'01', \"a\")", YEPTRIS_ERROR_PARSE);
    expect_parse_err("(_ \"a\", h'01')", YEPTRIS_ERROR_PARSE);
    expect_parse_err("[_ 1, 2", YEPTRIS_ERROR_PARSE);
    expect_parse_err("{_ \"a\": 1", YEPTRIS_ERROR_PARSE);
    expect_parse_err("(_ h'01'", YEPTRIS_ERROR_PARSE);
}

// ---- integers, tags, simple values --------------------------------------

TEST(CborDiag, IntegersAndTags) {
    expect_diag("3bffffffffffffffff", "-18446744073709551616");
    expect_diag("3bfffffffffffffffe", "-18446744073709551615");
    expect_diag("c0c100", "0(1(0))");
    expect_diag("d9d9f700", "55799(0)");

    expect_parse("18446744073709551615", "1bffffffffffffffff");
    expect_parse("-18446744073709551616", "3bffffffffffffffff");
    expect_parse("-18446744073709551615", "3bfffffffffffffffe");
    expect_parse("-1", "20");
    expect_parse("-0", "00");
    expect_parse("0(1(0))", "c0c100");
    expect_parse("55799(0)", "d9d9f700");
    expect_parse("18446744073709551615(0)", "dbffffffffffffffff00");
    expect_parse("24(h'6449455446')", "d818456449455446");

    expect_parse_err("18446744073709551616", YEPTRIS_ERROR_PARSE);
    expect_parse_err("-18446744073709551617", YEPTRIS_ERROR_PARSE);
    expect_parse_err("18446744073709551616(0)", YEPTRIS_ERROR_PARSE);
    expect_parse_err("0(", YEPTRIS_ERROR_PARSE);
    expect_parse_err("0(1", YEPTRIS_ERROR_PARSE);
    expect_parse_err("-1(0)", YEPTRIS_ERROR_PARSE);
}

TEST(CborDiag, SimpleValues) {
    expect_diag("e0", "simple(0)");
    expect_diag("f3", "simple(19)");
    expect_diag("f820", "simple(32)");
    expect_diag("f8ff", "simple(255)");

    expect_parse("simple(0)", "e0");
    expect_parse("simple(19)", "f3");
    expect_parse("simple(32)", "f820");
    expect_parse("simple(255)", "f8ff");
    expect_parse("false", "f4");
    expect_parse("true", "f5");
    expect_parse("null", "f6");
    expect_parse("undefined", "f7");

    for (const char* t : {"simple(20)", "simple(21)", "simple(22)", "simple(23)", "simple(24)",
                          "simple(31)", "simple(256)", "simple()", "simple(-1)", "simple(1x)"}) {
        expect_parse_err(t, YEPTRIS_ERROR_PARSE);
    }
    expect_diag_err("f800", YEPTRIS_ERROR_PARSE);
    expect_diag_err("f81f", YEPTRIS_ERROR_PARSE);
    expect_diag_err("fc", YEPTRIS_ERROR_PARSE);
    expect_diag_err("fe", YEPTRIS_ERROR_PARSE);
}

TEST(CborDiag, FloatSpellingsAndIndicators) {
    expect_parse("NaN", "f97e00");
    expect_parse("Infinity", "f97c00");
    expect_parse("-Infinity", "f9fc00");
    expect_parse("0.0", "f90000");
    expect_parse("-0.0", "f98000");
    expect_parse("1.5", "f93e00");
    expect_parse("1.5_1", "f93e00");
    expect_parse("1.5_2", "fa3fc00000");
    expect_parse("1.5_3", "fb3ff8000000000000");
    expect_parse("Infinity_2", "fa7f800000");
    expect_parse("Infinity_3", "fb7ff0000000000000");
    expect_parse("1.0e+300", "fb7e37e43c8800759c");
    // a width hint narrower than the value needs is refused
    expect_parse_err("100000.0_1", YEPTRIS_ERROR_PARSE);
    expect_parse_err("1e400", YEPTRIS_ERROR_PARSE);
    expect_parse_err("1.", YEPTRIS_ERROR_PARSE);
    expect_parse_err("01", YEPTRIS_ERROR_PARSE);
    expect_parse_err(".5", YEPTRIS_ERROR_PARSE);
    expect_parse_err("1e", YEPTRIS_ERROR_PARSE);
    expect_parse_err("-", YEPTRIS_ERROR_PARSE);
}

// ---- text strings and escapes --------------------------------------------

TEST(CborDiag, TextEscapes) {
    // the nine bytes 08 0c 0a 0d 09 00 1f 22 5c escape to the JSON forms
    const char* in_hex = "69080c0a0d09001f225c";
    const std::string want = "\"\\b\\f\\n\\r\\t\\u0000\\u001f\\\"\\\\\"";
    expect_diag(in_hex, want.c_str());
    // emitter -> parser round-trip is exact
    P p = run_parse(want);
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(to_hex(p.bytes), in_hex);

    // DEL passes through raw (JSON permits it)
    expect_diag("617f", "\"\x7f\"");
    // escapes decode
    expect_parse("\"\\u00fc\"", "62c3bc");
    expect_parse("\"\\u6c34\"", "63e6b0b4");
    expect_parse("\"\\ud800\\udd51\"", "64f0908591");
    expect_parse("\"\\/\"", "612f");
    expect_parse("\"\\u0041\"", "6141");
    expect_parse("\"\\u0000\"", "6100");
    expect_parse("\"\\u001f\"", "611f");
    expect_parse("\"\\b\\f\\n\\r\\t\"", "65080c0a0d09");

    // invalid UTF-8 in a text string: emitter and parser both report ENCODING
    expect_diag_err("62c328", YEPTRIS_ERROR_ENCODING);
    expect_diag_err("7f62c328ff", YEPTRIS_ERROR_ENCODING);
    P bad = run_parse("\"\xc3\x28\"");
    EXPECT_FALSE(bad.ok);
    EXPECT_EQ(bad.st, YEPTRIS_ERROR_ENCODING);

    // malformed escapes / control bytes
    for (const char* t :
         {"\"\\ud800\"", "\"\\udc00\"", "\"\\u00\"", "\"\\x\"", "\"abc", "\"\\\"", "\"a\nb\""}) {
        expect_parse_err(t, YEPTRIS_ERROR_PARSE);
    }
    // a raw 0x01 byte inside the quotes is an unescaped control character
    P ctl = run_parse(std::string("\"\x01\""));
    EXPECT_FALSE(ctl.ok);
    EXPECT_EQ(ctl.st, YEPTRIS_ERROR_PARSE);
}

// ---- maps: container keys, duplicates, bytes keys ------------------------

TEST(CborDiag, MapsCarryAnyWellFormedKey) {
    // the diagnostic face is a byte-level renderer: a container key and
    // duplicate keys (which the DOM decode face refuses / collapses) render
    expect_diag("a1810102", "{[1]: 2}");
    expect_diag("a2616101616102", "{\"a\": 1, \"a\": 2}");
    expect_diag("a141ff02", "{h'ff': 2}");
    expect_diag("a1f5a1616101", "{true: {\"a\": 1}}");

    expect_parse("{[1]: 2}", "a1810102");
    expect_parse("{\"a\": 1, \"a\": 2}", "a2616101616102");
    expect_parse("{h'ff': 2}", "a141ff02");
    expect_parse("{true: {\"a\": 1}}", "a1f5a1616101");
}

// ---- malformed CBOR (RFC 8949 Appendix F.1) -------------------------------

TEST(CborDiag, AppendixFRejects) {
    // end of input in a head
    for (const char* h : {"18", "19", "1a", "1b", "1901", "1a0102", "1b01020304050607", "38", "58",
                          "78", "98", "9a01ff00", "b8", "d8", "f8", "f900", "fa0000", "fb000000"}) {
        expect_diag_err(h, YEPTRIS_ERROR_PARSE);
    }
    // definite-length strings with short data
    for (const char* h : {"41", "61", "5affffffff00", "5bffffffffffffffff010203", "7affffffff00",
                          "7b7fffffffffffffff010203"}) {
        expect_diag_err(h, YEPTRIS_ERROR_PARSE);
    }
    // definite maps/arrays not closed with enough items
    for (const char* h :
         {"81", "81818181818181818181", "8200", "a1", "a20102", "a100", "a2000000"}) {
        expect_diag_err(h, YEPTRIS_ERROR_PARSE);
    }
    // tag number not followed by tag content
    expect_diag_err("c0", YEPTRIS_ERROR_PARSE);
    // indefinite maps/arrays not closed by break
    for (const char* h : {"9f", "9f0102", "bf", "bf01020102", "819f", "9f8000", "9f9f9f9f9fffffff",
                          "9f819f819f9ffffff"}) {
        expect_diag_err(h, YEPTRIS_ERROR_PARSE);
    }
    // reserved additional information
    for (const char* h : {"1c", "1d", "1e", "3c", "3d", "3e", "5c", "5d", "5e", "7c", "7d", "7e",
                          "9c", "9d", "9e", "bc", "bd", "be", "dc", "dd", "de", "fc", "fd", "fe"}) {
        expect_diag_err(h, YEPTRIS_ERROR_PARSE);
    }
    // reserved two-byte simple values
    for (const char* h : {"f800", "f801", "f818", "f81f"}) {
        expect_diag_err(h, YEPTRIS_ERROR_PARSE);
    }
    // additional information 31 with major type 0, 1, 6
    for (const char* h : {"1f", "3f", "df"}) {
        expect_diag_err(h, YEPTRIS_ERROR_PARSE);
    }
    // too much data
    expect_diag_err("0102", YEPTRIS_ERROR_PARSE);
    expect_diag_err("810102", YEPTRIS_ERROR_PARSE);
    // empty input is a truncated head
    expect_diag_err("", YEPTRIS_ERROR_PARSE);
}

TEST(CborDiag, DepthGuard) {
    // 1000 nested arrays with a scalar leaf is accepted by both faces
    std::string ok_hex;
    for (int k = 0; k < 1000; k++) {
        ok_hex += "81";
    }
    ok_hex += "00";
    D okd = run_diag(hx(ok_hex));
    EXPECT_TRUE(okd.ok) << "status " << (int)okd.st;
    P okp = run_parse(okd.text);
    ASSERT_TRUE(okp.ok);
    EXPECT_EQ(to_hex(okp.bytes), ok_hex);

    // 1001 nested arrays trip the depth guard on both faces
    std::string deep_hex;
    for (int k = 0; k < 1001; k++) {
        deep_hex += "81";
    }
    deep_hex += "00";
    expect_diag_err(deep_hex.c_str(), YEPTRIS_ERROR_DEPTH);

    std::string deep_text(1001, '[');
    deep_text += "0";
    deep_text += std::string(1001, ']');
    expect_parse_err(deep_text.c_str(), YEPTRIS_ERROR_DEPTH);

    // tags also count toward the parser's depth guard
    std::string tag_text;
    for (int k = 0; k < 1001; k++) {
        tag_text += "0(";
    }
    tag_text += "0";
    tag_text += std::string(1001, ')');
    expect_parse_err(tag_text.c_str(), YEPTRIS_ERROR_DEPTH);
}

// ---- argument and sizing contracts ---------------------------------------

TEST(CborDiag, EmitContract) {
    const std::string bytes = std::string("\xa1\x61\x61\x01", 4); // {"a": 1}
    const std::string want = "{\"a\": 1}";
    const std::vector<uint8_t> v(bytes.begin(), bytes.end());
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;

    // _into: buf==NULL measures
    size_t need = yeptris_cbor_diag_into(v.data(), v.size(), 0, nullptr, 0, &st);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(need, want.size());

    // cap too small: nothing written, needed size returned
    std::vector<char> small(need + 4, '\x5a');
    EXPECT_EQ(yeptris_cbor_diag_into(v.data(), v.size(), 0, small.data(), need - 1, &st), need);
    EXPECT_EQ(st, YEPTRIS_OK);
    for (size_t k = 0; k < small.size(); k++) {
        EXPECT_EQ(small[k], '\x5a') << k;
    }

    // cap == need: the text, no NUL
    std::vector<char> exact(need, '\0');
    EXPECT_EQ(yeptris_cbor_diag_into(v.data(), v.size(), 0, exact.data(), need, &st), need);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(std::string(exact.data(), need), want);

    // cap > need: NUL-terminated
    std::vector<char> roomy(need + 1, '\x5a');
    EXPECT_EQ(yeptris_cbor_diag_into(v.data(), v.size(), 0, roomy.data(), need + 1, &st), need);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_STREQ(roomy.data(), want.c_str());

    // malloc'd convenience form
    size_t olen = 0;
    char* out = yeptris_cbor_diag(v.data(), v.size(), 0, &olen, &st);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(olen, want.size());
    EXPECT_STREQ(out, want.c_str());
    free(out);

    // status may be NULL
    out = yeptris_cbor_diag(v.data(), v.size(), 0, nullptr, nullptr);
    ASSERT_NE(out, nullptr);
    EXPECT_STREQ(out, want.c_str());
    free(out);

    // argument errors
    EXPECT_EQ(yeptris_cbor_diag_into(nullptr, 3, 0, nullptr, 0, &st), 0u);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_cbor_diag_into(v.data(), v.size(), YEPTRIS_CBOR_CANONICAL, nullptr, 0, &st),
              0u);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_cbor_diag(v.data(), v.size(), YEPTRIS_CBOR_STRICT, nullptr, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);

    // malformed input
    const std::vector<uint8_t> bad = hx("ff");
    EXPECT_EQ(yeptris_cbor_diag_into(bad.data(), bad.size(), 0, nullptr, 0, &st), 0u);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(yeptris_cbor_diag(bad.data(), bad.size(), 0, nullptr, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(yeptris_cbor_diag(nullptr, 0, 0, nullptr, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
}

TEST(CborDiagParse, ParseContract) {
    const std::string want = std::string("\x82\x01\x02", 3); // [1, 2]
    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    size_t olen = 0;
    char* out = yeptris_cbor_diag_parse("[1, 2]", 6, 0, &olen, &st);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(olen, want.size());
    EXPECT_EQ(std::string(out, olen), want);
    free(out);

    // status may be NULL
    out = yeptris_cbor_diag_parse("[1, 2]", 6, 0, nullptr, nullptr);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, 3), want);
    free(out);

    // whitespace between tokens is accepted
    expect_parse("  [ 1 ,\n 2 ] ", "820102");
    expect_parse(" [ _ 1 , 2 ] ", "9f0102ff");

    // argument errors
    EXPECT_EQ(yeptris_cbor_diag_parse(nullptr, 5, 0, &olen, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_cbor_diag_parse("1", 1, YEPTRIS_CBOR_CANONICAL, &olen, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_cbor_diag_parse("", 0, 0, &olen, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(yeptris_cbor_diag_parse(nullptr, 0, 0, &olen, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);

    // syntax errors
    for (const char* t :
         {"1 2",       "true false", "[1 2]",       "[1,]",   "{\"a\": 1,}", "{1}",
          "{\"a\" 1}", "[",          "{",           "]",      "}",           ",",
          "h'0'",      "h'zz'",      "b64'A'",      "b32'C'", "b64'AB'",     "b64'a b'",
          "b32'a'",    "'a'",        "\"\\u00g0\"", "NaNfoo", "truex",       "[1, 2]]"}) {
        expect_parse_err(t, YEPTRIS_ERROR_PARSE);
    }
}

TEST(CborDiagParse, ByteStringBases) {
    expect_parse("h'00ff'", "4200ff");
    expect_parse("h'00FF'", "4200ff");
    expect_parse("h''", "40");
    expect_parse("b32''", "40");
    expect_parse("h32''", "40");
    expect_parse("b64''", "40");
    // RFC 4648 test vectors for "foobar" (66 6f 6f 62 61 72)
    expect_parse("b32'MZXW6YTBOI'", "46666f6f626172");
    expect_parse("b32'mzxw6ytboi'", "46666f6f626172");
    expect_parse("h32'CPNMUOJ1E8'", "46666f6f626172");
    expect_parse("b64'Zm9vYmFy'", "46666f6f626172");
    // the base64url alphabet is accepted for b64
    expect_parse("b64'--__'", "43fbefff");
    expect_parse("b64'++//'", "43fbefff");
    // unpadded: single-symbol leftovers and non-zero pad bits reject
    expect_parse_err("b64'A'", YEPTRIS_ERROR_PARSE);
    expect_parse_err("b64'AB'", YEPTRIS_ERROR_PARSE);
    expect_parse_err("b32'A'", YEPTRIS_ERROR_PARSE);
    expect_parse_err("b32'AAA'", YEPTRIS_ERROR_PARSE);
    expect_parse_err("h'0'", YEPTRIS_ERROR_PARSE);
    expect_parse_err("h'0g'", YEPTRIS_ERROR_PARSE);
    expect_parse_err("b64'Zm9v='", YEPTRIS_ERROR_PARSE);
}

// ---- the fuzz corpus sweep (POSIX dirent, like YTape / JmesPath) --------

#ifndef _WIN32
namespace {
std::string slurp_file(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return std::string();
    }
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
    }
    fclose(f);
    return out;
}
} // namespace

TEST(CborDiag, FuzzCorpusRoundTrip) {
    const std::string dir = TEST_CBOR_FUZZ_CORPUS_DIR;
    if (dir.empty()) {
        GTEST_SKIP() << "corpus dir undefined";
    }
    DIR* dp = opendir(dir.c_str());
    if (dp == nullptr) {
        GTEST_SKIP() << "cbor corpus not found (" << dir << ")";
    }
    size_t seen = 0;
    size_t rejects = 0;
    struct dirent* de = nullptr;
    while ((de = readdir(dp)) != nullptr) {
        size_t n = strlen(de->d_name);
        if (n < 6 || strcmp(de->d_name + n - 5, ".cbor") != 0) {
            continue;
        }
        std::string path = dir + "/" + de->d_name;
        std::string data = slurp_file(path);
        if (data.empty()) {
            continue;
        }
        std::vector<uint8_t> bytes(data.begin(), data.end());
        seen++;
        YeptrisStatus dst = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_cbor_decode(bytes.data(), bytes.size(), 0, &dst);
        D d = run_diag(bytes);
        if (doc == nullptr) {
            // every corpus reject is malformed CBOR: the diagnostic face
            // rejects it too (same parse status class)
            EXPECT_FALSE(d.ok) << de->d_name;
            rejects++;
            continue;
        }
        ASSERT_TRUE(d.ok) << de->d_name << " status " << (int)d.st;
        // parse(diag(x)) re-encodes to x's canonical form
        P p = run_parse(d.text);
        ASSERT_TRUE(p.ok) << de->d_name << " text=" << d.text;
        size_t c1 = 0;
        char* enc = (char*)yeptris_cbor_encode(doc, YEPTRIS_CBOR_CANONICAL, &c1);
        yeptris_document_free(doc);
        ASSERT_NE(enc, nullptr) << de->d_name;
        YeptrisStatus pst = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_cbor_decode(p.bytes.data(), p.bytes.size(), 0, &pst);
        ASSERT_NE(doc2, nullptr) << de->d_name << " status " << (int)pst;
        size_t c2 = 0;
        char* enc2 = (char*)yeptris_cbor_encode(doc2, YEPTRIS_CBOR_CANONICAL, &c2);
        yeptris_document_free(doc2);
        ASSERT_NE(enc2, nullptr) << de->d_name;
        EXPECT_EQ(c1, c2) << de->d_name;
        EXPECT_TRUE(c1 == c2 && memcmp(enc, enc2, c1) == 0) << de->d_name;
        // emitter stability: diag(parse(diag(x))) == diag(x)
        std::vector<uint8_t> pbytes(p.bytes.begin(), p.bytes.end());
        D again = run_diag(pbytes);
        ASSERT_TRUE(again.ok) << de->d_name;
        EXPECT_EQ(again.text, d.text) << de->d_name;
        // a canonical input round-trips byte for byte
        std::vector<uint8_t> encbytes(enc, enc + c1);
        D canon_d = run_diag(encbytes);
        ASSERT_TRUE(canon_d.ok) << de->d_name;
        P canon = run_parse(canon_d.text);
        ASSERT_TRUE(canon.ok) << de->d_name << " text=" << canon_d.text;
        EXPECT_EQ(canon.bytes, std::string(enc, c1)) << de->d_name;
        free(enc);
        free(enc2);
    }
    closedir(dp);
    EXPECT_GT(seen, 0u);
    EXPECT_GT(rejects, 0u);
}
#endif
