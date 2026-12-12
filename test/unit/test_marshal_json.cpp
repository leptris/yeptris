/* test_marshal_json.cpp — the marshal READER's C-side test gate
 * (#322): Ruby Marshal.dump bytes IN, JSON text OUT.
 *
 * The fixtures are hex-locked Ruby 3.4 dumps. The registration law
 * they pin (derived empirically, see the mj_value comment in
 * marshal/to_json.c): '[', '{', '"', 'f', 'l' and anything 'I'-wrapped
 * register once per construct in 0-based stream order — the root
 * included, wrappers transparent — and every '@' indexes that
 * sequence. The linked-fixture group exists because a random-tree
 * corpus never produces repeated keys: the users-style rows (every
 * field key an '@' link after the first row) are what caught the
 * registration shifts. */

#include <gtest/gtest.h>
#include <string.h>

#include <yeptris/marshal.h>

namespace {

void expect_marshal_json(const char* hex, const char* want) {
    std::string bytes;
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
        unsigned b;
        sscanf(hex + i, "%2x", &b);
        bytes.push_back((char)b);
    }
    char* out = nullptr;
    size_t olen = 0;
    YeptrisStatus st = yeptris_json_from_marshal(bytes.data(), bytes.size(), 1, &out, &olen);
    ASSERT_EQ(st, YEPTRIS_OK) << "hex=" << hex;
    ASSERT_NE(out, nullptr);
    std::string got(out, olen);
    yeptris_marshal_free(out);
    EXPECT_EQ(got, want) << "hex=" << hex;
}

void expect_unsupported(const char* hex) {
    std::string bytes;
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
        unsigned b;
        sscanf(hex + i, "%2x", &b);
        bytes.push_back((char)b);
    }
    char* out = nullptr;
    size_t olen = 0;
    YeptrisStatus st = yeptris_json_from_marshal(bytes.data(), bytes.size(), 1, &out, &olen);
    EXPECT_EQ(st, YEPTRIS_ERROR_UNSUPPORTED) << "hex=" << hex;
    EXPECT_EQ(out, nullptr);
}

TEST(MarshalJson, ScalarsAndCollections) {
    // Marshal.dump({})
    expect_marshal_json("04087b00", "{}");
    // Marshal.dump([1, "two", 3.5, nil, true])
    expect_marshal_json("04085b0a690649220874776f063a0645546608332e353054",
                        "[1,\"two\",3.5,null,true]");
}

TEST(MarshalJson, SharedStringLink) {
    // ["dup", "dup"]: the second occurrence is '@'-linked to the first
    expect_marshal_json("04085b07492208647570063a064554492208647570063b0054", "[\"dup\",\"dup\"]");
}

TEST(MarshalJson, IvarNameSymlink) {
    // {"a"=>1,"b"=>2}: the second key's :E ivar name rides ';' 00
    expect_marshal_json("04087b0749220661063a064554690649220662063b00546907", "{\"a\":1,\"b\":2}");
}

TEST(MarshalJson, BignumSlotShiftsLaterLinks) {
    // {"b"=>2**40,"arr"=>["x","x"]}: the bignum holds a registry slot
    // even though no link ever targets one — without it the "x" link
    // lands one early and emits garbage
    expect_marshal_json("04087b0749220662063a0645546c2b08000000000001492208617272063b0054"
                        "5b0749220678063b005449220678063b0054",
                        "{\"b\":1099511627776,\"arr\":[\"x\",\"x\"]}");
}

TEST(MarshalJson, SharedHashKeysAcrossRows) {
    // [{"k"=>1},{"k"=>2}]: user2's "k" key is an '@' link to user1's
    expect_marshal_json("04085b077b064922066b063a06455469067b0640076907", "[{\"k\":1},{\"k\":2}]");
}

TEST(MarshalJson, UsersRowsAllLinksAfterFirst) {
    // three users: every field key and repeated value after row 1 is
    // an '@' link — the shape that exposed the registration shifts
    expect_marshal_json("04085b087b0b4922076964063a06455469064922096e616d65063b005449220b"
                        "557365722031063b005449220b616374697665063b00544649220a73636f7265"
                        "063b00546608312e3549220974616773063b00545b0849220661063b00544922"
                        "0662063b005449220663063b00544922096d657461063b00547b0649220964656"
                        "570063b00547b0649220678063b005469067b0b40076907400849220b5573657"
                        "22032063b0054400a54400b660633400d5b0849220661063b005449220662063"
                        "b005449220663063b005440127b0640147b06401669077b0b400769084008492"
                        "20b557365722033063b0054400a46400b6608342e35400d5b0849220661063b0"
                        "05449220662063b005449220663063b005440127b0640147b0640166908",
                        "[{\"id\":1,\"name\":\"User 1\",\"active\":false,\"score\":1.5,"
                        "\"tags\":[\"a\",\"b\",\"c\"],\"meta\":{\"deep\":{\"x\":1}}},"
                        "{\"id\":2,\"name\":\"User 2\",\"active\":true,\"score\":3.0,"
                        "\"tags\":[\"a\",\"b\",\"c\"],\"meta\":{\"deep\":{\"x\":2}}},"
                        "{\"id\":3,\"name\":\"User 3\",\"active\":false,\"score\":4.5,"
                        "\"tags\":[\"a\",\"b\",\"c\"],\"meta\":{\"deep\":{\"x\":3}}}]");
}

TEST(MarshalJson, UnsupportedPaths) {
    // self-referential array (a = []; a << a)
    expect_unsupported("04085b064000");
    // 2**100: a bignum beyond i64
    expect_unsupported("04086c2b0c0000000000000000000000001000");
    // not a marshal stream
    expect_unsupported("0000");
}

TEST(MarshalJson, WLong128RejectsAndLegalNegativeSizeFormsSurvive) {
    // b == 128 is the w_long byte Ruby's encoder never emits — the
    // reader fell through to the negative size form with
    // bytes = 256 - 128 = 128 and shifted (int64_t)d << 64 at i == 8:
    // UB, UBSan-flagged on the nightly (crash-5f642450, MS 3
    // ChangeBit-ChangeBinInt-ChangeBit). The reader walks hostile
    // bytes, so the unreachable-for-Ruby lead must reject instead.
    expect_unsupported("0408228000f11068656c6c6f20776f726c64"); // the retained unit
    expect_unsupported("04082280");                             // the lead alone, stream ends
    // the LEGAL negative size forms still decode: b = 255 carries one
    // payload byte (Marshal.dump(-256)), b = 251 five
    // (Marshal.dump(-17179869185) = 0xfbffffffff - 2**40) — the shift
    // loop's real ceiling is bytes = 5, never past 32
    expect_marshal_json("040869ff00", "-256");
    expect_marshal_json("040869fbfffffffffb", "-17179869185");
}

TEST(MarshalJson, BignumStaysInTheInt64Range) {
    // r432 (issue #1863): the four-limb magnitude was OR-ed into an
    // int64_t and printed as is -- 2**63 came out as -2**63, 2**63 + 1
    // as INT64_MIN + 1, -(2**63) - 1 as INT64_MAX, 2**64 - 1 as -1 --
    // and the '-' arm negated INT64_MIN (UB, UBSan-flagged on the
    // nightly). The bar is the signed range itself (the CBOR twin's
    // shape): past it UNSUPPORTED, the binding's fallback contract.
    // Ruby 3.4 Marshal.dump bytes; Ruby emits 'l' only from 2**62 up.
    // the i64 edges: INT64_MAX, INT64_MIN + 1, INT64_MIN by name
    expect_marshal_json("04086c2b09ffffffffffffff7f", "9223372036854775807");
    expect_marshal_json("04086c2d09ffffffffffffff7f", "-9223372036854775807");
    expect_marshal_json("04086c2d090000000000000080", "-9223372036854775808");
    // one past each edge and the limb ceiling: the wrapped seats
    expect_unsupported("04086c2b090000000000000080"); // 2**63
    expect_unsupported("04086c2b090100000000000080"); // 2**63 + 1
    expect_unsupported("04086c2d090100000000000080"); // -(2**63) - 1
    expect_unsupported("04086c2b09ffffffffffffffff"); // 2**64 - 1
    expect_unsupported("04086c2d09ffffffffffffffff"); // -(2**64) + 1
    // five limbs: past 64 bits, unchanged
    expect_unsupported("04086c2b0a00000000000000000100"); // 2**64
    expect_unsupported("04086c2d0a00000000000000000100"); // -(2**64)
}

TEST(MarshalJson, BignumShortLimbsDecodeInBothSigns) {
    // Ruby never emits a one- to three-limb bignum, so those wires are
    // hostile-bytes-only: each must still decode its magnitude (the
    // unsigned accumulation's floor, limb by limb) and the first
    // four-limb magnitudes keep their value across the new range gate
    expect_marshal_json("04086c2b06ffff", "65535");
    expect_marshal_json("04086c2d06ffff", "-65535");
    expect_marshal_json("04086c2b0700010000", "256");
    expect_marshal_json("04086c2d0700010000", "-256");
    expect_marshal_json("04086c2b08000000010000", "16777216");
    expect_marshal_json("04086c2d08000000010000", "-16777216");
    expect_marshal_json("04086c2b08ffffffffffff", "281474976710655");
    expect_marshal_json("04086c2d08ffffffffffff", "-281474976710655");
    expect_marshal_json("04086c2b090000000000000100", "281474976710656");
    expect_marshal_json("04086c2d090000000000000100", "-281474976710656");
    // Ruby's first bignum (2**62), both signs
    expect_marshal_json("04086c2b090000000000000040", "4611686018427387904");
    expect_marshal_json("04086c2d090000000000000040", "-4611686018427387904");
    // a zero magnitude under either sign prints 0 (the CBOR twin's rule)
    expect_marshal_json("04086c2b060000", "0");
    expect_marshal_json("04086c2d060000", "0");
}

TEST(MarshalJson, NestingRejectsBeyondTheDepthBudget) {
    // hostile bytes nest '[' without bound; the reader walks bytes, not
    // Ruby's heap, so nesting shares the parser's max_depth=1000 law.
    // legal bytes: header + N x (5b 06 = '[' with 1 element) + innermost
    // empty array (5b 00)
    auto nest = [](int depth) {
        std::string s;
        s.push_back('\x04');
        s.push_back('\x08');
        for (int i = 0; i < depth - 1; i++) {
            s.push_back('\x5b');
            s.push_back('\x06');
        }
        s.push_back('\x5b');
        s.push_back('\x00');
        return s;
    };
    for (int d : {1, 999, 1000}) {
        char* out = nullptr;
        size_t olen = 0;
        std::string m = nest(d);
        YeptrisStatus st = yeptris_json_from_marshal(m.data(), m.size(), 1, &out, &olen);
        EXPECT_EQ(st, YEPTRIS_OK) << "depth=" << d;
        EXPECT_NE(out, nullptr);
        yeptris_marshal_free(out);
    }
    for (int d : {1001, 100000}) {
        char* out = nullptr;
        size_t olen = 0;
        std::string m = nest(d);
        YeptrisStatus st = yeptris_json_from_marshal(m.data(), m.size(), 1, &out, &olen);
        EXPECT_EQ(st, YEPTRIS_ERROR_UNSUPPORTED) << "depth=" << d;
        EXPECT_EQ(out, nullptr);
    }
}

} // namespace

TEST(MarshalJson, FloatStrtodOverflowRejectsLikeTheLiteralSpellings) {
    /* the strcmp gate rejects the literal inf/nan spellings, but a
     * strtod OVERFLOW ("1e999") manufactured the same non-finite from
     * text that never spelled it — and yep_d2s_json rode it into the
     * output. Both marshal readers reject non-finite now. 'f' + 05 +
     * "1e999" (the CBOR twin's pin rides CborMarshal). */
    expect_unsupported("660a3165393939");
    /* a finite scientific form still loads (sanity, "1.5e2" -> 150) */
    std::string m = "\x04\x08" + std::string("\x66\x0a\x31\x2e\x35\x65\x32", 7);
    char* out = nullptr;
    size_t olen = 0;
    YeptrisStatus st = yeptris_json_from_marshal(m.data(), m.size(), 1, &out, &olen);
    ASSERT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(std::string(out, olen), "150.0");
    yeptris_marshal_free(out);
}
