// test_msgpack.cpp — MessagePack decode/emit (#1949). Pins the spec's
// type table, the strict-minimality surface, ext tag/bytes mapping,
// non-string key diagnostics, trailing/sequence contracts, the SAX face,
// and the encode ledger (minimal widths, float selection, canonical key
// ordering, byte stability).
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdlib.h>

#include <string>
#include <vector>

#include <yeptris.h>

#include "doc.h"
#include "dom/dom.h"

namespace {

struct Dec {
    yeptris_document* doc = nullptr; // internal handle for direct DOM walks
    YeptrisStatus st = YEPTRIS_OK;

    Dec(const std::vector<uint8_t>& bytes, uint32_t opts = 0) {
        doc = (yeptris_document*)yeptris_msgpack_decode(bytes.data(), bytes.size(), opts, &st);
    }
    ~Dec() {
        yeptris_document_free((YeptrisDocument)doc);
    }
    yep_dom* dom() {
        return doc->dom;
    }
    uint32_t root() {
        return doc->dom->docs[0];
    }
};

std::vector<uint8_t> hx(const char* s) {
    std::vector<uint8_t> out;
    for (size_t i = 0; s[i] && s[i + 1]; i += 2) {
        auto v = [](char c) -> int { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
        out.push_back((uint8_t)((v(s[i]) << 4) | v(s[i + 1])));
    }
    return out;
}

std::string hex_of(const uint8_t* p, size_t n) {
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s.push_back(d[p[i] >> 4]);
        s.push_back(d[p[i] & 15]);
    }
    return s;
}

yep_view val(const yep_dom* d, const yep_dnode* n) {
    return yep_dom_view(d, n->value);
}

std::string vstr(const yep_dom* d, const yep_dnode* n) {
    yep_view v = val(d, n);
    return std::string(v.p, v.len);
}

std::string tag_of(const yep_dom* d, const yep_dnode* n) {
    if (n->tag.len == 0) {
        return "";
    }
    yep_view v = yep_dom_view(d, n->tag);
    return std::string(v.p, v.len);
}

// ---- expectation walker ---------------------------------------------

struct E {
    enum K { I, F, S, B, TBOOL, FBOOL, NUL, EXT, ARR, MAP, ANY_ROOT } k;
    std::string text;     // scalar text (int/float/str)
    bool b = false;       // bools
    std::vector<E> items; // array / map (k,v,k,v interleaved)
    std::string tag;      // tag text ("ext:N")
};

const E I_(std::string t) {
    return E{E::I, t, false, {}, ""};
}
const E F_(std::string t) {
    return E{E::F, t, false, {}, ""};
}
const E S_(std::string t) {
    return E{E::S, t, false, {}, ""};
}
const E B_(std::string t) {
    return E{E::B, t, false, {}, ""};
} // binary / ext payload bytes
const E Tb() {
    return E{E::TBOOL, "true", true, {}, ""};
}
const E Fb() {
    return E{E::FBOOL, "false", false, {}, ""};
}
const E Nl() {
    return E{E::NUL, "null", false, {}, ""};
}
const E Ext(std::string tag, std::string payload) {
    return E{E::EXT, payload, false, {}, tag};
}
E A(std::vector<E> xs) {
    E e;
    e.k = E::ARR;
    e.items = std::move(xs);
    return e;
}
E M(std::vector<E> kvs) {
    E e;
    e.k = E::MAP;
    e.items = std::move(kvs);
    return e;
}

::testing::AssertionResult walk(const yep_dom* d, uint32_t id, const E& e, int depth = 0) {
    const yep_dnode* n = &d->nodes[id];
    std::string pad(depth * 2, ' ');
    if (e.k == E::ANY_ROOT) {
        return ::testing::AssertionSuccess();
    }
    std::string tag_txt = tag_of(d, n);
    if (tag_txt != e.tag) {
        return ::testing::AssertionFailure()
               << pad << "tag '" << tag_txt << "' != '" << e.tag << "'";
    }
    switch (e.k) {
    case E::ARR:
    case E::MAP: {
        yep_dom_kind want = e.k == E::ARR ? YEP_DOM_SEQUENCE : YEP_DOM_MAPPING;
        if (n->kind != want) {
            return ::testing::AssertionFailure() << pad << "container kind mismatch";
        }
        size_t want_n = e.items.size();
        if (n->count != want_n) {
            return ::testing::AssertionFailure()
                   << pad << "container count " << n->count << " != " << want_n;
        }
        uint32_t c = n->first_child;
        for (size_t i = 0; i < want_n; i++) {
            if (c == UINT32_MAX) {
                return ::testing::AssertionFailure() << pad << "child chain short at " << i;
            }
            auto r = walk(d, c, e.items[i], depth + 1);
            if (!r)
                return r;
            c = d->nodes[c].next_sibling;
        }
        if (c != UINT32_MAX) {
            return ::testing::AssertionFailure() << pad << "child chain long";
        }
        return ::testing::AssertionSuccess();
    }
    default:
        break;
    }
    if (n->kind != YEP_DOM_SCALAR) {
        return ::testing::AssertionFailure() << pad << "expected scalar";
    }
    std::string got = vstr(d, n);
    switch (e.k) {
    case E::I:
        if (n->tag_id != YEPTRIS_TAG_INT) {
            return ::testing::AssertionFailure() << pad << "int tag_id " << n->tag_id;
        }
        if (got != e.text) {
            return ::testing::AssertionFailure()
                   << pad << "int '" << got << "' != '" << e.text << "'";
        }
        return ::testing::AssertionSuccess();
    case E::F: {
        if (n->tag_id != YEPTRIS_TAG_FLOAT) {
            return ::testing::AssertionFailure() << pad << "float tag_id " << n->tag_id;
        }
        double a = strtod(got.c_str(), nullptr);
        double b = strtod(e.text.c_str(), nullptr);
        if (!(a == b || (std::isnan(a) && std::isnan(b)))) {
            return ::testing::AssertionFailure()
                   << pad << "float '" << got << "' != '" << e.text << "'";
        }
        return ::testing::AssertionSuccess();
    }
    case E::S:
    case E::B:
    case E::EXT:
        if (n->tag_id != 0) {
            return ::testing::AssertionFailure() << pad << "str tag_id " << n->tag_id;
        }
        if (got != e.text) {
            return ::testing::AssertionFailure()
                   << pad << "str '" << got << "' != '" << e.text << "'";
        }
        return ::testing::AssertionSuccess();
    case E::TBOOL:
    case E::FBOOL:
        if (n->tag_id != YEPTRIS_TAG_BOOL || got != e.text) {
            return ::testing::AssertionFailure() << pad << "bool '" << got << "'";
        }
        return ::testing::AssertionSuccess();
    case E::NUL:
        if (n->tag_id != YEPTRIS_TAG_NULL || got != "null") {
            return ::testing::AssertionFailure() << pad << "null '" << got << "'";
        }
        return ::testing::AssertionSuccess();
    default:
        return ::testing::AssertionFailure() << pad << "unhandled kind";
    }
}

void expect_ok_vec(const std::vector<uint8_t>& bytes, const E& e, uint32_t opts = 0) {
    Dec d(bytes, opts);
    ASSERT_EQ(d.st, YEPTRIS_OK) << hex_of(bytes.data(), bytes.size());
    ASSERT_NE(d.doc, nullptr);
    ASSERT_EQ(d.dom()->dcount, 1u);
    EXPECT_TRUE(walk(d.dom(), d.root(), e)) << hex_of(bytes.data(), bytes.size());
}

void expect_ok(const char* hex, const E& e, uint32_t opts = 0) {
    expect_ok_vec(hx(hex), e, opts);
}

void expect_reject(const char* hex, uint32_t opts = 0, YeptrisStatus want = YEPTRIS_ERROR_PARSE) {
    std::vector<uint8_t> bytes = hx(hex);
    Dec d(bytes, opts);
    EXPECT_EQ(d.st, want) << hex;
    EXPECT_EQ(d.doc, nullptr) << hex;
}

std::string enc_hex(YeptrisDocument doc, uint32_t opts) {
    size_t n = 0;
    void* p = yeptris_msgpack_encode(doc, opts, &n);
    if (p == nullptr) {
        return "<null>";
    }
    std::string s = hex_of((const uint8_t*)p, n);
    free(p);
    return s;
}

// ---- the spec's type table -------------------------------------------

TEST(MsgPack, SpecTypeTable) {
    // positive fixint
    expect_ok("00", I_("0"));
    expect_ok("01", I_("1"));
    expect_ok("7f", I_("127"));
    // negative fixint
    expect_ok("e0", I_("-32"));
    expect_ok("ff", I_("-1"));
    // uint 8/16/32/64
    expect_ok("cc80", I_("128"));
    expect_ok("ccff", I_("255"));
    expect_ok("cd0100", I_("256"));
    expect_ok("cdffff", I_("65535"));
    expect_ok("ce00010000", I_("65536"));
    expect_ok("ceffffffff", I_("4294967295"));
    expect_ok("cf0000000100000000", I_("4294967296"));
    expect_ok("cf7fffffffffffffff", I_("9223372036854775807"));
    // uint64 past int64: shortest-double FLOAT text (the shape-2 ledger)
    expect_ok("cf8000000000000000", F_("9223372036854775808"));
    expect_ok("cfffffffffffffffff", F_("18446744073709551616"));
    // int 8/16/32/64
    expect_ok("d0df", I_("-33"));
    expect_ok("d080", I_("-128"));
    expect_ok("d1ff7f", I_("-129"));
    expect_ok("d18000", I_("-32768"));
    expect_ok("d2ffff7fff", I_("-32769"));
    expect_ok("d280000000", I_("-2147483648"));
    expect_ok("d3ffffffff7fffffff", I_("-2147483649"));
    expect_ok("d38000000000000000", I_("-9223372036854775808"));
    // nil / false / true
    expect_ok("c0", Nl());
    expect_ok("c2", Fb());
    expect_ok("c3", Tb());
    // float 32
    expect_ok("ca00000000", F_("0.0"));
    expect_ok("ca80000000", F_("-0.0"));
    expect_ok("ca3f800000", F_("1.0"));
    expect_ok("ca3fc00000", F_("1.5"));
    expect_ok("cac0000000", F_("-2.0"));
    expect_ok("ca47c35000", F_("100000.0"));
    expect_ok("ca7f800000", F_("Infinity"));
    expect_ok("ca7fc00000", F_("NaN"));
    expect_ok("caff800000", F_("-Infinity"));
    // float 64
    expect_ok("cb0000000000000000", F_("0.0"));
    expect_ok("cb8000000000000000", F_("-0.0"));
    expect_ok("cb3ff199999999999a", F_("1.1"));
    expect_ok("cb400921fb54442d18", F_("3.141592653589793"));
    expect_ok("cb7ff0000000000000", F_("Infinity"));
    expect_ok("cb7ff8000000000000", F_("NaN"));
    expect_ok("cbfff0000000000000", F_("-Infinity"));
    // fixstr
    expect_ok("a0", S_(""));
    expect_ok("a161", S_("a"));
    expect_ok("a568656c6c6f", S_("hello"));
    expect_ok("a2225c", S_("\"\\"));
    expect_ok("a2c3bc", S_("\xc3\xbc"));
    expect_ok("a3e6b0b4", S_("\xe6\xb0\xb4"));
    expect_ok("a4f0908591", S_("\xf0\x90\x85\x91"));
    // str 8 (32 bytes — past the fixstr ceiling)
    {
        std::vector<uint8_t> b = {0xd9, 0x20};
        b.insert(b.end(), 32, 'x');
        expect_ok_vec(b, S_(std::string(32, 'x')));
    }
    // str 16 (256 bytes — past the str8 ceiling)
    {
        std::vector<uint8_t> b = {0xda, 0x01, 0x00};
        b.insert(b.end(), 256, 'y');
        expect_ok_vec(b, S_(std::string(256, 'y')));
    }
    // str 32 (65536 bytes — past the str16 ceiling)
    {
        std::vector<uint8_t> b = {0xdb, 0x00, 0x01, 0x00, 0x00};
        b.insert(b.end(), 65536, 'z');
        expect_ok_vec(b, S_(std::string(65536, 'z')));
    }
    // bin 8/16
    expect_ok("c400", B_(""));
    expect_ok("c403010203", B_(std::string("\x01\x02\x03", 3)));
    expect_ok("c402c0ae", B_(std::string("\xc0\xae", 2)));
    {
        std::vector<uint8_t> b = {0xc5, 0x01, 0x00};
        b.insert(b.end(), 256, 0xff);
        expect_ok_vec(b, B_(std::string(256, '\xff')));
    }
    // fixext 1/2/4/8/16 and ext 8/16
    expect_ok("d40102", Ext("ext:1", std::string("\x02", 1)));
    expect_ok("d5ff0102", Ext("ext:-1", std::string("\x01\x02", 2)));
    expect_ok("d60001020304", Ext("ext:0", std::string("\x01\x02\x03\x04", 4)));
    expect_ok("d77f0102030405060708",
              Ext("ext:127", std::string("\x01\x02\x03\x04\x05\x06\x07\x08", 8)));
    {
        std::vector<uint8_t> b = {0xd8, 0x80};
        b.insert(b.end(), 16, 0xab);
        expect_ok_vec(b, Ext("ext:-128", std::string(16, '\xab')));
    }
    expect_ok("c70005", Ext("ext:5", ""));
    expect_ok("c70302616263", Ext("ext:2", "abc"));
    {
        std::vector<uint8_t> b = {0xc8, 0x01, 0x00, 0x09};
        b.insert(b.end(), 256, 0xcd);
        expect_ok_vec(b, Ext("ext:9", std::string(256, '\xcd')));
    }
    // ext 32 (lenient accepts the non-minimal form; strict rejects it)
    expect_ok("c90000000005", Ext("ext:5", ""));
    // fixarray / array16
    expect_ok("90", A({}));
    expect_ok("93010203", A({I_("1"), I_("2"), I_("3")}));
    expect_ok("9301920203920405", A({I_("1"), A({I_("2"), I_("3")}), A({I_("4"), I_("5")})}));
    {
        std::vector<uint8_t> b = {0xdc, 0x00, 0x10};
        for (int i = 0; i < 16; i++) {
            b.push_back(0);
        }
        std::vector<E> xs;
        for (int i = 0; i < 16; i++) {
            xs.push_back(I_("0"));
        }
        expect_ok_vec(b, A(xs));
    }
    // fixmap / map16
    expect_ok("80", M({}));
    expect_ok("81a16101", M({S_("a"), I_("1")}));
    expect_ok("82a16101a16290", M({S_("a"), I_("1"), S_("b"), A({})}));
    expect_ok("82a16190a16281a163c3", M({S_("a"), A({}), S_("b"), M({S_("c"), Tb()})}));
    {
        std::vector<uint8_t> b = {0xde, 0x00, 0x10};
        std::vector<E> kvs;
        for (int i = 0; i < 16; i++) {
            b.push_back(0xa1);
            b.push_back((uint8_t)('a' + i));
            b.push_back(0x01);
            kvs.push_back(S_(std::string(1, (char)('a' + i))));
            kvs.push_back(I_("1"));
        }
        expect_ok_vec(b, M(kvs));
    }
}

TEST(MsgPack, MalformedAndGuards) {
    expect_reject("");                 // empty input: truncated item
    expect_reject("c1");               // reserved byte
    expect_reject("cc");               // truncated uint8
    expect_reject("cd00");             // truncated uint16
    expect_reject("ce000000");         // truncated uint32
    expect_reject("cf00000000000000"); // truncated uint64
    expect_reject("d0");               // truncated int8
    expect_reject("ca0000");           // truncated float32
    expect_reject("cb00000000");       // truncated float64
    expect_reject("a1");               // truncated fixstr payload
    expect_reject("a56865");           // truncated fixstr payload
    expect_reject("d901");             // truncated str8 payload
    expect_reject("c401");             // truncated bin8 payload
    expect_reject("c409");             // truncated bin8 payload
    expect_reject("d401");             // truncated fixext1 payload (type only)
    expect_reject("d4");               // truncated fixext1 type
    expect_reject("c701");             // truncated ext8 type
    expect_reject("c70301");           // truncated ext8 payload
    expect_reject("92");               // array count 2, no items
    expect_reject("9201");             // array count 2, one item (overrun)
    expect_reject("81");               // map 1 pair, no items
    expect_reject("8101");             // map pair missing value (overrun)
    expect_reject("81a161");           // map pair missing value
    expect_reject("dc000f");           // array16 overrun (count past input)
    expect_reject("ddffffffff");       // array32 count past input (no u32 wrap)
    expect_reject("de0001");           // map16 pair missing both items
    expect_reject("dfffffff00");       // map32 truncated length
    // UTF-8 in str
    expect_reject("a1ff", 0, YEPTRIS_ERROR_ENCODING);
    expect_reject("a2c0ae", 0, YEPTRIS_ERROR_ENCODING);
    expect_reject("a3eda080", 0, YEPTRIS_ERROR_ENCODING); // surrogate
    expect_reject("d902c328", 0, YEPTRIS_ERROR_ENCODING); // overlong
    // trailing bytes
    expect_reject("0000");
    expect_reject("c3c0");
    // depth guard: 1001 nested single-element arrays
    {
        std::vector<uint8_t> b(1001, 0x91);
        b.push_back(0x00);
        Dec d(b);
        EXPECT_EQ(d.st, YEPTRIS_ERROR_DEPTH);
        EXPECT_EQ(d.doc, nullptr);
    }
}

TEST(MsgPack, StrictMinimality) {
    // strict ACCEPTS every minimal form
    expect_ok("7f", I_("127"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("cc80", I_("128"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("cd0100", I_("256"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("ce00010000", I_("65536"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("cf0000000100000000", I_("4294967296"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("cf8000000000000000", F_("9223372036854775808"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("e0", I_("-32"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("d0df", I_("-33"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("d1ff7f", I_("-129"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("d2ffff7fff", I_("-32769"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("d3ffffffff7fffffff", I_("-2147483649"), YEPTRIS_MSGPACK_STRICT);
    expect_ok("c70005", Ext("ext:5", ""), YEPTRIS_MSGPACK_STRICT);
    expect_ok("c70302616263", Ext("ext:2", "abc"), YEPTRIS_MSGPACK_STRICT);
    {
        std::vector<uint8_t> b = {0xda, 0x01, 0x00};
        b.insert(b.end(), 256, 'y');
        expect_ok_vec(b, S_(std::string(256, 'y')), YEPTRIS_MSGPACK_STRICT);
    }
    // non-minimal encodings reject under STRICT
    expect_reject("cc7f", YEPTRIS_MSGPACK_STRICT);   // fixint would do
    expect_reject("cd0080", YEPTRIS_MSGPACK_STRICT); // uint8 would do
    expect_reject("cd00ff", YEPTRIS_MSGPACK_STRICT);
    expect_reject("ce00000100", YEPTRIS_MSGPACK_STRICT); // uint16 would do
    expect_reject("ce0000ffff", YEPTRIS_MSGPACK_STRICT);
    expect_reject("cf00000000ffffffff", YEPTRIS_MSGPACK_STRICT); // uint32 would do
    expect_reject("d000", YEPTRIS_MSGPACK_STRICT);               // positive int8
    expect_reject("d07f", YEPTRIS_MSGPACK_STRICT);
    expect_reject("d0ff", YEPTRIS_MSGPACK_STRICT); // negative fixint
    expect_reject("d0e0", YEPTRIS_MSGPACK_STRICT);
    expect_reject("d1ff80", YEPTRIS_MSGPACK_STRICT);             // int8 would do
    expect_reject("d10001", YEPTRIS_MSGPACK_STRICT);             // positive int16
    expect_reject("d2ffff8000", YEPTRIS_MSGPACK_STRICT);         // int16 would do
    expect_reject("d200000001", YEPTRIS_MSGPACK_STRICT);         // positive int32
    expect_reject("d3ffffffff80000000", YEPTRIS_MSGPACK_STRICT); // int32 would do
    expect_reject("d30000000000000001", YEPTRIS_MSGPACK_STRICT); // positive int64
    // str widths
    expect_reject("d90568656c6c6f", YEPTRIS_MSGPACK_STRICT); // fixstr would do
    expect_reject("d91f", YEPTRIS_MSGPACK_STRICT);
    expect_reject("da0020", YEPTRIS_MSGPACK_STRICT); // str8 would do
    expect_reject("da00ff", YEPTRIS_MSGPACK_STRICT);
    expect_reject("db0000ffff0000", YEPTRIS_MSGPACK_STRICT); // str16 would do
    // bin widths
    expect_reject("c50003010203", YEPTRIS_MSGPACK_STRICT); // bin8 would do
    expect_reject("c500ff", YEPTRIS_MSGPACK_STRICT);
    expect_reject("c600000100", YEPTRIS_MSGPACK_STRICT); // bin16 would do
    // ext widths: fixext for 1/2/4/8/16, ext8/16 minimal otherwise
    expect_reject("c7010501", YEPTRIS_MSGPACK_STRICT);
    expect_reject("c702050102", YEPTRIS_MSGPACK_STRICT);
    expect_reject("c7040501020304", YEPTRIS_MSGPACK_STRICT);
    expect_reject("c70805", YEPTRIS_MSGPACK_STRICT);
    expect_reject("c71005", YEPTRIS_MSGPACK_STRICT);
    expect_reject("c800050102030405", YEPTRIS_MSGPACK_STRICT);
    expect_reject("c80010", YEPTRIS_MSGPACK_STRICT);       // fixext16 would do
    expect_reject("c90000010005", YEPTRIS_MSGPACK_STRICT); // ext16 would do
    // array/map widths
    expect_reject("dc000f", YEPTRIS_MSGPACK_STRICT); // fixarray would do
    {
        std::vector<uint8_t> a = {0xdc, 0x00, 0x0f}; // array16 carrying 15 zeros
        a.insert(a.end(), 15, 0);
        Dec lenient(a);
        EXPECT_EQ(lenient.st, YEPTRIS_OK);
        Dec strict(a, YEPTRIS_MSGPACK_STRICT);
        EXPECT_EQ(strict.st, YEPTRIS_ERROR_PARSE);
    }
    expect_reject("dd0000000f", YEPTRIS_MSGPACK_STRICT);   // array16 would do
    expect_reject("de000f", YEPTRIS_MSGPACK_STRICT);       // fixmap would do
    expect_reject("df0000000f", YEPTRIS_MSGPACK_STRICT);   // map16 would do
    expect_reject("c90000000005", YEPTRIS_MSGPACK_STRICT); // ext8 would do
    // reserved byte rejects in both modes
    expect_reject("c1", YEPTRIS_MSGPACK_STRICT);
    // strict key gate: only str keys
    expect_ok("81a16101", M({S_("a"), I_("1")}), YEPTRIS_MSGPACK_STRICT);
    expect_reject("810102", YEPTRIS_MSGPACK_STRICT);
    expect_reject("81c301", YEPTRIS_MSGPACK_STRICT);
    expect_reject("81c001", YEPTRIS_MSGPACK_STRICT);
    expect_reject("81ca3fc0000001", YEPTRIS_MSGPACK_STRICT);
    expect_reject("81c402010201", YEPTRIS_MSGPACK_STRICT);
    expect_reject("81d4050701", YEPTRIS_MSGPACK_STRICT);
    expect_reject("819001", YEPTRIS_MSGPACK_STRICT);
    expect_reject("818001", YEPTRIS_MSGPACK_STRICT);
}

TEST(MsgPack, NonStringKeysMaterialize) {
    // lenient: scalar keys callbacks render diagnostic text
    expect_ok("810102", M({S_("1"), I_("2")}));
    expect_ok("81ff02", M({S_("-1"), I_("2")}));
    expect_ok("81e002", M({S_("-32"), I_("2")}));
    expect_ok("81ccff02", M({S_("255"), I_("2")}));
    expect_ok("81d3800000000000000002", M({S_("-9223372036854775808"), I_("2")}));
    expect_ok("81c202", M({S_("false"), I_("2")}));
    expect_ok("81c302", M({S_("true"), I_("2")}));
    expect_ok("81c002", M({S_("null"), I_("2")}));
    expect_ok("81ca3fc0000002", M({S_("1.5"), I_("2")}));
    expect_ok("81cb3ff199999999999a02", M({S_("1.1"), I_("2")}));
    expect_ok("81c402010202", M({S_("h'0102'"), I_("2")}));
    expect_ok("81d4050702", M({S_("ext(5):h'07'"), I_("2")}));
    expect_ok("81d5ff0a0b02", M({S_("ext(-1):h'0a0b'"), I_("2")}));
    // duplicate keys are kept as pairs (no deduplication, the JSON DOM rule)
    expect_ok("82a16101a16102", M({S_("a"), I_("1"), S_("a"), I_("2")}));
    // structure keys reject in both modes
    expect_reject("819001");
    expect_reject("818001");
    expect_reject("819001", YEPTRIS_MSGPACK_STRICT);
    // a map value that is an array stays fine
    expect_ok("81a161920102", M({S_("a"), A({I_("1"), I_("2")})}));
}

// ---- SAX face --------------------------------------------------------

struct SaxLog {
    std::string log;
    int fail_at = -1; // callback index that returns 0
    int calls = 0;
};

std::string q(const char* p, uint32_t n) {
    return std::string(p, n);
}

static int sax_text(void* ctx, const char* s, uint32_t n, uint8_t tag_id, int is_key,
                    const char* tag, uint32_t tag_len) {
    SaxLog* l = (SaxLog*)ctx;
    (void)tag;
    (void)tag_len;
    l->log += "text(" + q(s, n) + ",tag=" + std::to_string((int)tag_id) +
              ",key=" + std::to_string(is_key) + ");";
    return l->calls++ == l->fail_at ? 0 : 1;
}
static int sax_int(void* ctx, int negative, uint64_t mag, int is_key, const char* tag,
                   uint32_t tag_len) {
    SaxLog* l = (SaxLog*)ctx;
    (void)tag;
    (void)tag_len;
    l->log += std::string("int(") + (negative ? "-" : "") + std::to_string(mag) +
              ",key=" + std::to_string(is_key) + ");";
    return l->calls++ == l->fail_at ? 0 : 1;
}
static int sax_float(void* ctx, double dv, int is_key, const char* tag, uint32_t tag_len) {
    SaxLog* l = (SaxLog*)ctx;
    (void)tag;
    (void)tag_len;
    l->log += "float(" + std::to_string(dv) + ",key=" + std::to_string(is_key) + ");";
    return l->calls++ == l->fail_at ? 0 : 1;
}
static int sax_str(void* ctx, const unsigned char* p, uint32_t n, int borrowed, int is_key,
                   const char* tag, uint32_t tag_len) {
    SaxLog* l = (SaxLog*)ctx;
    (void)tag;
    (void)tag_len;
    l->log += "str(" + std::string((const char*)p, n) + ",b=" + std::to_string(borrowed) +
              ",key=" + std::to_string(is_key) + ");";
    return l->calls++ == l->fail_at ? 0 : 1;
}
static int sax_bytes(void* ctx, const unsigned char* p, uint32_t n, int borrowed, int is_key,
                     const char* tag, uint32_t tag_len) {
    SaxLog* l = (SaxLog*)ctx;
    l->log += "bytes(" + hex_of(p, n) + ",b=" + std::to_string(borrowed) +
              ",key=" + std::to_string(is_key) +
              ",tag=" + (tag ? q(tag, tag_len) : std::string("-")) + ");";
    return l->calls++ == l->fail_at ? 0 : 1;
}
static int sax_open(void* ctx, int is_map, uint64_t cap, const char* tag, uint32_t tag_len) {
    SaxLog* l = (SaxLog*)ctx;
    (void)tag;
    (void)tag_len;
    l->log +=
        std::string("open(") + (is_map ? "map" : "arr") + ",cap=" + std::to_string(cap) + ");";
    return l->calls++ == l->fail_at ? 0 : 1;
}
static int sax_close(void* ctx, int is_map) {
    SaxLog* l = (SaxLog*)ctx;
    l->log += std::string("close(") + (is_map ? "map" : "arr") + ");";
    return l->calls++ == l->fail_at ? 0 : 1;
}

static yeptris_msgpack_sax make_sax(SaxLog* l) {
    return yeptris_msgpack_sax{l,       sax_text,  sax_int,  sax_float,
                               sax_str, sax_bytes, sax_open, sax_close};
}

TEST(MsgPackSax, CallbackOrderAndShapes) {
    // {"a": 1, "b": [true, null, -5, 1.5, h'0102', ext(1, 02)]}
    std::vector<uint8_t> b = hx("82a16101a16296c3c0fbcb3ff8000000000000c4020102d40102");
    SaxLog l;
    yeptris_msgpack_sax s = make_sax(&l);
    YeptrisStatus st = YEPTRIS_ERROR_ARG;
    YeptrisStatus rc = yeptris_msgpack_decode_sax(b.data(), b.size(), 0, &s, nullptr, &st);
    EXPECT_EQ(rc, YEPTRIS_OK);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(l.log, "open(map,cap=4);"
                     "str(a,b=1,key=1);"
                     "int(1,key=0);"
                     "str(b,b=1,key=1);"
                     "open(arr,cap=6);"
                     "text(true,tag=3,key=0);"
                     "text(null,tag=4,key=0);"
                     "int(-5,key=0);"
                     "float(1.500000,key=0);"
                     "bytes(0102,b=1,key=0,tag=-);"
                     "bytes(02,b=1,key=0,tag=ext:1);"
                     "close(arr);"
                     "close(map);");
}

TEST(MsgPackSax, ConsumedWalksStreamAndSkipsTrailingCheck) {
    std::vector<uint8_t> b = hx("0181a16102"); // two concatenated items: 01, {"a":2}
    SaxLog l;
    yeptris_msgpack_sax s = make_sax(&l);
    // consumed == NULL: trailing bytes reject
    YeptrisStatus st = YEPTRIS_ERROR_ARG;
    EXPECT_EQ(yeptris_msgpack_decode_sax(b.data(), b.size(), 0, &s, nullptr, &st),
              YEPTRIS_ERROR_PARSE);
    // consumed != NULL: first item's extent in out_consumed
    SaxLog l2;
    yeptris_msgpack_sax s2 = make_sax(&l2);
    size_t used = 0;
    st = YEPTRIS_ERROR_ARG;
    EXPECT_EQ(yeptris_msgpack_decode_sax(b.data(), b.size(), 0, &s2, &used, &st), YEPTRIS_OK);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(used, 1u);
    // advance and decode the map
    size_t used2 = 0;
    SaxLog l3;
    yeptris_msgpack_sax s3 = make_sax(&l3);
    EXPECT_EQ(yeptris_msgpack_decode_sax(b.data() + used, b.size() - used, 0, &s3, &used2, &st),
              YEPTRIS_OK);
    EXPECT_EQ(used + used2, b.size());
    EXPECT_EQ(used2, 4u);
    EXPECT_EQ(l3.log, "open(map,cap=2);str(a,b=1,key=1);int(2,key=0);close(map);");
}

TEST(MsgPackSax, SinkFailureAndArgContract) {
    std::vector<uint8_t> b = hx("9201c3"); // [1, true]
    SaxLog l;
    l.fail_at = 1; // the bool text callback fails
    yeptris_msgpack_sax s = make_sax(&l);
    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_msgpack_decode_sax(b.data(), b.size(), 0, &s, nullptr, &st),
              YEPTRIS_ERROR_MEMORY);
    EXPECT_EQ(st, YEPTRIS_ERROR_MEMORY);
    // arg contract
    SaxLog l4;
    yeptris_msgpack_sax s4 = make_sax(&l4);
    EXPECT_EQ(yeptris_msgpack_decode_sax(b.data(), b.size(), 0, nullptr, nullptr, &st),
              YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_msgpack_decode_sax(b.data(), b.size(), 0x80, &s4, nullptr, &st),
              YEPTRIS_ERROR_ARG);
    yeptris_msgpack_sax missing = s4;
    missing.close = nullptr;
    EXPECT_EQ(yeptris_msgpack_decode_sax(b.data(), b.size(), 0, &missing, nullptr, &st),
              YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_msgpack_decode_sax(b.data(), b.size(), 0, &s4, nullptr, &st), YEPTRIS_OK);
    // strict flag rides opts: a non-string key rejects in strict
    std::vector<uint8_t> k = hx("810102");
    SaxLog l5;
    yeptris_msgpack_sax s5 = make_sax(&l5);
    EXPECT_EQ(
        yeptris_msgpack_decode_sax(k.data(), k.size(), YEPTRIS_MSGPACK_STRICT, &s5, nullptr, &st),
        YEPTRIS_ERROR_PARSE);
}

// ---- sequences -------------------------------------------------------

struct SeqSink {
    std::vector<std::string> canon;
    std::vector<std::string> raw;
    size_t abort_at = SIZE_MAX;
};

static int seq_cb(void* ctx, YeptrisDocument item, size_t index) {
    SeqSink* s = (SeqSink*)ctx;
    if (index == s->abort_at) {
        yeptris_document_free(item);
        return 1;
    }
    s->canon.push_back(enc_hex(item, YEPTRIS_MSGPACK_CANONICAL));
    s->raw.push_back(enc_hex(item, 0));
    yeptris_document_free(item);
    return 0;
}

TEST(MsgPackSeq, DecodeSequenceAndErrors) {
    std::vector<uint8_t> b = hx("01c381a16102");
    SeqSink sink;
    YeptrisStatus st = YEPTRIS_ERROR_ARG;
    size_t n = yeptris_msgpack_decode_sequence(b.data(), b.size(), 0, seq_cb, &sink, &st);
    EXPECT_EQ(n, 3u);
    EXPECT_EQ(st, YEPTRIS_OK);
    ASSERT_EQ(sink.canon.size(), 3u);
    EXPECT_EQ(sink.canon[0], "01");
    EXPECT_EQ(sink.canon[1], "c3");
    EXPECT_EQ(sink.canon[2], "81a16102");
    // empty stream is valid
    SeqSink empty;
    EXPECT_EQ(yeptris_msgpack_decode_sequence("", 0, 0, seq_cb, &empty, &st), 0u);
    EXPECT_EQ(st, YEPTRIS_OK);
    // truncated trailing item: item index and byte offset on the error channel
    std::vector<uint8_t> bad = hx("0102a5");
    SeqSink partial;
    EXPECT_EQ(yeptris_msgpack_decode_sequence(bad.data(), bad.size(), 0, seq_cb, &partial, &st),
              2u);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    uint32_t line = 0, col = 0;
    std::string msg = yeptris_last_error(&line, &col);
    EXPECT_NE(msg.find("item 2"), std::string::npos) << msg;
    EXPECT_NE(msg.find("byte 2"), std::string::npos) << msg;
    // malformed head: 0xc1 is the only reserved byte
    std::vector<uint8_t> rsv = hx("01c1");
    SeqSink p2;
    EXPECT_EQ(yeptris_msgpack_decode_sequence(rsv.data(), rsv.size(), 0, seq_cb, &p2, &st), 1u);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    // callback abort stops the walk and reports OK
    SeqSink ab;
    ab.abort_at = 1;
    EXPECT_EQ(yeptris_msgpack_decode_sequence(b.data(), b.size(), 0, seq_cb, &ab, &st), 1u);
    EXPECT_EQ(st, YEPTRIS_OK);
    // strict rides the items
    std::vector<uint8_t> nm = hx("01cc7f");
    SeqSink p3;
    EXPECT_EQ(yeptris_msgpack_decode_sequence(nm.data(), nm.size(), YEPTRIS_MSGPACK_STRICT, seq_cb,
                                              &p3, &st),
              1u);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
}

TEST(MsgPackSeq, EncodeSequence) {
    std::vector<uint8_t> b1 = hx("01");
    std::vector<uint8_t> b2 = hx("81a16102");
    Dec d1(b1), d2(b2);
    ASSERT_EQ(d1.st, YEPTRIS_OK);
    ASSERT_EQ(d2.st, YEPTRIS_OK);
    YeptrisDocument items[2] = {(YeptrisDocument)d1.doc, (YeptrisDocument)d2.doc};
    size_t need = yeptris_msgpack_encode_sequence_into(items, 2, 0, nullptr, 0);
    EXPECT_EQ(need, 5u); // 01 + 81 a1 61 02
    std::vector<uint8_t> out(need + 8, 0xee);
    EXPECT_EQ(yeptris_msgpack_encode_sequence_into(items, 2, 0, out.data(), out.size()), need);
    EXPECT_EQ(hex_of(out.data(), need), "0181a16102");
    // too-small cap: writes nothing, returns the need
    std::vector<uint8_t> small(need, 0xee);
    EXPECT_EQ(yeptris_msgpack_encode_sequence_into(items, 2, 0, small.data(), need - 1), need);
    EXPECT_EQ(small, std::vector<uint8_t>(need, 0xee));
    size_t len = 0;
    void* whole = yeptris_msgpack_encode_sequence(items, 2, 0, &len);
    ASSERT_NE(whole, nullptr);
    EXPECT_EQ(len, need);
    EXPECT_EQ(hex_of((const uint8_t*)whole, len), "0181a16102");
    free(whole);
    // empty / null contract
    EXPECT_EQ(yeptris_msgpack_encode_sequence_into(nullptr, 0, 0, nullptr, 0), 0u);
    EXPECT_EQ(yeptris_msgpack_encode_sequence(nullptr, 0, 0, &len), nullptr);
    YeptrisDocument with_null[2] = {items[0], nullptr};
    EXPECT_EQ(yeptris_msgpack_encode_sequence_into(with_null, 2, 0, nullptr, 0), 0u);
}

// ---- encode ----------------------------------------------------------

TEST(MsgPackEncode, CanonicalReencode) {
    struct Row {
        const char* in;
        const char* out;
    };
    const Row rows[] = {
        {"00", "00"},
        {"7f", "7f"},
        {"e0", "e0"},
        {"ff", "ff"},
        {"cc80", "cc80"},
        {"ccff", "ccff"},
        {"cd0100", "cd0100"},
        {"cdffff", "cdffff"},
        {"ce00010000", "ce00010000"},
        {"ceffffffff", "ceffffffff"},
        {"cf0000000100000000", "cf0000000100000000"},
        // 2^63-1 stays int64; 2^63 (past int64) -> float32 exact power of two
        {"cf7fffffffffffffff", "cf7fffffffffffffff"},
        {"cf8000000000000000", "ca5f000000"},
        // 2^64-1 -> double rounds to 2^64 -> float32 exact
        {"cfffffffffffffffff", "ca5f800000"},
        {"d0df", "d0df"},
        {"d080", "d080"},
        {"d1ff7f", "d1ff7f"},
        {"d1ff80", "d080"}, // int16 -128 -> int8
        {"d2ffff7fff", "d2ffff7fff"},
        {"d38000000000000000", "d38000000000000000"},
        {"c0", "c0"},
        {"c2", "c2"},
        {"c3", "c3"},
        {"ca3fc00000", "ca3fc00000"}, // 1.5 float32 exact
        {"ca00000000", "ca00000000"},
        {"ca80000000", "ca80000000"},
        {"cb3ff0000000000000", "ca3f800000"},         // 1.0 double -> float32
        {"cb3ff199999999999a", "cb3ff199999999999a"}, // 1.1 needs float64
        {"cb7ff0000000000000", "ca7f800000"},         // inf -> float32
        {"cbfff0000000000000", "caff800000"},
        {"cb7ff8000000000000", "ca7fc00000"}, // NaN canonicalizes (sign dropped)
        {"cbfff8000000000000", "ca7fc00000"},
        {"ca7fc00000", "ca7fc00000"},
        {"a0", "a0"},
        {"a568656c6c6f", "a568656c6c6f"},
        {"c403616263", "a3616263"}, // bin with valid UTF-8 -> str
        {"c400", "a0"},             // empty bin -> empty str
        {"c402c0ae", "c402c0ae"},   // invalid UTF-8 stays bin
        {"d40102", "d40102"},       // fixext1 exact
        {"d5ff0102", "d5ff0102"},   // timestamp ext stays tag+bytes
        {"d60001020304", "d60001020304"},
        {"c70005", "c70005"}, // empty ext
        {"c70302616263", "c70302616263"},
        {"90", "90"},
        {"93010203", "93010203"},
        {"80", "80"},
        {"81a16101", "81a16101"},
        {"82a16101a16290", "82a16101a16290"},
        {"81a161920102", "81a161920102"},
        // lenient int key materialized as the string "1"
        {"810102", "81a13102"},
    };
    for (const Row& r : rows) {
        std::vector<uint8_t> bytes = hx(r.in);
        Dec d(bytes);
        ASSERT_EQ(d.st, YEPTRIS_OK) << r.in;
        std::string got = enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL);
        EXPECT_EQ(got, std::string(r.out)) << r.in;
        if (got != std::string(r.out))
            break;
    }
}

TEST(MsgPackEncode, CanonicalKeyOrderingAndStability) {
    // decoded map {"b":3,"a":2,"c":1} -> sorted a, b, c by encoded bytes
    std::vector<uint8_t> bytes = hx("83a16203a16102a16301");
    Dec d(bytes);
    ASSERT_EQ(d.st, YEPTRIS_OK);
    EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL), "83a16102a16203a16301");
    EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, 0), "83a16203a16102a16301"); // insertion order
    // stability: repeated encodes byte-identical
    EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL),
              enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL));
    // bytewise on ENCODED forms: "a" (a1 61) < "z" (a1 7a) < "aa" (a2 61 61)
    std::vector<uint8_t> b2 = hx("83a17a01a2616102a16103");
    Dec d2(b2);
    ASSERT_EQ(d2.st, YEPTRIS_OK);
    EXPECT_EQ(enc_hex((YeptrisDocument)d2.doc, YEPTRIS_MSGPACK_CANONICAL),
              "83a16103a17a01a2616102");
    // nested maps sort recursively; sizing query == written count
    std::vector<uint8_t> b3 = hx("82a16282a16201a16102a16103");
    Dec d3(b3);
    ASSERT_EQ(d3.st, YEPTRIS_OK);
    std::string canon = enc_hex((YeptrisDocument)d3.doc, YEPTRIS_MSGPACK_CANONICAL);
    EXPECT_EQ(canon, "82a16103a16282a16102a16201");
    size_t need =
        yeptris_msgpack_encode_into((YeptrisDocument)d3.doc, YEPTRIS_MSGPACK_CANONICAL, nullptr, 0);
    std::vector<uint8_t> sink(need + 8, 0xee);
    size_t wrote = yeptris_msgpack_encode_into((YeptrisDocument)d3.doc, YEPTRIS_MSGPACK_CANONICAL,
                                               sink.data(), sink.size());
    EXPECT_EQ(wrote, need);
    EXPECT_EQ(hex_of(sink.data(), need), canon);
    EXPECT_EQ(yeptris_msgpack_encode_into((YeptrisDocument)d3.doc, YEPTRIS_MSGPACK_CANONICAL,
                                          sink.data(), need - 1),
              need);
}

TEST(MsgPackEncode, CanonicalSizingSurvivesMapArrayRealloc) {
    // the #152 shape over the MessagePack encoder: many maps force the
    // canonical prep array to grow while recursion holds indices
    for (int n : {1, 8, 10, 11, 15, 100}) {
        std::string yaml = "users:\n";
        for (int i = 1; i <= n; i++) {
            yaml += "- id: " + std::to_string(i) + "\n  p:\n    q:\n      r: s\n";
        }
        size_t olen = 0;
        YeptrisStatus pst = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(yaml.data(), yaml.size(), &pst);
        ASSERT_EQ(pst, YEPTRIS_OK) << n;
        void* out = yeptris_msgpack_encode(doc, YEPTRIS_MSGPACK_CANONICAL, &olen);
        ASSERT_NE(out, nullptr) << n;
        EXPECT_GT(olen, 0u) << n;
        free(out);
        yeptris_document_free(doc);
    }
}

TEST(MsgPackEncode, RoundtripAndStrictDecode) {
    const char* vectors[] = {
        "00",
        "7f",
        "e0",
        "cc80",
        "cd0100",
        "ce00010000",
        "cf0000000100000000",
        "cf8000000000000000",
        "cfffffffffffffffff",
        "d0df",
        "d080",
        "d1ff7f",
        "d2ffff7fff",
        "d38000000000000000",
        "c0",
        "c2",
        "c3",
        "ca3fc00000",
        "cb3ff199999999999a",
        "cb7ff8000000000000",
        "a0",
        "a568656c6c6f",
        "a2225c",
        "a4f0908591",
        "c402c0ae",
        "d40102",
        "d5ff0102",
        "c70302616263",
        "93010203",
        "9301920203920405",
        "82a16101a16290",
        "81a16101",
        "c70005",
    };
    for (const char* v : vectors) {
        std::vector<uint8_t> a = hx(v);
        Dec first(a);
        ASSERT_EQ(first.st, YEPTRIS_OK) << v;
        size_t n = 0;
        void* enc =
            yeptris_msgpack_encode((YeptrisDocument)first.doc, YEPTRIS_MSGPACK_CANONICAL, &n);
        ASSERT_NE(enc, nullptr) << v;
        std::vector<uint8_t> e((uint8_t*)enc, (uint8_t*)enc + n);
        free(enc);
        // canonical bytes must re-decode under STRICT and be byte-stable
        Dec second(e, YEPTRIS_MSGPACK_STRICT);
        ASSERT_EQ(second.st, YEPTRIS_OK) << v;
        EXPECT_TRUE(walk(second.dom(), second.root(), E{E::ANY_ROOT, "", false, {}, ""})) << v;
        EXPECT_EQ(enc_hex((YeptrisDocument)second.doc, YEPTRIS_MSGPACK_CANONICAL),
                  hex_of(e.data(), e.size()))
            << v;
    }
}

TEST(MsgPackEncode, WidthBoundariesAndExtRoundtrip) {
    // str8 boundary: 31 bytes fixstr, 32 bytes str8; bin16 boundary 255/256
    {
        std::vector<uint8_t> b = {0xa0};
        b.resize(1 + 31, 'a');
        b[0] = (uint8_t)(0xa0 | 31);
        Dec d(b);
        ASSERT_EQ(d.st, YEPTRIS_OK);
        EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL),
                  hex_of(b.data(), b.size()));
    }
    {
        std::vector<uint8_t> b = {0xd9, 32};
        b.insert(b.end(), 32, 'a');
        Dec d(b);
        ASSERT_EQ(d.st, YEPTRIS_OK);
        EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL),
                  hex_of(b.data(), b.size()));
    }
    {
        std::vector<uint8_t> b = {0xc4, 255};
        b.insert(b.end(), 255, 0xff);
        Dec d(b);
        ASSERT_EQ(d.st, YEPTRIS_OK);
        EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL),
                  hex_of(b.data(), b.size()));
    }
    {
        std::vector<uint8_t> b = {0xc5, 1, 0};
        b.insert(b.end(), 256, 0xff);
        Dec d(b);
        ASSERT_EQ(d.st, YEPTRIS_OK);
        EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL),
                  hex_of(b.data(), b.size()));
    }
    // ext sizes: fixext1/2/4/8/16 + ext8 for the rest
    const uint8_t fixmarks[5] = {0xd4, 0xd5, 0xd6, 0xd7, 0xd8};
    const size_t lens[] = {1, 2, 4, 8, 16};
    for (int i = 0; i < 5; i++) {
        std::vector<uint8_t> b = {fixmarks[i], 0x01};
        b.insert(b.end(), lens[i], 0x5a);
        Dec d(b);
        ASSERT_EQ(d.st, YEPTRIS_OK) << i;
        EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL),
                  hex_of(b.data(), b.size()))
            << i;
    }
    // ext payload of 3 -> ext8; payload of 0 -> ext8; ext16 at 256
    {
        std::vector<uint8_t> b = {0xc7, 3, 0xfe, 1, 2, 3};
        Dec d(b);
        ASSERT_EQ(d.st, YEPTRIS_OK);
        EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL),
                  hex_of(b.data(), b.size()));
    }
    {
        std::vector<uint8_t> b = {0xc7, 0, 0x80};
        Dec d(b);
        ASSERT_EQ(d.st, YEPTRIS_OK);
        EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL),
                  hex_of(b.data(), b.size()));
    }
    {
        std::vector<uint8_t> b = {0xc8, 1, 0, 0x80};
        b.insert(b.end(), 256, 0x11);
        Dec d(b);
        ASSERT_EQ(d.st, YEPTRIS_OK);
        EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL),
                  hex_of(b.data(), b.size()));
    }
    // ext with valid-UTF-8 payload still re-encodes as ext (the tag wins)
    std::vector<uint8_t> te = hx("c70303616263");
    Dec dt(te);
    ASSERT_EQ(dt.st, YEPTRIS_OK);
    EXPECT_EQ(enc_hex((YeptrisDocument)dt.doc, YEPTRIS_MSGPACK_CANONICAL), "c70303616263");
}

TEST(MsgPackEncode, UnencodableAndContract) {
    EXPECT_EQ(yeptris_msgpack_encode_into(nullptr, 0, nullptr, 0), 0u);
    // YAML alias: the MessagePack model has none
    const char* ys = "a: &x 1\nb: *x\n";
    std::string src(ys);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t n = 0;
    EXPECT_EQ(yeptris_msgpack_encode(doc, YEPTRIS_MSGPACK_CANONICAL, &n), nullptr);
    yeptris_document_free(doc);
    // YAML -> MessagePack -> tree check (canonical key order)
    const char* y2 = "name: yeptris\ncount: 7\nvals: [1, 2, 3]\nratio: 1.5\nok: true\n";
    std::string s3(y2);
    doc = yeptris_parse(s3.data(), s3.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    void* enc = yeptris_msgpack_encode(doc, YEPTRIS_MSGPACK_CANONICAL, &n);
    ASSERT_NE(enc, nullptr);
    {
        std::vector<uint8_t> encbuf((uint8_t*)enc, (uint8_t*)enc + n);
        Dec back(encbuf);
        ASSERT_EQ(back.st, YEPTRIS_OK);
        EXPECT_TRUE(walk(
            back.dom(), back.root(),
            // encoded-key bytewise order: "ok" (a2) < name/vals (a4, n<v)
            // < count/ratio (a5, c<r)
            M({S_("ok"), Tb(), S_("name"), S_("yeptris"), S_("vals"),
               A({I_("1"), I_("2"), I_("3")}), S_("count"), I_("7"), S_("ratio"), F_("1.5")})));
        free(enc);
    }
    yeptris_document_free(doc);
}

// ---- the timestamp extension (ext -1) (#1999) -------------------------

struct TsVector {
    int64_t sec;
    uint32_t ns;
    const char* payload; // the ext payload hex
    const char* item;    // the full ext item hex (type -1, shortest form)
};

// The spec's three forms at their boundaries (payloads computed from the
// spec's bit layouts: 32-bit unsigned seconds; 64-bit = 30-bit nanos |
// 34-bit unsigned seconds; 96-bit = 32-bit unsigned nanos + 64-bit signed
// seconds).
const TsVector kTsVectors[] = {
    {0, 0, "00000000", "d6ff00000000"},
    {1, 0, "00000001", "d6ff00000001"},
    {INT64_C(4294967295), 0, "ffffffff", "d6ffffffffff"},
    {INT64_C(4294967296), 0, "0000000100000000", "d7ff0000000100000000"},
    {INT64_C(17179869183), 0, "00000003ffffffff", "d7ff00000003ffffffff"},
    {0, 1, "0000000400000000", "d7ff0000000400000000"},
    {1, 1, "0000000400000001", "d7ff0000000400000001"},
    {INT64_C(4294967295), 999999999, "ee6b27fcffffffff", "d7ffee6b27fcffffffff"},
    {INT64_C(17179869183), 999999999, "ee6b27ffffffffff", "d7ffee6b27ffffffffff"},
    {INT64_C(17179869184), 0, "000000000000000400000000", "c70cff000000000000000400000000"},
    {INT64_C(-1), 0, "00000000ffffffffffffffff", "c70cff00000000ffffffffffffffff"},
    {INT64_C(-1), 999999999, "3b9ac9ffffffffffffffffff", "c70cff3b9ac9ffffffffffffffffff"},
    {INT64_MIN, 0, "000000008000000000000000", "c70cff000000008000000000000000"},
    {INT64_MAX, 999999999, "3b9ac9ff7fffffffffffffff", "c70cff3b9ac9ff7fffffffffffffff"},
};

TEST(MsgPackTimestamp, DecodeWireForms) {
    for (const TsVector& v : kTsVectors) {
        std::vector<uint8_t> p = hx(v.payload);
        int64_t sec = 99;
        uint32_t ns = 99;
        EXPECT_EQ(yeptris_msgpack_timestamp_parts(p.data(), p.size(), &sec, &ns), YEPTRIS_OK)
            << v.payload;
        EXPECT_EQ(sec, v.sec) << v.payload;
        EXPECT_EQ(ns, v.ns) << v.payload;
        // the DOM contract: the item decodes to tag ext:-1 + payload bytes,
        // and STRICT accepts every shortest form
        expect_ok(v.item, Ext("ext:-1", std::string((const char*)p.data(), p.size())),
                  YEPTRIS_MSGPACK_STRICT);
    }
}

TEST(MsgPackTimestamp, DecodeMalformed) {
    // payload lengths other than 4/8/12 are malformed
    const size_t bad_lens[] = {0, 1, 2, 3, 5, 6, 7, 9, 10, 11, 13, 16};
    std::vector<uint8_t> bytes(16, 0);
    for (size_t n : bad_lens) {
        int64_t sec = 7;
        uint32_t ns = 7;
        EXPECT_EQ(yeptris_msgpack_timestamp_parts(bytes.data(), n, &sec, &ns), YEPTRIS_ERROR_PARSE)
            << n;
        EXPECT_EQ(sec, 7);
        EXPECT_EQ(ns, 7u);
    }
    // nanoseconds above 999999999 reject in both the 64-bit and 96-bit forms
    const char* bad_nanos[] = {
        "ee6b280000000000",         // ts64: nanos 1000000000, sec 0
        "fffffffc00000000",         // ts64: nanos 2^30-1, sec 0
        "3b9aca000000000000000000", // ts96: nanos 1000000000, sec 0
        "ffffffff0000000000000000", // ts96: nanos 2^32-1, sec 0
    };
    for (const char* h : bad_nanos) {
        std::vector<uint8_t> p = hx(h);
        int64_t sec = 0;
        uint32_t ns = 0;
        EXPECT_EQ(yeptris_msgpack_timestamp_parts(p.data(), p.size(), &sec, &ns),
                  YEPTRIS_ERROR_PARSE)
            << h;
        uint32_t line = 0, col = 0;
        std::string msg = yeptris_last_error(&line, &col);
        EXPECT_NE(msg.find("nanoseconds"), std::string::npos) << msg;
    }
    // NULL payload is an argument error; a NULL out pointer discards that field
    EXPECT_EQ(yeptris_msgpack_timestamp_parts(nullptr, 4, nullptr, nullptr), YEPTRIS_ERROR_ARG);
    std::vector<uint8_t> p = hx("0000000400000001"); // ts64 (sec 1, ns 1)
    int64_t sec = 0;
    uint32_t ns = 0;
    EXPECT_EQ(yeptris_msgpack_timestamp_parts(p.data(), p.size(), &sec, nullptr), YEPTRIS_OK);
    EXPECT_EQ(sec, 1);
    EXPECT_EQ(yeptris_msgpack_timestamp_parts(p.data(), p.size(), nullptr, &ns), YEPTRIS_OK);
    EXPECT_EQ(ns, 1u);
    EXPECT_EQ(yeptris_msgpack_timestamp_parts(p.data(), p.size(), nullptr, nullptr), YEPTRIS_OK);
}

TEST(MsgPackTimestamp, EncodeShortestForms) {
    for (const TsVector& v : kTsVectors) {
        unsigned char out[12];
        memset(out, 0xAA, sizeof(out));
        size_t w = 0;
        EXPECT_EQ(yeptris_msgpack_timestamp_encode(v.sec, v.ns, out, sizeof(out), &w), YEPTRIS_OK);
        EXPECT_EQ(hex_of(out, w), std::string(v.payload)) << v.sec << "/" << v.ns;
        // round-trip: the encoded payload decodes back to the same fields
        int64_t sec = 0;
        uint32_t ns = 0;
        EXPECT_EQ(yeptris_msgpack_timestamp_parts(out, w, &sec, &ns), YEPTRIS_OK);
        EXPECT_EQ(sec, v.sec);
        EXPECT_EQ(ns, v.ns);
    }
    // sizing query: out == NULL reports the need
    size_t w = 0;
    EXPECT_EQ(yeptris_msgpack_timestamp_encode(0, 0, nullptr, 0, &w), YEPTRIS_OK);
    EXPECT_EQ(w, 4u);
    EXPECT_EQ(yeptris_msgpack_timestamp_encode(INT64_C(4294967296), 0, nullptr, 0, &w), YEPTRIS_OK);
    EXPECT_EQ(w, 8u);
    EXPECT_EQ(yeptris_msgpack_timestamp_encode(-1, 0, nullptr, 0, &w), YEPTRIS_OK);
    EXPECT_EQ(w, 12u);
    // written may be NULL; an exact or oversized cap writes
    unsigned char out[12];
    memset(out, 0xAA, sizeof(out));
    EXPECT_EQ(yeptris_msgpack_timestamp_encode(1, 0, out, 12, nullptr), YEPTRIS_OK);
    EXPECT_EQ(hex_of(out, 4), "00000001");
    memset(out, 0xAA, sizeof(out));
    w = 0;
    EXPECT_EQ(yeptris_msgpack_timestamp_encode(1, 0, out, 4, &w), YEPTRIS_OK);
    EXPECT_EQ(w, 4u);
    EXPECT_EQ(hex_of(out, 4), "00000001");
    // a short cap writes nothing and reports the need
    memset(out, 0xAA, sizeof(out));
    w = 0;
    EXPECT_EQ(yeptris_msgpack_timestamp_encode(-1, 0, out, 11, &w), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(w, 12u);
    for (size_t k = 0; k < sizeof(out); k++) {
        EXPECT_EQ(out[k], 0xAA);
    }
    // nanoseconds out of range
    memset(out, 0xAA, sizeof(out));
    w = 99;
    EXPECT_EQ(yeptris_msgpack_timestamp_encode(0, 1000000000u, out, sizeof(out), &w),
              YEPTRIS_ERROR_ARG);
    EXPECT_EQ(w, 0u);
    EXPECT_EQ(yeptris_msgpack_timestamp_encode(0, UINT32_MAX, out, sizeof(out), &w),
              YEPTRIS_ERROR_ARG);
    EXPECT_EQ(w, 0u);
    EXPECT_EQ(out[0], 0xAA);
}

TEST(MsgPackTimestamp, StrictMinimalityAndEncodeNormalization) {
    // A non-minimal timestamp is accepted by lenient decode (the DOM keeps
    // tag ext:-1 + payload bytes) and re-encoded in its shortest form by
    // both encode modes; STRICT rejects it as non-minimal.
    struct NonMinimal {
        const char* item;    // the non-minimal wire item
        const char* payload; // its payload bytes
        const char* minimal; // the shortest item for the same value
    };
    const NonMinimal nm[] = {
        {"d7ff0000000000000000", "0000000000000000", "d6ff00000000"}, // ts64 (0, 0)
        {"d7ff0000000000000001", "0000000000000001", "d6ff00000001"}, // ts64 (1, 0)
        {"d7ff00000000ffffffff", "00000000ffffffff", "d6ffffffffff"}, // ts64 (2^32-1, 0)
        {"c70cff000000000000000000000000", "000000000000000000000000", "d6ff00000000"},
        {"c70cff3b9ac9ff00000003ffffffff", "3b9ac9ff00000003ffffffff",
         "d7ffee6b27ffffffffff"}, // ts96 (2^34-1, 999999999) -> ts64
        {"c70cff000000050000000100000000", "000000050000000100000000",
         "d7ff0000001500000000"}, // ts96 (2^32, 5) -> ts64
    };
    for (const NonMinimal& v : nm) {
        std::vector<uint8_t> b = hx(v.item);
        std::vector<uint8_t> p = hx(v.payload);
        Dec lenient(b);
        ASSERT_EQ(lenient.st, YEPTRIS_OK) << v.item;
        EXPECT_TRUE(walk(lenient.dom(), lenient.root(),
                         Ext("ext:-1", std::string((const char*)p.data(), p.size()))))
            << v.item;
        Dec strict(b, YEPTRIS_MSGPACK_STRICT);
        EXPECT_EQ(strict.st, YEPTRIS_ERROR_PARSE) << v.item;
        EXPECT_EQ(strict.doc, nullptr) << v.item;
        uint32_t line = 0, col = 0;
        std::string msg = yeptris_last_error(&line, &col);
        EXPECT_NE(msg.find("non-minimal timestamp"), std::string::npos) << msg;
        // both encode modes emit the shortest form
        EXPECT_EQ(enc_hex((YeptrisDocument)lenient.doc, YEPTRIS_MSGPACK_CANONICAL), v.minimal)
            << v.item;
        size_t n = 0;
        void* enc = yeptris_msgpack_encode((YeptrisDocument)lenient.doc, 0, &n);
        ASSERT_NE(enc, nullptr);
        EXPECT_EQ(hex_of((const uint8_t*)enc, n), std::string(v.minimal)) << v.item;
        free(enc);
        // the normalized bytes are stable: strict decode -> canonical encode
        std::vector<uint8_t> m = hx(v.minimal);
        Dec md(m, YEPTRIS_MSGPACK_STRICT);
        ASSERT_EQ(md.st, YEPTRIS_OK) << v.minimal;
        EXPECT_EQ(enc_hex((YeptrisDocument)md.doc, YEPTRIS_MSGPACK_CANONICAL), v.minimal);
    }
    // Malformed ext:-1 payloads stay opaque in both modes and round-trip
    // byte-for-byte under STRICT (the DOM contract; the fuzz corpus's
    // 2-byte timestamp_ext.msgpack is one of them).
    const char* opaque[] = {
        "d5ff0102",                             // 2-byte payload
        "c700ff",                               // empty payload
        "d8ff0102030405060708090a0b0c0d0e0f10", // 16-byte payload (fixext 16)
        "d7ffee6b280000000000",                 // ts64 nanos 1000000000
        "c70cff3b9aca000000000000000000",       // ts96 nanos 1000000000
    };
    for (const char* h : opaque) {
        std::vector<uint8_t> b = hx(h);
        Dec d(b, YEPTRIS_MSGPACK_STRICT);
        ASSERT_EQ(d.st, YEPTRIS_OK) << h;
        EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL), h);
    }
    // minimal forms pass STRICT unchanged
    const char* minimal_items[] = {
        "d6ff00000000",
        "d7ff0000000400000000",           // ts64 (0, 1): 32-bit cannot hold nanos
        "d7ff0000000400000001",           // ts64 (1, 1)
        "c70cff00000000ffffffffffffffff", // ts96 (-1, 0)
        "c70cff000000000000000400000000", // ts96 (2^34, 0)
    };
    for (const char* h : minimal_items) {
        std::vector<uint8_t> b = hx(h);
        Dec d(b, YEPTRIS_MSGPACK_STRICT);
        ASSERT_EQ(d.st, YEPTRIS_OK) << h;
        EXPECT_EQ(enc_hex((YeptrisDocument)d.doc, YEPTRIS_MSGPACK_CANONICAL), h);
    }
}
} // namespace
