/* test_cddl.cpp — the CDDL validator's unit suite (#2018).
 *
 * Instances are built from RFC 8949 section 8 diagnostic notation
 * through the published diag parser where the notation is enough, and
 * from hex where the wire width / encoding matters (float16 vs 64,
 * non-minimal integers, definite vs indefinite strings). Every vector
 * states the specification (RFC 8610 / RFC 9682 / RFC 9165) and the
 * expected verdict; the diagnostics tests pin the JSON-pointer path
 * and the byte offset. */

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <yeptris/cbor.h>
#include <yeptris/cddl.h>

namespace {

std::string hx(const std::string& s) {
    std::string out;
    int hi = -1;
    for (char c : s) {
        int v;
        if (c >= '0' && c <= '9') {
            v = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            v = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            v = c - 'A' + 10;
        } else {
            continue;
        }
        if (hi < 0) {
            hi = v;
        } else {
            out.push_back((char)((hi << 4) | v));
            hi = -1;
        }
    }
    return out;
}

// Builds CBOR bytes from RFC 8949 section 8 diagnostic notation.
std::string inst(const char* diag) {
    size_t len = 0;
    YeptrisStatus st = YEPTRIS_OK;
    char* out = yeptris_cbor_diag_parse(diag, strlen(diag), 0, &len, &st);
    EXPECT_EQ(st, YEPTRIS_OK) << diag << ": " << yeptris_last_error(nullptr, nullptr);
    std::string s;
    if (out != nullptr) {
        s.assign(out, len);
        free(out);
    }
    return s;
}

struct VResult {
    YeptrisStatus st = YEPTRIS_OK;
    std::string path;
    std::string detail;
    uint32_t offset = 0;
    std::string err;
};

VResult run(const std::string& cddl, const std::string& bytes) {
    VResult r;
    YeptrisStatus cst = YEPTRIS_OK;
    yeptris_cddl* s = yeptris_cddl_compile(cddl.data(), cddl.size(), 0, &cst);
    if (s == nullptr) {
        r.st = cst;
        const char* msg = yeptris_last_error(nullptr, nullptr);
        r.err = msg != nullptr ? msg : "";
        return r;
    }
    yeptris_cddl_diag d;
    memset(&d, 0, sizeof(d));
    YeptrisStatus vst = yeptris_cddl_validate(s, bytes.data(), bytes.size(), &d);
    r.st = vst;
    r.path = d.path;
    r.detail = d.detail;
    r.offset = d.offset;
    if (vst != YEPTRIS_OK) {
        const char* msg = yeptris_last_error(nullptr, nullptr);
        r.err = msg != nullptr ? msg : "";
    }
    yeptris_cddl_free(s);
    return r;
}

void expect_valid(const std::string& cddl, const std::string& bytes, const char* what = "") {
    VResult r = run(cddl, bytes);
    EXPECT_EQ(r.st, YEPTRIS_OK) << what << " cddl=[" << cddl << "] err=" << r.err;
}

void expect_invalid(const std::string& cddl, const std::string& bytes, const char* what = "") {
    VResult r = run(cddl, bytes);
    EXPECT_EQ(r.st, YEPTRIS_ERROR_SCHEMA) << what << " cddl=[" << cddl << "] err=" << r.err;
}

std::string compile_err(const std::string& cddl) {
    YeptrisStatus cst = YEPTRIS_OK;
    yeptris_cddl* s = yeptris_cddl_compile(cddl.data(), cddl.size(), 0, &cst);
    if (s != nullptr) {
        yeptris_cddl_free(s);
        return "";
    }
    EXPECT_EQ(cst, YEPTRIS_ERROR_PARSE);
    const char* msg = yeptris_last_error(nullptr, nullptr);
    return msg != nullptr ? msg : "";
}

} // namespace

// ---- prelude primitives, literals, representation types -----------------

TEST(CddlPrim, PreludeTypes) {
    expect_valid("root = uint", inst("1"));
    expect_invalid("root = uint", inst("-1"));
    expect_valid("root = nint", inst("-1"));
    expect_invalid("root = nint", inst("1"));
    expect_valid("root = int", inst("-1"));
    expect_valid("root = int", inst("1"));
    expect_invalid("root = int", inst("1.5"));
    expect_valid("root = bstr", hx("420102"));
    expect_invalid("root = bstr", inst(R"d("x")d"));
    expect_valid("root = tstr", inst(R"d("x")d"));
    expect_invalid("root = tstr", hx("420102"));
    expect_valid("root = bytes", hx("40"));
    expect_valid("root = text", inst(R"d("")d"));
    expect_valid("root = number", inst("1"));
    expect_valid("root = number", inst("1.5"));
    expect_invalid("root = number", inst(R"d("1")d"));
    expect_valid("root = any", inst(R"d({"x": [1, h'ff', null]})d"));
    expect_valid("root = bool", inst("true"));
    expect_valid("root = bool", inst("false"));
    expect_invalid("root = bool", inst("0"));
    expect_valid("root = false", inst("false"));
    expect_invalid("root = false", inst("true"));
    expect_valid("root = true", inst("true"));
    expect_valid("root = null", inst("null"));
    expect_valid("root = nil", inst("null"));
    expect_invalid("root = null", inst("0"));
    expect_valid("root = undefined", inst("undefined"));
    expect_invalid("root = undefined", inst("null"));
    expect_valid("root = float", inst("1.5"));
    expect_invalid("root = float", inst("1"));
    expect_valid("root = float16", inst("1.5"));
    expect_valid("root = float32", inst("1.5"));
    expect_valid("root = float64", inst("1.5"));
    expect_valid("root = float / 0", inst("0"));
    expect_valid("root = integer", inst("1"));
    expect_valid("root = integer", hx("c24101")); // 2(h'01')
    expect_invalid("root = integer", inst("1.5"));
    expect_valid("root = unsigned", inst("5"));
    expect_invalid("root = unsigned", inst("-5"));
    expect_valid("root = negative", inst("-5"));
    expect_invalid("root = negative", inst("5"));
    expect_valid("root = bigint", hx("c24101"));
    expect_valid("root = bignint", hx("c34101"));
    expect_invalid("root = bignint", inst("1"));
    expect_valid("root = simple", inst("simple(99)"));
    expect_invalid("root = simple", inst("1"));
}

TEST(CddlPrim, Literals) {
    expect_valid("root = 1", inst("1"));
    expect_invalid("root = 1", inst("2"));
    expect_invalid("root = 1", inst("1.0"));
    expect_valid("root = -5", inst("-5"));
    expect_valid("root = 0x4711", hx("194711"));
    expect_valid("root = 0b1011", hx("0b"));
    expect_valid("root = 1.5", inst("1.5"));
    expect_invalid("root = 1.5", inst("1"));
    expect_valid("root = 0x1.8p0", inst("1.5"));
    expect_valid("root = \"foo\"", inst(R"d("foo")d"));
    expect_invalid("root = \"foo\"", hx("43666f6f")); // bytes, not text
    expect_valid("root = h'0102'", hx("420102"));
    expect_invalid("root = h'0102'", inst("h'0103'"));
    expect_valid("root = \"a\\u0041\\u{1F600}\"", inst(R"d("aA\ud83d\ude00")d"));
    expect_valid("root = h'4 86 56c'", hx("4348656c"));
}

TEST(CddlPrim, ByteStringQualifiers) {
    expect_valid("root = h'48656c6c6f'", hx("4548656c6c6f"));
    expect_valid("root = h'48 65 6c 6c 6f'", hx("4548656c6c6f"));
    expect_valid("root = b64'SGVsbG8'", hx("4548656c6c6f"));
    expect_valid("root = b64'SGVsbG8='", hx("4548656c6c6f"));
    expect_valid("root = 'hello'", hx("4568656c6c6f"));
    std::string err = compile_err("root = h'4'");
    EXPECT_NE(err.find("odd number of hex digits"), std::string::npos) << err;
}

// RFC 8610 section 2.2.3 / RFC 9682 section 3.2: #7 head-numbers 25/26/27
// are float widths by value representability; 0..23/32..255 are simple
// values; #N.M on major types 0..5 names the additional information.
TEST(CddlPrim, RepresentationTypes) {
    expect_valid("root = #0", inst("1"));
    expect_invalid("root = #0", inst("-1"));
    expect_valid("root = #5", inst(R"d({"a": 1})d"));
    expect_invalid("root = #5", inst("[1]"));
    expect_valid("root = #7", inst("1.5"));
    expect_valid("root = #7", inst("false"));
    expect_valid("root = #7.20", inst("false"));
    expect_invalid("root = #7.20", inst("true"));
    expect_valid("root = #7.25", hx("f93e00"));             // half 1.5
    expect_valid("root = #7.25", hx("fb3ff8000000000000")); // double 1.5: representable
    expect_valid("root = #7.26", hx("fb3ff8000000000000")); // double 1.5: in float32
    expect_valid("root = #7.27", hx("fb3ff8000000000000"));
    expect_invalid("root = #7.25", hx("fb3ff199999999999a")); // double 1.1 not half
    expect_invalid("root = #7.26", hx("fb3ff199999999999a")); // ... nor float32
    expect_valid("root = #7.27", hx("fb3ff199999999999a"));
    expect_invalid("root = #7.25", inst("1")); // integers are not floats
    expect_valid("root = #0.24", hx("1818"));  // uint with 1-byte argument
    expect_invalid("root = #0.24", hx("17"));  // inline uint 23
    expect_valid("root = #0.23", hx("17"));
    expect_valid("root = #7.23", inst("undefined"));
    expect_valid("root = #6", inst("0(1)"));
    expect_valid("root = #6.0", inst(R"d(0("x"))d"));
    expect_invalid("root = #6.1", inst(R"d(0("x"))d"));
}

TEST(CddlPrim, Tags) {
    const std::string cddl = R"c(
my_breakfast = #6.55799(breakfast)
breakfast = cereal / porridge
cereal = #6.998(tstr)
porridge = #6.999([liquid, solid])
liquid = milk / water
milk = 0
water = 1
solid = tstr
)c";
    expect_valid(cddl, inst(R"d(55799(998("cornflakes")))d"));
    expect_valid(cddl, inst(R"d(55799(999([0, "barley"])))d"));
    expect_invalid(cddl, inst("{}"));
    expect_invalid(cddl, inst("55799(997(1))"));
    expect_invalid(cddl, inst("55799(998(1))"));
    expect_invalid(cddl, inst(R"d(55799(999([0, 1])))d"));
    expect_invalid(cddl, inst(R"d(55799(999([0, "barley", 1])))d"));
    expect_valid("root = tdate", inst(R"d(0("2013-03-21T20:04:00Z"))d"));
    expect_invalid("root = tdate", inst("0(1)"));
    expect_valid("root = time", inst("1(1363896240)"));
    expect_invalid("root = time", inst(R"d(1("x"))d"));
    expect_valid("root = uri", inst(R"d(32("https://example.com"))d"));
    expect_valid("root = #6(tstr)", inst(R"d(99("any tag"))d"));
    expect_invalid("root = #6(tstr)", inst(R"d("no tag")d"));
}

// ---- arrays and groups ---------------------------------------------------

TEST(CddlArray, BasicShapes) {
    expect_valid("root = [uint, tstr]", inst(R"d([1, "a"])d"));
    expect_invalid("root = [uint, tstr]", inst("[1, 2]"));
    expect_invalid("root = [uint, tstr]", inst("[1]"));
    expect_invalid("root = [uint, tstr]", inst(R"d([1, "a", 3])d"));
    expect_valid("root = []", inst("[]"));
    expect_invalid("root = []", inst("[1]"));
    expect_valid("root = [* int]", inst("[]"));
    expect_valid("root = [* int]", inst("[1, -2, 3]"));
    expect_invalid("root = [* int]", inst(R"d([1, "x"])d"));
    expect_valid("root = [+ int]", inst("[1]"));
    expect_invalid("root = [+ int]", inst("[]"));
    expect_valid("root = [2*3 int]", inst("[1, 2]"));
    expect_valid("root = [2*3 int]", inst("[1, 2, 3]"));
    expect_invalid("root = [2*3 int]", inst("[1]"));
    expect_invalid("root = [2*3 int]", inst("[1, 2, 3, 4]"));
    expect_valid("root = [? int, tstr]", inst(R"d(["only"])d"));
    expect_valid("root = [? int, tstr]", inst(R"d([7, "a"])d"));
    expect_invalid("root = [? int, tstr]", inst("[7, 8]"));
    expect_valid("root = [int, tstr,]", inst(R"d([1, "a"])d")); // trailing comma
    expect_valid("root = [int tstr]", inst(R"d([1, "a"])d"));   // optional comma
}

TEST(CddlArray, NamedGroupOccurrence) {
    const std::string cddl = R"c(
root = {u: unlimited, o: oneortwo, m: min2}
person = (name: tstr, age: uint)
unlimited = [* person]
oneortwo = [1*2 person]
min2 = [2* person]
)c";
    expect_valid(cddl, inst(R"d({"u": [], "o": ["a", 1], "m": ["a", 1, "b", 2]})d"));
    expect_valid(cddl, inst(R"d({"u": ["a", 1, "b", 2], "o": ["a", 1], "m": ["a", 1, "b", 2]})d"));
    expect_invalid(cddl, inst(R"d({"u": [], "o": ["a"], "m": ["a", 1, "b", 2]})d"));
    expect_invalid(cddl, inst(R"d({"u": [], "o": ["a", 1], "m": ["a", 1]})d"));
    expect_invalid(cddl, inst(R"d({"u": ["a", "b"], "o": ["a", 1], "m": ["a", 1, "b", 2]})d"));
    // array member keys are documentary (RFC 8610 section 3.4/3.5.1)
    expect_valid("root = [* one: 1]", inst("[]"));
    expect_valid("root = [* one: 1]", inst("[1, 1]"));
    expect_invalid("root = [* one: 1]", inst("[1, 2]"));
}

TEST(CddlArray, ChoicesAndNestedGroups) {
    const std::string cddl = R"c(
root = [
  (1 // 2)
  bar
  (foob: 3 // boof: 4)
  (bar // zab: 9, baz: 10)
]
bar = (5 // 6)
)c";
    expect_valid(cddl, inst("[1, 5, 4, 5]"));
    expect_valid(cddl, inst("[2, 6, 3, 6]"));
    expect_valid(cddl, inst("[1, 5, 4, 9, 10]"));
    expect_invalid(cddl, inst("[1, 5, 8, 9]"));
    expect_invalid(cddl, inst("[1, 5, 3]"));
    expect_invalid(cddl, inst("[1, 5, 4, 9]"));
    expect_invalid(cddl, inst("[1, 5, 4, 3]"));
    expect_invalid(cddl, inst("[1, 5, 4, 9, 10, 3]"));
    expect_valid("root = [* (int, tstr)]", inst(R"d([1, "a", 2, "b"])d"));
    expect_invalid("root = [* (int, tstr)]", inst(R"d([1, "a", 2])d"));
    expect_valid("root = [bar, bar]\nbar = (5 // 6)", inst("[5, 6]"));
    expect_invalid("root = [bar, bar]\nbar = (5 // 6)", inst("[5, 7]"));
}

// ---- maps ---------------------------------------------------------------

TEST(CddlMap, StructsAndTables) {
    const std::string geo = R"c(
root = {
  city: tstr,
  gps: {longitude: uint, latitude: uint}
}
)c";
    expect_valid(geo, inst(R"d({"city": "x", "gps": {"longitude": 1, "latitude": 2}})d"));
    expect_valid(geo, inst(R"d({"gps": {"latitude": 2, "longitude": 1}, "city": "x"})d"));
    expect_invalid(geo, inst(R"d({"city": "x"})d"));
    expect_invalid(geo, inst(R"d({"city": "x", "gps": {"longitude": 1}})d"));
    expect_invalid(geo,
                   inst(R"d({"city": "x", "gps": {"longitude": 1, "latitude": 2}, "extra": 1})d"));

    expect_valid("root = {* int => float}", inst(R"d({1: 1.5, -2: 2.5})d"));
    expect_invalid("root = {* int => float}", inst("{1: 1}"));
    expect_valid("root = {1: 2}", inst("{1: 2}"));
    expect_valid("root = {3.0 => \"a\"}", inst(R"d({3.0: "a"})d"));
    expect_valid("root = {foo: \"bar\"}", inst(R"d({"foo": "bar"})d"));
    expect_valid("root = {\"optional-key\": int}", inst(R"d({"optional-key": 1})d"));
    expect_invalid("root = {\"optional-key\": int}", inst(R"d({"other": 1})d"));
}

TEST(CddlMap, OptionalAndExtensible) {
    const std::string root = R"c(
root = {p: PersonalData, e: ext}
ext = {? displayName: tstr, NameComponents, ? age: uint, * tstr => any}
PersonalData = {
  ? displayName: tstr,
  NameComponents,
  ? age: uint,
}
NameComponents = (
  ? firstName: tstr,
  ? familyName: tstr,
)
)c";
    expect_valid(root, inst(R"d({"p": {}, "e": {}})d"));
    expect_valid(root, inst(R"d({"p": {"firstName": "a"}, "e": {}})d"));
    expect_valid(root,
                 inst(R"d({"p": {"displayName": "x", "familyName": "y", "age": 3}, "e": {}})d"));
    expect_invalid(root, inst(R"d({"p": {"age": -1}, "e": {}})d"));
    expect_invalid(root, inst(R"d({"p": {"displayName": 1}, "e": {}})d"));
    expect_valid(
        root,
        inst(
            R"d({"p": {"firstName": "a"}, "e": {"familyName": "agust", "antiforeignism": "pretzel", "springbuck": "illuminatingly"}})d"));
    // the cut on optional entries locks the key: no wildcard absorption
    expect_invalid(root, inst(R"d({"p": {}, "e": {"age": -1}})d"));
}

TEST(CddlMap, GroupChoices) {
    expect_valid("root = {bar: int // bar: true}", inst(R"d({"bar": 1})d"));
    expect_valid("root = {bar: int // bar: true}", inst(R"d({"bar": true})d"));
    expect_invalid("root = {bar: int // bar: true}", inst(R"d({"bar": "x"})d"));
    expect_invalid("root = {bar: int // bar: true}", inst(R"d({"bar": 1, "foo": 3})d"));
    expect_valid("root = {?(bar: int // bar: true)}", inst("{}"));
    expect_valid("root = {?(bar: int // bar: true)}", inst(R"d({"bar": 3})d"));
    expect_invalid("root = {?(bar: int // bar: true)}", inst(R"d({"bar": "x"})d"));
}

// RFC 8610 section 3.5.4: ":" and "^" cut a matching key to its entry.
TEST(CddlMap, CutSemantics) {
    const std::string cut = R"c(root = {? "optional-key": int, * tstr => any})c";
    expect_valid(cut, inst(R"d({"optional-key": 1})d"));
    expect_invalid(cut, inst(R"d({"optional-key": "nonsense"})d"));
    expect_valid(cut, inst(R"d({"other": "anything"})d"));
    const std::string nocut = R"c(root = {? "optional-key" => int, * tstr => any})c";
    expect_valid(nocut, inst(R"d({"optional-key": "nonsense"})d"));
    const std::string caret = R"c(root = {? "optional-key" ^ => int, * tstr => any})c";
    expect_invalid(caret, inst(R"d({"optional-key": "nonsense"})d"));
    const std::string bare = "root = {? optional-key: int, * tstr => any}";
    expect_invalid(bare, inst(R"d({"optional-key": "nonsense"})d"));
}

TEST(CddlMap, NestedGroupsAndRepetition) {
    const std::string cddl = R"c(
root = {* bar}
bar = (a: 1, b: 2)
)c";
    expect_valid(cddl, inst("{}"));
    expect_valid(cddl, inst(R"d({"a": 1, "b": 2})d"));
    expect_invalid(cddl, inst(R"d({"a": 1})d"));
    expect_invalid(cddl, inst(R"d({"a": 1, "b": 2, "c": 3})d"));

    expect_valid("root = {* one: 1}", inst("{}"));
    expect_valid("root = {* one: 1}", inst(R"d({"one": 1})d"));
    expect_invalid("root = {* one: 1}", inst(R"d({"one": 2})d"));
    expect_invalid("root = {* one: 1}", inst(R"d({"two": 1})d"));

    expect_valid("root = {* (text => 1, text => 2)}",
                 inst(R"d({"a": 1, "b": 2, "c": 1, "d": 2})d"));
    expect_invalid("root = {* (text => 1, text => 2)}", inst(R"d({"a": 1, "b": 3})d"));
}

// ---- ranges -------------------------------------------------------------

TEST(CddlRange, IntegerAndFloat) {
    expect_valid("color = 0..12", inst("0"));
    expect_valid("color = 0..12", inst("7"));
    expect_valid("color = 0..12", inst("12"));
    expect_invalid("color = 0..12", inst("-1"));
    expect_invalid("color = 0..12", inst("13"));
    expect_invalid("color = 0..12", inst("7.0"));
    expect_valid("color = 0...13", inst("12"));
    expect_invalid("color = 0...13", inst("13"));
    expect_invalid("color = 0...13", inst("7.0"));
    expect_valid("color = 0...13", inst("0"));
    expect_valid("r = -5..5", inst("-5"));
    expect_valid("r = -5..5", inst("5"));
    expect_invalid("r = -5..5", inst("-6"));
    expect_invalid("r = 5..-5", inst("0")); // empty range: match nothing
    expect_valid("color = 0.5..max\nmax = 12.5", inst("0.5"));
    expect_valid("color = 0.5..max\nmax = 12.5", inst("7.0"));
    expect_valid("color = 0.5..max\nmax = 12.5", inst("12.5"));
    expect_invalid("color = 0.5..max\nmax = 12.5", inst("0.0"));
    expect_invalid("color = 0.5..max\nmax = 12.5", inst("13.0"));
    expect_invalid("color = 0.5..max\nmax = 12.5", inst("7"));
}

// ---- controls -----------------------------------------------------------

TEST(CddlCtl, SizeAndBits) {
    expect_valid("root = bstr .size 3", hx("43010203"));
    expect_invalid("root = bstr .size 3", hx("420102"));
    expect_valid("root = tstr .size 2", inst(R"d("ab")d"));
    expect_invalid("root = tstr .size 2", inst(R"d("abc")d"));
    expect_valid("root = bstr .size (1..3)", hx("420102"));
    expect_invalid("root = bstr .size (1..3)", hx("40"));
    expect_valid("root = uint .size 3", inst("16777215"));
    expect_invalid("root = uint .size 3", inst("16777216"));
    expect_invalid("root = uint .size 3", inst("-1"));
    expect_valid("root = uint .size 0", inst("0"));
    expect_invalid("root = uint .size 0", inst("1"));

    expect_valid("root = bstr .bits (1 / 3 / 5)", hx("4108")); // bit 3
    expect_valid("root = bstr .bits (1 / 3 / 5)", hx("40"));
    expect_invalid("root = bstr .bits (1 / 3 / 5)", hx("4101"));
    expect_invalid("root = bstr .bits (1 / 3 / 5)", hx("4110"));
    expect_valid("root = uint .bits (1 / 3 / 5)", inst("42")); // 0b101010: bits 1,3,5
    expect_valid("root = uint .bits (1 / 3 / 5)", inst("8"));
    expect_invalid("root = uint .bits (1 / 3 / 5)", inst("1"));
    expect_invalid("root = uint .bits (1 / 3 / 5)", inst("64"));
}

TEST(CddlCtl, RegexpAndEmbedded) {
    expect_valid("root = tstr .regexp \"reg.*\"", inst(R"d("reg")d"));
    expect_valid("root = tstr .regexp \"reg.*\"", inst(R"d("regfoo")d"));
    expect_invalid("root = tstr .regexp \"reg.*\"", inst(R"d("foo")d"));
    expect_invalid("root = tstr .regexp \"reg.*\"", inst(R"d("re")d"));
    expect_valid("nai = tstr .regexp \"[A-Za-z0-9]+@[A-Za-z0-9]+(\\\\.[A-Za-z0-9]+)+\"",
                 inst(R"d("N1@CH57HF.4Znqe0.dYJRN.igjf")d"));
    expect_invalid("nai = tstr .regexp \"[A-Za-z0-9]+@[A-Za-z0-9]+(\\\\.[A-Za-z0-9]+)+\"",
                   inst(R"d("nope")d"));
    expect_invalid("root = tstr .regexp \"reg.*\"", inst("1"));

    expect_valid("root = bytes .cbor 1", hx("4101"));
    expect_valid("root = bytes .cbor 1", hx("421801")); // non-minimal 1 still matches
    expect_invalid("root = bytes .cbor 1", hx("4100"));
    expect_invalid("root = bytes .cbor 1", hx("420100")); // trailing bytes
    expect_valid("root = bytes .cbor uint", hx("4100"));
    expect_valid("root = bytes .cbor uint", hx("421801"));
    expect_invalid("root = bytes .cbor uint", hx("41c0")); // truncated embedded item
    expect_valid("root = bytes .cborseq myarray\nmyarray = [1*4 uint]", hx("4101"));
    expect_valid("root = bytes .cborseq myarray\nmyarray = [1*4 uint]", hx("421801"));
    expect_valid("root = bytes .cborseq myarray\nmyarray = [1*4 uint]", hx("43010203"));
    expect_invalid("root = bytes .cborseq myarray\nmyarray = [1*4 uint]", hx("450000000000"));
    expect_invalid("root = bytes .cborseq myarray\nmyarray = [1*4 uint]", inst(R"d("1")d"));
}

TEST(CddlCtl, ComparisonsAndDefaults) {
    expect_valid("root = number .le 2", inst("1"));
    expect_valid("root = number .le 2", inst("1.2"));
    expect_valid("root = number .le 2", inst("2"));
    expect_valid("root = number .le 2", inst("2.0"));
    expect_invalid("root = number .le 2", inst("2.1"));
    expect_valid("root = number .lt 2", inst("1.5"));
    expect_invalid("root = number .lt 2", inst("2"));
    expect_invalid("root = number .lt 2", inst("2.0"));
    expect_valid("root = number .ge 0", inst("0"));
    expect_invalid("root = number .ge 0", inst("-1"));
    expect_valid("root = number .gt 0", inst("0.5"));
    expect_invalid("root = number .gt 0", inst("0"));
    expect_valid("root = number .ne 2", inst("1"));
    expect_valid("root = number .ne 2", inst("2.1"));
    expect_invalid("root = number .ne 2", inst("2"));
    expect_invalid("root = number .ne 2", inst("2.0"));
    expect_valid("root = number .eq 2", inst("2"));
    expect_valid("root = number .eq 2", inst("2.0"));
    expect_invalid("root = number .eq 2", inst("1"));
    expect_invalid("root = number .eq 2", inst("2.1"));
    expect_valid("root = (text/bytes) .eq \"foo\"", inst(R"d("foo")d"));
    expect_invalid("root = (text/bytes) .eq \"foo\"", hx("43666f6f")); // bytes != text
    expect_invalid("root = (text/bytes) .eq \"foo\"", inst(R"d("bar")d"));
    // RFC 8610 section 3.8.6: .default implies .ne
    expect_invalid("root = number .default 2", inst("2"));
    expect_valid("root = number .default 2", inst("3"));
    expect_valid("root = uint .ge 0 .le 10", inst("5")); // chained controls
    expect_invalid("root = uint .ge 0 .le 10", inst("11"));
}

TEST(CddlCtl, AndWithin) {
    const std::string cddl = R"c(
root = mtype .and uint
mtype = 1/2/3/4/-1
)c";
    expect_valid(cddl, inst("1"));
    expect_invalid(cddl, inst("-1"));
    expect_invalid(cddl, inst("0"));
    const std::string within = R"c(
root = mtype .within uint
mtype = 1/2/3/4/-1
)c";
    expect_valid(within, inst("4"));
    expect_invalid(within, inst("-1"));
}

TEST(CddlCtl, ConstantBuilders) {
    // RFC 9165 section 2.1: .plus
    const std::string plus = R"c(
root = {interval}
interval = (X => int, (X .plus 1) => int, ? (X .plus 2) => int)
X = 0
)c";
    expect_valid(plus, inst(R"d({0: 1, 1: 2})d"));
    expect_valid(plus, inst(R"d({0: 1, 1: 2, 2: 3})d"));
    expect_invalid(plus, inst(R"d({0: 1, 2: 3})d"));
    expect_valid("root = (1 .plus 2)", inst("3"));
    expect_invalid("root = (1 .plus 2)", inst("4"));
    expect_valid("root = (0.5 .plus 1)", inst("1.5"));
    expect_valid("root = (1 .plus 0.5)", inst("1")); // floor(1.5) -> 1
    // RFC 9165 section 2.2/2.3: .cat and .det
    expect_valid("root = \"foo\" .cat \"bar\"", inst(R"d("foobar")d"));
    expect_invalid("root = \"foo\" .cat \"bar\"", inst(R"d("foo")d"));
    expect_valid("root = \"ab\" .det \"cd\"", inst(R"d("abcd")d"));
    expect_invalid("root = h'01' .cat \"x\"", inst(R"d("01")d"));
    expect_valid("root = h'ff' .cat h'ff'", hx("42ffff"));
    expect_valid("root = (\"\" .cat 'ab') .cat 'cd'", inst(R"d("abcd")d"));
}

// ---- unwrap, enumeration, sockets, generics ------------------------------

TEST(CddlGroups, UnwrapAndEnum) {
    const std::string hdr = R"c(
root = {a: basic-header, b: advanced-header}
basic-header = [
  field1: int,
  field2: text,
]
advanced-header = [
  ~basic-header,
  field3: bytes,
]
)c";
    expect_valid(hdr, inst(R"d({"a": [1, "x"], "b": [1, "x", h'ff']})d"));
    expect_invalid(hdr, inst(R"d({"a": [1, "x"], "b": [1, "x"]})d"));
    expect_invalid(hdr, inst(R"d({"a": [1, 2], "b": [1, "x", h'ff']})d"));
    expect_valid("root = ~time", inst("1363896240"));
    expect_invalid("root = ~time", inst(R"d("x")d"));
    expect_valid("root = [~basic-header, int]\nbasic-header = [int, tstr]",
                 inst(R"d([1, "x", 2])d"));

    expect_valid("root = &( black: 0, red: 1, green: 2 )", inst("0"));
    expect_valid("root = &( black: 0, red: 1, green: 2 )", inst("2"));
    expect_invalid("root = &( black: 0, red: 1, green: 2 )", inst("3"));
    const std::string enum_ind = R"c(
root = {c: extended-color}
terminal-color = &basecolors
basecolors = (
  black: 0, red: 1, green: 2, yellow: 3,
  blue: 4, magenta: 5, cyan: 6, white: 7,
)
extended-color = &(
  basecolors,
  orange: 8, pink: 9,
)
)c";
    expect_valid(enum_ind, inst(R"d({"c": 7})d"));
    expect_valid(enum_ind, inst(R"d({"c": 9})d"));
    expect_invalid(enum_ind, inst(R"d({"c": 10})d"));
    expect_valid("root = &(r: 2, w: 1, x: 0) / (4..7)", inst("5"));
    expect_valid("root = &(r: 2, w: 1, x: 0) / (4..7)", inst("1"));
    expect_invalid("root = &(r: 2, w: 1, x: 0) / (4..7)", inst("3"));
}

TEST(CddlGroups, SocketsAndPlugs) {
    const std::string cddl = R"c(
message = $message .within [message_type, * any]
message_type = 0..255
$message /= [3, tstr]
$message /= [4, int]
root = message
)c";
    expect_valid(cddl, inst(R"d([3, "x"])d"));
    expect_valid(cddl, inst("[4, 1]"));
    expect_invalid(cddl, inst("[5, 1]"));

    // undefined type socket is an empty choice; undefined group socket
    // an empty group (a `*` repetition accepts zero)
    const std::string empty = R"c(
root = {* $$ext, ? a: uint, v: [$t]}
$t /= 1
)c";
    expect_valid(empty, inst(R"d({"a": 1, "v": [1]})d"));
    expect_invalid(empty, inst(R"d({"a": 1, "v": [2]})d"));
    expect_invalid(empty, inst(R"d({"a": 1, "b": 2, "v": [1]})d"));
    expect_invalid("root = $$ext", inst("1"));

    const std::string plug = R"c(
root = {
  seq: uint,
  ack: uint,
  * $$tcp-option
}
$$tcp-option //= (sack: [+(left: uint, right: uint)])
$$tcp-option //= (sack-permitted: true)
)c";
    expect_valid(plug, inst(R"d({"seq": 1, "ack": 2, "sack": [1, 2, 3, 4]})d"));
    expect_valid(plug, inst(R"d({"seq": 1, "ack": 2, "sack-permitted": true})d"));
    expect_invalid(plug, inst(R"d({"seq": 1, "ack": 2, "sack-permitted": false})d"));
}

TEST(CddlGroups, Generics) {
    const std::string cddl = R"c(
messages = message<"reboot", "now"> / message<"sleep", 1..100>
message<t, v> = {type: t, value: v}
)c";
    expect_valid(cddl, inst(R"d({"type": "reboot", "value": "now"})d"));
    expect_valid(cddl, inst(R"d({"type": "sleep", "value": 42})d"));
    expect_invalid(cddl, inst(R"d({"type": "sleep", "value": 0})d"));
    expect_invalid(cddl, inst(R"d({"type": "reboot", "value": 42})d"));
    const std::string grp = R"c(
root = {interval<0>, interval<3>}
interval<T> = (T => int, (T .plus 1) => int)
)c";
    expect_valid(grp, inst(R"d({0: 1, 1: 2, 3: 4, 4: 5})d"));
    expect_invalid(grp, inst(R"d({0: 1, 2: 2, 3: 4, 4: 5})d"));
}

TEST(CddlGroups, RecursiveSchema) {
    const std::string cddl = "node = {? value: int, ? next: node}\n";
    expect_valid(cddl, inst(R"d({"value": 1, "next": {"value": 2, "next": {"value": 3}}})d"));
    expect_invalid(cddl, inst(R"d({"value": 1, "next": {"value": "x"}})d"));
    expect_valid("list = [] / [int, list]", inst("[1, [2, [3, []]]]"));
    expect_invalid("list = [] / [int, list]", inst(R"d([1, [2, "x"]])d"));
}

// ---- diagnostics (path, detail, offset) ----------------------------------

TEST(CddlDiag, PathsAndOffsets) {
    const std::string cddl = "root = {users: [* {name: tstr, age: uint}]}\n";
    std::string bad = inst(R"d({"users": [{"name": "a", "age": 1}, {"name": "b", "age": -2}]})d");
    VResult r = run(cddl, bad);
    EXPECT_EQ(r.st, YEPTRIS_ERROR_SCHEMA);
    EXPECT_EQ(r.path, "/users/1/age");
    EXPECT_NE(r.detail.find("expected uint"), std::string::npos) << r.detail;
    EXPECT_NE(r.detail.find("got nint"), std::string::npos) << r.detail;
    EXPECT_GT(r.offset, 0u);
    EXPECT_NE(r.err.find("/users/1/age"), std::string::npos) << r.err;

    VResult m = run("root = {name: tstr, age: uint}", inst(R"d({"name": "a"})d"));
    EXPECT_EQ(m.st, YEPTRIS_ERROR_SCHEMA);
    EXPECT_EQ(m.path, "/age");
    EXPECT_NE(m.detail.find("missing required key"), std::string::npos) << m.detail;

    VResult a = run("root = [int, tstr]", inst("[1]"));
    EXPECT_EQ(a.st, YEPTRIS_ERROR_SCHEMA);
    EXPECT_NE(a.err.find("validation failed at $"), std::string::npos) << a.err;

    VResult root = run("root = uint", inst(R"d("x")d"));
    EXPECT_EQ(root.st, YEPTRIS_ERROR_SCHEMA);
    EXPECT_EQ(root.path, "");
    EXPECT_NE(root.detail.find("expected uint, got text"), std::string::npos) << root.detail;

    VResult cut = run("root = {? \"k\": int, * tstr => any}", inst(R"d({"k": "nonsense"})d"));
    EXPECT_EQ(cut.st, YEPTRIS_ERROR_SCHEMA);
    EXPECT_EQ(cut.path, "/k");

    VResult slash = run("root = {\"a/b\": int, \"c~d\": int}", inst(R"d({"a/b": "x", "c~d": 1})d"));
    EXPECT_EQ(slash.st, YEPTRIS_ERROR_SCHEMA);
    EXPECT_EQ(slash.path, "/a~1b");

    VResult badcbor = run("root = any", hx("8301"));
    EXPECT_EQ(badcbor.st, YEPTRIS_ERROR_PARSE);
    EXPECT_NE(badcbor.err.find("overruns"), std::string::npos) << badcbor.err;
    VResult trailing = run("root = any", hx("0102"));
    EXPECT_EQ(trailing.st, YEPTRIS_ERROR_PARSE);
    VResult utf8 = run("root = any", hx("62c328"));
    EXPECT_EQ(utf8.st, YEPTRIS_ERROR_ENCODING);
}

TEST(CddlCompile, Errors) {
    EXPECT_NE(compile_err("root = ").find("line 1"), std::string::npos);
    EXPECT_NE(compile_err("root = {a: int").find("line"), std::string::npos);
    EXPECT_NE(compile_err("root = 1\nroot = 2").find("already defined"), std::string::npos);
    EXPECT_NE(compile_err("root = missing-type").find("unknown type or group name"),
              std::string::npos);
    EXPECT_NE(compile_err("root = int .foo 3").find("unsupported control operator"),
              std::string::npos);
    EXPECT_NE(compile_err("").find("empty CDDL specification"), std::string::npos);
    EXPECT_NE(compile_err("root = (a: int)").find("root rule"), std::string::npos);
    EXPECT_NE(compile_err("root = \"bad").find("unterminated"), std::string::npos);
    EXPECT_NE(compile_err("root = h'zz'").find("non-hex"), std::string::npos);
    EXPECT_NE(compile_err("g = (a: int)\nroot = g\n").find("root rule"), std::string::npos);
    EXPECT_NE(compile_err("m<t> = {v: t}\nroot = m<1, 2>").find("expects 1 generic"),
              std::string::npos);
    EXPECT_NE(compile_err("root = 01").find("leading zero"), std::string::npos);

    std::string err = compile_err("ok = 1\nroot = nope\n");
    EXPECT_NE(err.find("line 2"), std::string::npos) << err;

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_cddl* s = yeptris_cddl_compile("root = any", 10, 1, &st);
    EXPECT_EQ(s, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    yeptris_cddl_free(nullptr);

    s = yeptris_cddl_compile("root = any", 10, 0, &st);
    ASSERT_NE(s, nullptr);
    ASSERT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(yeptris_cddl_validate(nullptr, "x", 1, nullptr), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_cddl_validate(s, nullptr, 3, nullptr), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_cddl_validate(s, "", 0, nullptr), YEPTRIS_ERROR_PARSE);
    yeptris_cddl_free(s);
}

// RFC 8610 Appendix H examples, condensed.
TEST(CddlRfc, AppendixExamples) {
    const std::string person = R"c(
root = {
  "name": tstr,
  "age": uint,
}
)c";
    expect_valid(person, inst(R"d({"name": "agust", "age": 27})d"));
    expect_invalid(person, inst(R"d({"name": "agust", "age": -1})d"));

    const std::string flags = R"c(
root = {f: tcpflagbytes, r: rwxbits}
tcpflagbytes = bstr .bits flags
flags = &(
  fin: 8, syn: 9, rst: 10, psh: 11, ack: 12, urg: 13, ece: 14, cwr: 15, ns: 0,
) / (4..7)
rwxbits = uint .bits rwx
rwx = &(r: 2, w: 1, x: 0)
)c";
    expect_valid(flags, inst(R"d({"f": h'906d', "r": 5})d"));
    expect_valid(flags, inst(R"d({"f": h'', "r": 0})d"));
    expect_invalid(flags, inst(R"d({"f": h'0200', "r": 5})d")); // byte0 bit 1 is not a flag
    expect_invalid(flags, inst(R"d({"f": h'0100', "r": 8})d")); // bit 3 not in rwx

    const std::string people = R"c(
root = {u: unlimited-people, o: one-or-two-people}
unlimited-people = [* person]
one-or-two-people = [1*2 person]
person = (name: tstr, age: uint)
)c";
    expect_valid(
        people, inst(R"d({"u": ["roundlet", 1047, "psychurgy", 2204], "o": ["aluminize", 212]})d"));
    expect_invalid(people, inst(R"d({"u": [], "o": ["a", 1, "b", 2, "c", 3]})d"));

    expect_valid("root = {* x => y}\nx = int\ny = float", inst(R"d({1: 1.5, -2: 2.5})d"));
}

TEST(CddlArray, PegGreedyOccurrence) {
    // RFC 8610 Appendix A: occurrence indicators are greedy, not
    // backtracking — "* a a" can never match.
    const std::string cddl = R"c(
test = [1*2 test1 1*1 test1]
test1 = (one: 1, two: 2)
)c";
    expect_invalid(cddl, inst("[1, 2, 1, 2]"));
    expect_valid(cddl, inst("[1, 2, 1, 2, 1, 2]"));
    expect_invalid(cddl, inst("[1, 2, 1]"));
    expect_invalid(cddl, inst("[1, 1, 2, 2, 2]"));
}

TEST(CddlCtl, FeatureAnnotation) {
    // RFC 9165 section 4: .feature annotates its target; the value
    // validates against the target unchanged, the controller is metadata.
    expect_valid("root = int .feature \"x\"", inst("1"));
    expect_invalid("root = int .feature \"x\"", inst("\"x\""));
    expect_valid("root = (int .feature \"json\") / (tstr .feature \"cbor\")", inst("\"s\""));
    expect_valid("root = {* (text .feature \"ext\") => any}", inst(R"d({"a": 1})d"));
}

TEST(CddlCompile, MapEntriesNeedKeys) {
    // RFC 8610 section 3.5.1 / Appendix C: unkeyed entries match arrays
    // only; a map entry needs a member key or a group.
    EXPECT_NE(compile_err("root = { 1, 2 }").find("map entry needs a member key"),
              std::string::npos);
    EXPECT_NE(compile_err("root = { int }").find("map entry needs a member key"),
              std::string::npos);
    EXPECT_EQ(compile_err("root = { \"a\": int, * tstr => any }"), "");
    EXPECT_EQ(compile_err("root = { g }\ng = (x: int)"), "");
}
