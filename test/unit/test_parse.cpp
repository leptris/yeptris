/* test_parse.cpp — end-to-end parse smoke tests (TODO.impl/07/09/11).
 * Representative documents → public API queries; errors → status + line.
 */

#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifndef _WIN32
#include <dirent.h>
#endif

#include <yeptris.h>
#include <yeptris/marshal.h>

#include "common/chartype.h"
#include "common/simd_text.h"
#include "doc.h"
#include "dom/ytape.h"
#include "parse/engine.h"
#include "scan/scan.h"
#include "tape_in.h"
#include <yeptris/json.h>

namespace {

std::string val(YeptrisNode n) {
    size_t len = 0;
    const char* p = yeptris_node_value(n, &len);
    return p ? std::string(p, len) : std::string();
}

/* First value for a mapping key (shortcut). */
std::string map_str(YeptrisNode map, const char* key) {
    YeptrisNode v = yeptris_node_map_get(map, key, strlen(key));
    return val(v);
}

} // namespace

TEST(Parse, FlowPropsAtEofExactBuffer) {
    /* the nightly fuzz_parse crasher (2026-10-08): flow properties
     * consumed to EOF, then the node read ran one byte past the
     * input. Pinned with an EXACT-SIZE heap buffer (no NUL slack) so
     * the ASAN build sees any regression of the bound. */
    const char bytes[8] = {'[', '!', '<', '<', '\r', '\n', '!', ']'};
    char* y = (char*)malloc(sizeof bytes);
    ASSERT_NE(y, nullptr);
    memcpy(y, bytes, sizeof bytes);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, sizeof bytes, &st);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    free(y);
}

TEST(Parse, RunnerRejectsIndicatorFirstPlain) {
    /* the nightly fuzz_roundtrip trap (2026-10-08), "u: }": the fused
     * block runner accepted plain scalars opening with a reserved
     * indicator (c-indicator set) while the engine chain, the emitter,
     * Psych and PyYAML all reject. Every form must fail cleanly. */
    const char* bad[] = {"u: }", "u: ]", "u: ,", "u: @x", "u: `x", "u: %x", "k: }", "}: v", "- }"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_NE(st, YEPTRIS_OK) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, FlowQuoteEscapeAtEofExactBuffer) {
    /* the nightly fuzz_parse crasher (2026-10-08): a flow double-quoted
     * scalar whose final input byte is a lone backslash drove the AVX2
     * quote-scan tail past the buffer end. Exact-size heap buffer (no
     * NUL slack) so ASAN builds see any regression of the bound; the
     * parse must reject cleanly. */
    static const unsigned char bytes[] = {
        0x5b, 0x22, 0x5c, 0x75, 0x30, 0x79, 0x3a, 0x20, 0x2d, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c,
        0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x30, 0x36, 0x30, 0x68, 0x68, 0x68, 0x36, 0x30,
        0x68, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x68, 0x68,
        0x68, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x2c, 0x20, 0x68, 0x68,
        0x68, 0x68, 0x68, 0x30, 0x31, 0x62, 0x0a, 0x32, 0x60, 0x5c};
    char* y = (char*)malloc(sizeof bytes);
    ASSERT_NE(y, nullptr);
    memcpy(y, bytes, sizeof bytes);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, sizeof bytes, &st);
    EXPECT_EQ(doc, nullptr);
    EXPECT_NE(st, YEPTRIS_OK);
    free(y);
}

TEST(Parse, AnchorNeedsName) {
    /* the nightly fuzz_roundtrip trap (2026-10-08), input "&": an
     * anchor with an EMPTY name was accepted (root, value, flow), the
     * serializer emitted an empty document, and its re-parse returned
     * NULL — parseable-implies-marshalable broken. libyaml/Psych
     * reject all of these ("did not find expected alphabetic or
     * numeric character"); a bare '!' tag stays legal. */
    const char* bad[] = {"&", "&\n", "& x", "k: & v", "- & x", "k: &\n", "[&]", "[& ]", "{a: &}"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_NE(st, YEPTRIS_OK) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    /* the legal forms still round-trip: serialize then re-parse */
    const char* ok[] = {"!", "&a", "k: &a v", "[&a]", "a: &b c"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        EXPECT_NE(doc2, nullptr) << y << " -> " << s1;
        if (doc2 != NULL) {
            size_t l2 = 0;
            char* s2 = yeptris_serialize(doc2, &l2);
            EXPECT_TRUE(s2 == NULL || (l1 == l2 && memcmp(s1, s2, l1) == 0)) << y;
            free(s2);
            yeptris_document_free(doc2);
        }
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, VerbatimTagClosesSameLine) {
    /* the nightly fuzz_roundtrip byte-instability trap (2026-10-08),
     * input "!<": an unterminated/empty/spaced verbatim tag was
     * accepted, then serialize/re-parse grew a blank line per round.
     * libyaml requires the '>' to close on the same line with no
     * interior space and non-empty content. */
    const char* bad[] = {"!<", "!<\n", "!<>", "!<a", "k: !<", "!<a b>", "[!<]"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_NE(st, YEPTRIS_OK) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"!<a>", "!<a> v", "!", "!foo v", "!!str v", "a: !!int 1"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, FlowNullStyleRoundTrips) {
    /* the nightly fuzz_roundtrip byte-instability trap (2026-10-08),
     * input "? - :": a synthesized flow null carried style ANY, so the
     * emitter chose double-quotes and each serialize/re-parse round
     * drifted ("{"k": }" -> "{"k": ""}"). Synthesized nulls are PLAIN:
     * Psych resolves every one of these to nil. */
    const char* ins[] = {"{\"k\": }", "{\"k\":}", "{\"k\": , \"j\": v}",
                         "? - :",     "[a, ]",    "{a: , b: 1}"};
    for (const char* y : ins) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, Utf16RoundTripThroughContinuationByte) {
    /* the nightly fuzz_roundtrip re-parse trap (2026-10-08): a
     * UTF-16LE document decoding to U+315B (E3 85 9B). The NEL fix's
     * lone-0x85 escape fired on the CONTINUATION byte, corrupting the
     * sequence into E3 + the TEXT "\\x85" + 9B — un-re-parseable.
     * NEL is the C2 85 PAIR only; a lone 0x85 byte is a continuation
     * byte that must ride untouched. */
    static const unsigned char bytes[] = {0xff, 0xfe, 0x6f, 0x59, 0x26, 0x2b, 0x5b, 0x31};
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse((const char*)bytes, sizeof bytes, &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    EXPECT_EQ(l1, 10u) << "plain UTF-8, no quoting";
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0);
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, BomCharEscapesAsUFEFF) {
    /* the nightly fuzz_roundtrip re-parse trap (2026-10-08, run
     * 37833916837): a UTF-32LE document whose content decodes to a
     * lone U+FEFF. Emitted raw, those three bytes ARE the UTF-8 BOM —
     * the re-parse strips them and the document vanishes. Psych
     * escapes U+FEFF everywhere: "\\uFEFF". */
    static const unsigned char bytes[] = {0xff, 0xfe, 0x00, 0x00, 0xff, 0xfe, 0x00, 0x00};
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse((const char*)bytes, sizeof bytes, &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    static const char want[] = "\"\\uFEFF\"\n";
    EXPECT_EQ(l1, sizeof want - 1);
    if (l1 == sizeof want - 1) {
        EXPECT_EQ(0, memcmp(s1, want, l1));
    }
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0);
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, PropsChainRecursionCapped) {
    /* the nightly fuzz_parse STACK OVERFLOW (2026-10-08, run
     * 37839718900): the e_node <-> e_parse_value props/value-line
     * chain opens NO container frame, so e->depth never grew and the
     * C recursion ran unbounded (props-only lines at document root).
     * A recursion counter capped at max_depth now rejects with
     * YEPTRIS_ERROR_DEPTH — the depth-guard law: error, never crash. */
    static const char rep[] = "!t\n";
    size_t n = strlen(rep) * 20000;
    char* y = (char*)malloc(n);
    ASSERT_NE(y, nullptr);
    for (size_t i = 0; i < 20000; i++) {
        memcpy(y + i * strlen(rep), rep, strlen(rep));
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, n, &st);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
    free(y);
    /* an ANCHORED props chain cannot reach the cap: the second line's
     * anchor displaces the pend anchor (same-line-wins), which leaves
     * the displaced anchor defined but unemitted — a later alias would
     * dangle (the nightly's run 38271222289). libyaml rejects every
     * nesting variant ("did not find expected <document start>"); a
     * TAG-only continuation ("&a\n!!str v") stays legal. */
    static const char rep2[] = "&a\n";
    size_t n2 = strlen(rep2) * 20000;
    char* y2 = (char*)malloc(n2);
    ASSERT_NE(y2, nullptr);
    for (size_t i = 0; i < 20000; i++) {
        memcpy(y2 + i * strlen(rep2), rep2, strlen(rep2));
    }
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc3 = yeptris_parse(y2, n2, &st2);
    EXPECT_EQ(doc3, nullptr);
    EXPECT_EQ(st2, YEPTRIS_ERROR_PARSE);
    free(y2);
    /* ordinary nesting still parses: the cap rides the same 1000 */
    static const char nested[] = "a:\n";
    size_t m = strlen(nested) * 50;
    char* z = (char*)malloc(m + 2);
    ASSERT_NE(z, nullptr);
    for (size_t i = 0; i < 50; i++) {
        memcpy(z + i * strlen(nested), nested, strlen(nested));
    }
    z[m] = ' ';
    z[m + 1] = '1';
    YeptrisStatus st3 = YEPTRIS_OK;
    YeptrisDocument doc4 = yeptris_parse(z, m + 2, &st3);
    EXPECT_NE(doc4, nullptr);
    if (doc4 != NULL) {
        yeptris_document_free(doc4);
    }
    free(z);
}

TEST(Parse, TagPercentEscapeRoundTrips) {
    /* the nightly fuzz_roundtrip byte-instability trap (2026-10-09,
     * run 37855784068, input "%.\n!%0a"): the parse side decodes tag
     * URI escapes per the spec (libyaml does too) — "!%0a" becomes a
     * tag containing a raw newline. The emitter must RE-ENCODE unsafe
     * tag bytes as %XX; raw they corrupt the document each round. */
    const char* ins[] = {"!%0a", "a: !%0a", "!%41", "%YAML 1.1\n--- !%0a"};
    for (const char* y : ins) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, TagSuffixRejectsNonUriFollower) {
    /* libyaml scans tag suffixes over its URI set only; bytes like
     * '>' leave the suffix and surface as the tag follower, which
     * must be rejected ("did not find expected whitespace or line
     * break while scanning a tag"). The nightly fuzz_roundtrip trap
     * (2026-10-10, run 38057695714, input "!>\r?\r\r:\r") parsed
     * "!>" as a tag whose serialization could never re-parse. */
    const char* bad[] = {"!>\r?\r\r:\r", "!>x y", "!\"x y", "!|x y", "!`x y", "!\\x y"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    /* @ and ~ and % are URI bytes: these stay legal */
    const char* good[] = {"!@x y", "!~x y", "!%41 y"};
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, RootTagAnchorSerializeSeparator) {
    /* a root block collection with both tag and anchor carried its
     * props as "!<...>&a4" — no separator; libyaml requires blank or
     * line break after a tag, so the output could not re-parse (the
     * 9KAX emit-diff family). The writer must put a space between
     * them. */
    const char* y = "&a4 !!map\n&a5 !!str key5: value4\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    int sep_found = 0;
    for (size_t i = 0; i + 9 <= l1; i++) {
        if (memcmp(s1 + i, "!!map &a4", 9) == 0) {
            sep_found = 1;
            break;
        }
    }
    EXPECT_TRUE(sep_found) << s1;
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0);
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, PendPropsDoNotLeakOntoTheFirstKey) {
    /* the nightly fuzz_roundtrip byte-instability trap (2026-10-10,
     * run 38092896626, input "!\r!\r?\r\r:\r"): a props-only line
     * above a mapping attaches its tag/anchor to the MAPPING
     * (Psych: "!t\n\"a\": v" -> map tagged, key clean), but the
     * quoted- and flow-key promotions emitted the key carrying the
     * merged props — re-parse produced a tagged first key and the
     * serialization never re-stabilized. Same-line props stay on the
     * key (Psych: "!t \"a\": v" -> key tagged). */
    const char* stable[] = {"!\r!\r?\r?\r:\r\r:\r", "!<t>\n\"a\": v\n", "!<t> \"a\": v\n",
                            "!<t>\n[a]: v\n",       "!<t> [a]: v\n",    "&p\n!<t>\n\"a\": v\n"};
    for (const char* y : stable) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y << "\n"
                                                                       << s1 << "\nvs\n"
                                                                       << (s2 ? s2 : "");
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, TagUriEscapesNeedTwoHexDigits) {
    /* the nightly fuzz_roundtrip re-parse trap (2026-10-10, run
     * 38095309044, input "!e%2%21bz"): the URI decoder passed a stray
     * '%' through raw (decoding only the well-formed escape), so the
     * stored tag re-encoded to a form that parsed differently.
     * libyaml rejects the whole family at the tag scan ("did not
     * find URI escaped octet"). */
    const char* bad[] = {"!e%2%21bz\n", "!e%2\n", "!e%\n", "!e%zz v\n", "!<%2>x> v\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* good[] = {"!e%21bz v\n", "!e%0a\n"};
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, LoneCrAfterLiteralIsABreakNotCrlf) {
    /* the nightly fuzz_roundtrip marshal trap (2026-10-11, run
     * 38096448601, input "2: |\n  h!\ro"): the runner's literal-block
     * line advance treated ANY '\r' as CRLF and skipped 2 bytes, so a
     * lone CR swallowed the next content byte as a phantom line break
     * -- the trailing key-less line vanished instead of rejecting
     * ("could not find expected ':'", the Psych verdict). */
    const char* bad[] = {"2: |\n  h!\ro", "a: |\n  x\rb", "k:\n  v\rw"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    /* real CRLF and plain LF literals keep working */
    const char* good[] = {"2: |\n  h!\r\n", "2: |\n  h!\n"};
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, FlowScalarsQuoteTheFlowIndicators) {
    /* the nightly fuzz_roundtrip re-parse trap (2026-10-11, run
     * 38097567398, "?  :\t555555ta]"): the explicit-key nesting emits
     * the inner map in flow style, and the style chooser's plain
     * predicate is block-context law — ']' rides plain INSIDE "{}"
     * where it is a flow terminator and the emitted form re-parses as
     * a stray close. Flow-context scalars now take the quoted routes
     * whenever they carry ',', '[', ']', '{' or '}'. */
    const char* y = "?  :\t555555ta]\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    /* the indicator must not ride plain inside the flow form */
    int raw_close = 0;
    for (size_t i = 0; i + 4 <= l1; i++) {
        if (memcmp(s1 + i, "ta]}", 4) == 0) {
            raw_close = 1;
            break;
        }
    }
    EXPECT_FALSE(raw_close) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, ShorthandSuffixEscapesItsLeadingBang) {
    /* the nightly fuzz_roundtrip byte-instability trap (2026-10-11,
     * run 38099113018, "!!%21bz\n!%21bz\n"): a local tag whose URI
     * is "!!bz" re-emitted verbatim re-parses as the SECONDARY handle
     * ("tag:yaml.org,2002:bz") — the tag changes meaning every
     * round. The shorthand emitter escapes a suffix-leading '!' as
     * %21, mirroring the escape grammar the parse side decodes. */
    const char* ins[] = {"!%21bz\n", "!!%21bz\n!%21bz\n", "!foo\n", "!(4%21bz\n", "!a%21bz\n"};
    for (const char* y : ins) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, FlatRunValueHonorsPlainFirst) {
    /* the nightly fuzz_roundtrip marshal trap (2026-10-11, run
     * 38101390216, "k1: --a &p{\n0: ]"): the flat-run specialist's
     * value arm bailed on indicators but skipped the plain-first law
     * — a ']' first byte rode as a plain value and parseable input
     * failed to marshal. The engine rejects the family; now the
     * flat-run bails to it (#489's law, fifth site). */
    const char* bad[] = {"k1: --a &p{\n0: ]\n", "k: ]\n", "k: }\n", "k: ,x\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, TagDirectiveAllowsOnlyCommentAfterPrefix) {
    /* the nightly fuzz_roundtrip re-parse trap (2026-10-11, run
     * 38102517540, "%TAG !m! !mymy 3\t..."): the %TAG prefix scan ran
     * to end-of-line, so trailing content rode the prefix and the
     * resolved tag could never re-parse. libyaml allows only blanks
     * and an optional comment after the prefix ("did not find
     * expected comment or line break"). */
    const char* bad[] = {"%TAG !m! !mymy 3\n", "%TAG !m! !mymy 3\t\t,-tye\n!m!lie@n\n",
                         "%TAG !m! !mymy !x\n--- v\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* good[] = {"%TAG !m! !mymy\n!m!lie@n\n", "%TAG !m! !mymy # c\n!m!x\n"};
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, TagDirectiveHandleAndPrefixValidated) {
    /* catch 154 (the nightly's run 39497331520, crash-9052f1ea): the
     * TAG handle was taken verbatim — "!'" registered, so the whole
     * parse accepted a directive libyaml rejects — and a '#' glued to
     * the prefix was read as a comment, splitting the whole/chunked
     * verdicts. libyaml: the handle is "!", "!!", or "!word!" (word =
     * alnum/-), a prefix is required, and a comment needs a preceding
     * blank. */
    const char* bad[] = {"%TAG !' 2\n---\n", "%TAG !m 2\n---\n",    "%TAG !m!-y! !x\n---\n",
                         "%TAG !m!\n---\n",  "%TAG !m! -#x\n---\n", "%TAG !m! -# x\n---\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* good[] = {"%TAG ! 2\n---\n", "%TAG !! !x\n---\n", "%TAG !m! -\n---\n",
                          "%TAG !m! - # c\n---\n"};
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, AnchorNamesRideBlockAndRefuseFlow) {
    /* the anchor-name law, scoped by the suite: names keep the full
     * suite charset at PARSE (W5VH wants "&:@*!$\"<foo>:" to parse;
     * colons ride — 2SXE; unicode — 8XYN) and ride raw fine in BLOCK
     * emission (byte-stable round-trips). But anchors have no quoting
     * syntax, and in FLOW context an indicator byte can never re-parse
     * (the nightly's "&\"", bang, and question veins) — such documents
     * have no safe spelling and serialize REFUSES them (NULL) rather
     * than emitting a form that corrupts. */
    const char* block_ok[] = {"a: &:@*!$\"<foo>: scalar a\nb: *:@*!$\"<foo>:\n", "&a*b v\n",
                              "&a!b v\n", "&?2 v\n", "&a: key: &a value\nfoo:\n  *a:\n"};
    for (const char* y : block_ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
    /* flow-context: an anchor name cannot start with a quote there —
     * the flow prop scan ends empty and the empty-name law rejects
     * (Psych agrees); names that DO parse in flow but carry unsafe
     * bytes get the serialize refusal below */
    const char* flow_rejects[] = {"[\"&\"\n?:\n? \n:\nu20\"]\n", "[&a\"b c]\n"};
    for (const char* y : flow_rejects) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* flow_refused[] = {"[&a*b c]\n", "{k: &x!y: v}\n"};
    for (const char* y : flow_refused) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        EXPECT_EQ(s1, nullptr) << y;
        if (s1 != NULL) {
            free(s1);
        }
        yeptris_document_free(doc);
    }
}

TEST(Parse, IndentedSeqOwnsItsColumn) {
    /* the nightly's run 38117287882 ("amer:\n  - j\n  n:\n  - Bksl,} --
     * }"): a block seq INDENTED past its parent map's key column owns
     * that column — a non-dash line there can neither join nor close
     * it (libyaml: "did not find expected '-' indicator"). The runner
     * popped the seq and SILENTLY DROPPED the remaining lines while
     * the engine rejected. Only the INDENTLESS seq — parent map keys
     * at the same column — closes on a key line there. */
    const char* bad[] = {"amer:\n  - j\n  n:\n  - Bksl,} -- }", "k:\n  - j\n  n: v\n",
                         "k:\n  - j\n  n:\n  - x\n", "k:\n  - j\n  n:\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        int ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                                 &out, &olen);
        EXPECT_NE(ms, 0) << y;
        free(out);
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"k:\n  - j\nx: v\n", /* dedent to parent col */
                        "k:\n- j\nn: v\n",   /* indentless seq */
                        "k:\n  - j\n  - n\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, ChainedPendingFamilyRidesTheFusedWalk) {
    /* The 95b4dc3 bail ("chained same-column pendings keep the tree")
     * dropped the ENTIRE fused route on every chained pending — the
     * deep-nesting shape (the bench's gen_deep ladder is a chained
     * pending per level) fell from ~1066 to ~480 MB/s DOM. The
     * genuinely-unsafe sub-case was only the SAME-COLUMN resolution:
     * the OPEN'd container then swallows the sibling key as its first
     * pair's value (the null pair was missing). Deeper chains nest
     * correctly; anchored pendings keep the bail (yt_f_open drops the
     * anchor name). This test pins BOTH the route (the ledger's law:
     * output parity cannot see a route-identity break — the runner
     * must OWN these) and the tree parity against the engine route. */
    const char* rides[] = {
        /* the deep-nesting bench ladder's cell */
        "  l0:\n    l1:\n      l2:\n        leaf: w\n",
        "a:\n  b:\n    c:\n      d: v\n",
        /* the original bug shape and its family */
        "a:\na:\n  b: c\nh: v\n",
        "a:\na:\nb: v\n",
        "a:\na:\na:\nb: v\n",
        "x:\n  k:\n  j:\n    v: 1\n",
        "a:\n  b:\n  c:\n  d: v\n  e: w\n",
        "a:\nb:\na: v\n",
        " k:\n j:\n k: v\n",
    };
    for (const char* y : rides) {
        /* route: the fused runner must own the whole document */
        yep_ytape t;
        ASSERT_EQ(ytap_init(&t, y, strlen(y), 0), 0) << y;
        int owned = ytap_fused_run(&t, NULL);
        ytap_free(&t);
        ASSERT_EQ(owned, 0) << y;
        /* tree parity: the lazy (fused-owned) route vs the engine */
        YeptrisStatus se = YEPTRIS_OK, sl = YEPTRIS_OK;
        YeptrisDocument e = yeptris_parse_eager_ex(y, strlen(y), NULL, &se);
        YeptrisDocument l = yeptris_parse_ytape_ex(y, strlen(y), NULL, &sl);
        ASSERT_NE(e, nullptr) << y;
        ASSERT_NE(l, nullptr) << y;
        YeptrisNode re = yeptris_document_root(e, 0), rl = yeptris_document_root(l, 0);
        ASSERT_EQ(yeptris_node_kind(re), yeptris_node_kind(rl)) << y;
        if (yeptris_node_kind(re) == YEPTRIS_NODE_MAPPING) {
            ASSERT_EQ(yeptris_node_map_count(re), yeptris_node_map_count(rl)) << y;
        }
        /* the bug shape's exact tree: {a: null, a: {b: c}, h: v} */
        if (strcmp(y, "a:\na:\n  b: c\nh: v\n") == 0) {
            ASSERT_EQ(yeptris_node_map_count(rl), 3u) << y;
            YeptrisNode k0 = NULL, v0 = NULL, k1 = NULL, v1 = NULL;
            ASSERT_EQ(yeptris_node_map_at(rl, 0, &k0, &v0), 0);
            ASSERT_EQ(yeptris_node_map_at(rl, 1, &k1, &v1), 0);
            EXPECT_EQ(val(k0), "a");
            ASSERT_NE(v0, nullptr);
            EXPECT_EQ(yeptris_node_kind(v0), YEPTRIS_NODE_SCALAR);
            EXPECT_EQ(val(v0), "") << "the first pending resolves to null";
            EXPECT_EQ(val(k1), "a");
            ASSERT_NE(v1, nullptr);
            EXPECT_EQ(yeptris_node_kind(v1), YEPTRIS_NODE_MAPPING);
            EXPECT_EQ(yeptris_node_map_count(v1), 1u);
        }
        yeptris_document_free(e);
        yeptris_document_free(l);
    }
    /* anchored pendings keep the engine (the anchor rides the event
     * path; the runner's OPEN/SCALAR forms would drop the name) */
    const char* anchored = "5:\n &5\n 5: e";
    yep_ytape t;
    ASSERT_EQ(ytap_init(&t, anchored, strlen(anchored), 0), 0);
    int owned = ytap_fused_run(&t, NULL);
    ytap_free(&t);
    EXPECT_NE(owned, 0) << anchored;
}

TEST(Parse, PendingSeqResolutionTracksContentColumn) {
    /* the nightly's run 38118641722 ("ue:\n  - one\n woc:\n  - one\n
     * wt o-  : thrt"): the pending-key->seq resolution never recorded
     * the opened map's content column, so the off-column guard could
     * not fire and a key line BETWEEN the seq's column and the
     * parent's fell through to a SILENTLY TRUNCATED document (lines
     * 3-5 dropped) while the engine rejected. Psych: "did not find
     * expected key". The anchored branch already tracked it. */
    const char* bad[] = {"ue:\n  - one\n woc:\n  - one\n wt o-  : thrt", "ue:\n  - one\n woc: v\n",
                         "a:\n  - x\n b: v\n", "ue:\n  - one\n woc:\n  - one",
                         "a:\n  b:\n    - x\n   c: v"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        int ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                                 &out, &olen);
        EXPECT_NE(ms, 0) << y;
        free(out);
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"k:\n- j\nn: v\n",   /* indentless sibling */
                        "k:\n  - j\nx: v\n", /* dedent to parent col */
                        "ue:\n  - one\nnext: v\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, BlockScalarHeaderTailIsBlankOrComment) {
    /* the nightly's run 38119775008 ("ext: | c* " in a multi-doc
     * literal family): the runner's bare-literal arm took the block and
     * SILENTLY DROPPED the trailing header bytes while the engine
     * rejected. libyaml's header law: the params (one indentation
     * digit, one chomp sign) ride the indicator DIRECTLY; after them
     * (or after a blank) only an optional comment may precede the
     * break — "did not find expected comment or line break". */
    const char* bad[] = {"k: | c* \n  d\n", "k: | x\n  d\n",  "k: | c\n  d\n",
                         "k: | 12\n  d\n",  "k: |12\n  d\n",  "k: | -\n  d\n",
                         "k: | 2\n  d\n",   "k: |\t-\n  d\n", "k: > 2\n  d\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        int ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                                 &out, &olen);
        EXPECT_NE(ms, 0) << y;
        free(out);
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"k: |\n  d\n",   "k: |-\n  d\n",  "k: |+\n  d\n",  "k: |2\n  d\n",
                        "k: |2-\n  d\n", "k: |+2\n  d\n", "k: |2+\n  d\n", "k: | # c\n  d\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, AliasNodeIsComplete) {
    /* the nightly's run 38123150843 ("base: &base\n    n)ame: ...\n
     * <<: *base &bar\n ..."): an alias node is COMPLETE — it carries
     * no props and only a blank-then-comment may follow on the line.
     * libyaml errors ("did not find expected key" / "alphabetic or
     * numeric character" for a glued '#'); the DOM route absorbed the
     * stray props while the value drain rejected — the routes split. */
    const char* full = "base: &base\n    n)ame: Everyone has same o\n    <<: *base &bar\n    <<: "
                       "*base\n    age: 20\n";
    const char* bad[] = {full, "a: &x\n  k: 1\nb:\n  <<: *x &y\n",
                         "a: &x\n  k: 1\nb:\n  <<: *x !str\n", "a: &x\n  k: 1\nb: *x *x\n",
                         "a: &x\n  k: 1\nb: *x#y\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        int ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                                 &out, &olen);
        EXPECT_NE(ms, 0) << y;
        free(out);
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"a: &x\n  k: 1\n? *x\n: v\n", "a: &x\n  k: 1\nb: [*x, 2]\n",
                        "a: &x\n  k: 1\nb: *x # c\n", "a: &x\n  k: 1\nb: *x\n",
                        "a: &x\n  k: 1\nb:\n  <<: *x\n  j: 2\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, AnchorNameFollowerLaw) {
    /* the nightly's run 38121449804 ("ow0: &f#o   \n  - :-0~on"): a
     * glued '#' is junk on the anchor name — libyaml errors ("did not
     * find expected alphabetic or numeric character"); the engine
     * accepted and MANGLED the node (anchor kept, bytes after '#'
     * dropped) while the runner kept a different shape. The name ends
     * at a blank, break, or flow indicator; '#' needs a separating
     * blank to be a comment. Suite charset cases (W5VH's
     * &:@*!$"<foo>:) still parse — the check is the BOUNDARY only. */
    const char* bad[] = {"ow0: &f#o   \n  - :-0~on\n", "a: &f#o x\n",
                         "a: &f#o\n  b: 1\n",          "- &f#o x\n",
                         "a:\n  - &f#o x\n",           "a: [&f#o x]\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        int ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                                 &out, &olen);
        EXPECT_NE(ms, 0) << y;
        free(out);
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"a: &f x\n", "a: &f-o x\n", "a: &f #o x\n",
                        "a: &:@*!\"<foo>: k\n" /* the W5VH charset */};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, PendingKeyOverSeqFrameRejects) {
    /* the nightly's run 38127584324 ("~foo:\n- 42\n bar:\n  - 45
     * e."): a pending "key:" line over a SEQ frame — the key cannot
     * join the sequence and the pending pushed UNDER the seq
     * materialized as an ITEM while the engine rejected (libyaml:
     * "mapping values are not allowed in this context"). The valued
     * arm already carried the kind check; the pending arm now does. */
    const char* bad[] = {"~foo:\n- 42\n bar:\n  - 45 e.", "k:\n- 42\n bar:\n  - 45 e.\n",
                         "k:\n- 42\n bar: v\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        int ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                                 &out, &olen);
        EXPECT_NE(ms, 0) << y;
        free(out);
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"k:\n- 42\nbar: v\n", "k:\n- 42\nnext:\n  - 45 e.\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, PendingSeqRootTracksRootContentColumn) {
    /* the nightly's run 38128905644 (" american:\n  - Boston...\n
     * national:\n 0.: ..."): the unanchored pending-key->seq
     * resolution set the OPENED map's content column (catch 41) but
     * never the ROOT's st[0] bookkeeping the anchored branch carries
     * — a dedent past the root map's column popped to a
     * content_col-0 st[0], the pair arm read "root pairs at column
     * 0", and the document SPLIT INTO PHANTOM DOCS ("---\nb\n---
     * \nv") while the engine rejected. The catch-39 law, seq-valued
     * variant. */
    const char* bad[] = {" a:\n  - x\nb: v\n", " a:\n  - x\nb: v\n c: w\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        int ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                                 &out, &olen);
        EXPECT_NE(ms, 0) << y;
        free(out);
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"a:\n  b: 1\nc: 2\n", "a:\n  - x\nc: 2\n", "k:\n  - j\nx: v\n",
                        "a: 1\n b: 2\n" /* rejects: a col-1 line under a col-0 root */};
    for (const char* y : ok) {
        /* the last entry is the ERROR side of the same law */
        if (strcmp(y, "a: 1\n b: 2\n") == 0) {
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
            EXPECT_EQ(doc, nullptr) << y;
            continue;
        }
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, CoreShorthandSuffixMustRescan) {
    /* the nightly's run 38132505901 (the verbatim tag
     * "!<tag:yaml.org,2002:sta:...intl.org,002:stt+1r>"): the core
     * namespace shorthand only holds when the suffix re-scans over
     * the parse side's tag charset — ours terminates on ',' (the
     * lenience vs libyaml's URI set) — so an interior ',' emitted
     * !!<suffix>, re-parsed truncated, and the round-trip died. The
     * verbatim !<...> wrap carries those. */
    const char* full = "!<tag:yaml.org,2002:sta:yaml.org,2002.org,2002:intl.org,002:stt+1r>";
    const char* ins[] = {full, "k: !<tag:yaml.org,2002:a,b> v\n"};
    for (const char* y : ins) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        /* the verbatim wrap appears, not the !! shorthand */
        int saw_verbatim = 0;
        for (size_t vi = 0; vi + 2 <= l1; vi++) {
            if (memcmp(s1 + vi, "!<", 2) == 0) {
                saw_verbatim = 1;
                break;
            }
        }
        EXPECT_TRUE(saw_verbatim) << y << " -> " << s1;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, PendingMapRootTracksRootContentColumn) {
    /* the nightly's run 38134498534 ("  e:\n   f: g\nh: i"): the
     * pending->MAP resolution lacked the root bookkeeping the seq arm
     * gained (catch 46) — a dedent past a map-valued root's column
     * popped to a content_col-0 root and the doc accepted the second
     * root the engine rejects. The catch-39 law's map-valued variant. */
    const char* bad[] = {"  e:\n   f: g\nh: i\n", " a:\n   f: g\nh: i\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        int ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                                 &out, &olen);
        EXPECT_NE(ms, 0) << y;
        free(out);
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"a:\n   f: g\nh: i\n", " a:\n   f: g\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, LiteralTrailingBlankClipBounds) {
    /* the nightly's run 38137087116 (ASan heap-buffer-overflow, WRITE
     * in the literal arm's re-walk): the clip lives in the SPAN
     * (flen = clen - tb) but the copy paths write every measured line
     * (clen bytes) — the pool block was allocated flen and the
     * trailing stripped-empty lines wrote tb bytes past it. The block
     * is now clen-sized; the span stays clipped. */
    std::string y = "k: |\n";
    for (int i = 0; i < 3000; i++) {
        y += "  x" + std::to_string(i) + "\n";
    }
    y += "  \n  \n"; /* two stripped-empty trailing lines */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    YeptrisNode val = NULL;
    ASSERT_EQ(yeptris_node_map_at(root, 0, NULL, &val), 0);
    size_t vl = 0;
    const char* v = yeptris_node_value(val, &vl);
    ASSERT_NE(v, nullptr);
    /* "x" + digits + break per content line; the trailing blanks clip */
    size_t want = 0;
    for (int i = 0; i < 3000; i++) {
        want += 2; /* 'x' + the break */
        int d = i;
        do {
            want += 1; /* '0' renders one digit even for i == 0 */
            d /= 10;
        } while (d > 0);
    }
    EXPECT_EQ(vl, want);
    ASSERT_GE(vl, (size_t)4);
    EXPECT_EQ(v[vl - 1], '\n');
    EXPECT_EQ(v[vl - 2], '9'); /* the last content line, not a blank */
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0);
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, FlowRenderedPlainsQuoteIndicators) {
    /* the nightly's run 38139449828 ("- &a\n ? : a!%!!a\n ? : a'\n
     * -\t "): the explicit-key entry's inner map renders FLOW, and a
     * plain carrying '!' (a tag indicator everywhere) or a lone '\''
     * (opens flow single-quote mode) rode plain inside "{}" — the
     * emitted form died in tag/quote scanning. The flow gate gains
     * both bytes; the suite's M2N8 ("- ? : x" must parse) is
     * untouched — the PARSE side keeps the form. */
    const char* y = "- &a\n ? : a!%!!a\n ? : a'\n-\t ";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
    /* the suite's M2N8 form still parses and round-trips */
    const char* m2n8 = "- ? : x\n";
    st = YEPTRIS_OK;
    doc = yeptris_parse(m2n8, strlen(m2n8), &st);
    ASSERT_NE(doc, nullptr);
    s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    st2 = YEPTRIS_OK;
    doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0);
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, LongFlowKeyRidesTheExplicitForm) {
    /* the nightly's run 38143486175 (a JSON flow doc whose keys'
     * rendered spans cross 1024): the YAML simple-key law caps
     * one-line keys at 1024, so the emitter rides the explicit
     * "? key : " form past the limit — libyaml's escape for long
     * keys. Built docs exercise the emitter directly. */
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    std::string key(1030, 'k');
    ASSERT_EQ(yeptris_node_map_add(root, key.data(), key.size(),
                                   yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN)),
              YEPTRIS_OK);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    ASSERT_GE(l1, (size_t)2);
    EXPECT_EQ(s1[0], '?'); /* the explicit-key form at the head */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, EscapeLongKeyRidesTheExplicitForm) {
    /* the nightly's run 38145696566: the simple-key law counts the
     * WRITTEN token — a ~1000-raw key whose double-quoted render
     * expands past 1024 rode as a simple key and the emission could
     * never re-parse. The key-span predicates now estimate the
     * rendered length (conservative factor-4 per expandable byte);
     * the promoted scalar key rides QUOTED in the explicit form so
     * its interior ": " sequences cannot re-parse as separators. */
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    std::string key; /* ~350 quotes: raw 350, rendered ~1400 */
    for (int i = 0; i < 350; i++) {
        key += "\"";
    }
    ASSERT_EQ(yeptris_node_map_add(root, key.data(), key.size(),
                                   yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN)),
              YEPTRIS_OK);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    ASSERT_GE(l1, (size_t)2);
    EXPECT_EQ(s1[0], '?'); /* the explicit form at the head */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, SingleQuotedLongKeyRidesTheExplicitForm) {
    /* the nightly's crash-b8a18e43 (fuzz_roundtrip): the single-quoted
     * render DOUBLES every apostrophe, so a 900-raw key carrying 140
     * quotes writes ~1042 bytes — past the simple-key law — while the
     * length estimate counted each apostrophe once. The estimator now
     * treats '\'' as expandable, and the promotion rides the same
     * explicit "? key" form as the other over-limit families. */
    YeptrisDocument doc = yeptris_document_new();
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_node_new_mapping(doc);
    ASSERT_EQ(yeptris_document_set_root(doc, root), YEPTRIS_OK);
    std::string key;
    for (int i = 0; i < 140; i++) {
        key += "'";
    }
    key += std::string(760, 'a');
    ASSERT_EQ(yeptris_node_map_add(root, key.data(), key.size(),
                                   yeptris_node_new_scalar(doc, "1", 1, YEPTRIS_STYLE_PLAIN)),
              YEPTRIS_OK);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    ASSERT_GE(l1, (size_t)2);
    EXPECT_EQ(s1[0], '?'); /* the explicit-key form at the head */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, ImplicitNullMarkStaysInBounds) {
    /* the nightly's run 38147359781 (fuzz_parse ASan, READ 1 past a
     * 23-byte exact buffer): after the flow close scan the cursor
     * stood one past EOF, and the implicit-null position mark read
     * e->p[at-1] out of bounds. The mark now clamps to e->len first
     * — zero-copy means every read is bounds-checked. */
    const char* y = "[&\"[?:\n?(\nu\n?\"]:\n\nu\n?\"]";
    YeptrisStatus st = YEPTRIS_OK;
    size_t n = strlen(y);
    char* exact = (char*)malloc(n); /* no NUL slack: ASAN-precise */
    ASSERT_NE(exact, nullptr);
    memcpy(exact, y, n);
    YeptrisDocument doc = yeptris_parse(exact, n, &st);
    /* either verdict is fine — the bounds are the pin (the anchor
     * &"[?: trips the flow-context serialize refusal, catch 38's
     * documented NULL). The document BORROWS the buffer (zero-copy):
     * serialize before free, or the read is a use-after-free */
    if (doc != nullptr) {
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1); /* must not crash */
        free(s1);
        yeptris_document_free(doc);
    }
    free(exact);
}

TEST(Parse, C1ControlsEscapeOnOutput) {
    /* the nightly's run 38151866348 (fuzz_roundtrip, an escape-heavy
     * doc): "\x99" decodes to U+0099 — VALID UTF-8 but NON-PRINTABLE
     * — and the raw pair c2 99 in the emission failed the re-parse's
     * printability gate. The whole C1 range (U+0080..U+009F) rides
     * the \xNN escape on output, Psych's form; the escape re-enters
     * the document the same way it left. */
    const char* y = "hex esc: \"0\\x999\\t2000\\n\"\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    /* the emitted form carries the escape, not the raw pair */
    int saw_escape = 0;
    for (size_t i = 0; i + 4 <= l1; i++) {
        if (memcmp(s1 + i, "\\x99", 4) == 0) {
            saw_escape = 1;
            break;
        }
    }
    EXPECT_TRUE(saw_escape) << s1;
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, BlockScalarsNeverRideFlowKeys) {
    /* the nightly's run 38154662070 ("? !\n- name: ...yaml: |..."):
     * a flow-rendered explicit key's subtree carried LITERAL members —
     * `yaml: |` + content lines inside what reads as a flow context,
     * and the emission could never re-parse. BLOCK SCALARS ARE
     * ILLEGAL IN FLOW: in flow context the style chooser answers DQ
     * for literal/folded styles. */
    const char* y = "? !\n"
                    "- name: Trailing whhtespace in streams\n"
                    "  from: '@ingydotnet'\n"
                    "  yaml: |\n"
                    "    - |+\n"
                    "  tree: |\n"
                    "    +STR\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    /* no literal indicator may ride inside the emission's flow spans */
    int lit_in_flow = 0;
    for (size_t i = 0; i + 4 <= l1; i++) {
        if (memcmp(s1 + i, ": |\n", 4) == 0) {
            lit_in_flow = 1;
            break;
        }
    }
    EXPECT_FALSE(lit_in_flow) << s1;
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, SeqItemPropsEmitOnce) {
    /* the nightly's run 38161738783 ("- &a\n  ? &e\n  ! &e..."): the
     * dash's props arm wrote "- " + " &a" (a DOUBLE space) and the
     * empty collection re-emitted the props emit_node had already
     * written — every round duplicated ("- &a\n  &a {}") until the
     * shape stabilized wrong. The dash carries no trailing space in
     * the props arm; an empty propertied collection rides compact. */
    /* the original crasher's "? &e\n! &e" continuation now REJECTS
     * (catch 71: a props-only line under an explicit '?' key — libyaml
     * "could not find expected ':' while scanning a simple key"); the
     * props-once subject rides a parsing shape */
    const char* y = "- &a\n  x: y\n- &e \"s\": t\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << y;
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    /* the dash's props arm carries no trailing space (no "- &a"
     * double-dash spacing), and the anchor emits once; nested
     * indentation legitimately carries double spaces */
    for (size_t i = 0; i + 2 < l1; i++) {
        EXPECT_FALSE(s1[i] == '-' && s1[i + 1] == ' ' && s1[i + 2] == ' ') << s1;
    }
    int anchors = 0;
    for (size_t i = 0; i + 2 < l1; i++) {
        if (memcmp(s1 + i, "&a", 2) == 0) {
            anchors++;
        }
    }
    EXPECT_EQ(anchors, 1) << s1;
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, LeadingBlankFloorsTheLiteralBlock) {
    /* the nightly's run 38163867815 ("foar: 2\n    \ntext: |\n    \n
     *  b..."): a LEADING blank line with MORE indent than the first
     * content line floors the block — libyaml's auto-detect takes the
     * blanks' max, so the shallower content breaks the mapping
     * (Psych: "did not find expected key"). The runner accepted what
     * the engine rejected; it now bails to the engine. Deeper blanks
     * AFTER content stay legal content (Psych-verified). */
    const char* bad[] = {"a: |\n    \n  b\n\nc: 2\n",
                         "foar: 2\n    \ntext: |\n    \n  b\n\n \ntext: |\n    \n  b\n\nt: |\n  "
                         "a\n  \nbar: 2\n    \next: |\n  a\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        int ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                                 &out, &olen);
        EXPECT_NE(ms, 0) << y;
        free(out);
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    /* a deeper blank AFTER content is content; a dedent then ends the
     * block and the sibling parses (Psych: {"a"=>"b\n  \n","c"=>2}) */
    const char* y = "a: |\n  b\n    \nc: 2\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, LocalShorthandSuffixMustRescan) {
    /* the nightly's run 38165476712 ("!<!<<b,,,,,-,,,,ar> :yam"): the
     * LOCAL shorthand emission wrote a comma-carrying suffix raw —
     * the parse side's tag charset terminates on ',' (our lenience),
     * so the tag re-parsed truncated and the round-trip died. The
     * catch-47 re-scan law now covers the local arm too: the verbatim
     * !<...> wrap carries non-scannable suffixes. */
    const char* y = "!<!<<b,,,,,-,,,,ar> :yam";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    /* the verbatim wrap appears, not the broken local shorthand */
    int saw_verbatim = 0;
    for (size_t i = 0; i + 2 <= l1; i++) {
        if (memcmp(s1 + i, "!<", 2) == 0) {
            saw_verbatim = 1;
            break;
        }
    }
    EXPECT_TRUE(saw_verbatim) << s1;
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, FlowTokenStartQuotes) {
    /* the nightly's run 38171171360 ("? !'str a\"\\u1: -,,,,tr!st"):
     * the flow PRE-SCAN read every quote byte as a quote-open, so a
     * tag suffix or a plain carrying one ("[!'str b]", "[a'b]") died
     * as an unterminated scalar before the real scan ran — and the
     * emitted form never re-parsed. Quotes open only at token starts
     * (libyaml accepts both shapes). Anchors/aliases have NO quoting:
     * a quote in a FLOW name rejects (Psych agrees); block names ride
     * quotes (the suite's W5VH). */
    const char* ok[] = {"[a'b]",      "[a\"b]",       "[!'str b]",
                        "[a, !'x b]", "{a: !'str b}", "[!<'%27x> b]"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
    const char* rejects[] = {"[&a'b x]", "[&a\"b c]", "[*'al x]"};
    for (const char* y : rejects) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, TaggedExplicitKeyRoundTrips) {
    /* the crasher itself: a tagged explicit key whose plain value
     * carries quote and backslash bytes — libyaml's one-line
     * "? k : v" double-wrap shape, which must emit a form that
     * re-parses to the same tree. */
    const char* y = "? !'str a\"\\u1: -,,,,,,,,,tr!st\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, PendingResolveDedentPairRejects) {
    /* the nightly's run 38179552341 ("foooo:\n  _: 1\nname: 2\n
     * _=b: 2"): after a pending key resolved into its child map, the
     * frame kept the CHILD's content column — a dedented root pair
     * closed the child's phantom map but the next MORE-indented line
     * rode the stale frame as a phantom sibling, and the runner
     * accepted what the engine (and libyaml: "mapping values are not
     * allowed in this context") rejects. Parse and marshal must agree
     * with the engine; the legit dedent and continuation shapes ride. */
    const char* bad[] = {"a:\n  b: 1\nc: 2\n  d: 3\n", "foooo:\n  _: 1\nname: 2\n  _=b: 2\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        yeptris_document_free(doc);
        char* out = NULL;
        size_t olen = 0;
        YeptrisStatus ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT,
                                           YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
        EXPECT_NE(ms, YEPTRIS_OK) << y;
        yeptris_marshal_free(out);
    }
    const char* good[] = {"foo:\n  bar: 1\nbaz: 2\n", "a:\n  b: 1\n  c: 2\n", "k:\n  nested: v\n"};
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, AliasMemoResetPerDocument) {
    /* the nightly's run 38266487549 ("  : &ORIGIN{}\n  *ORIGIN\n--- t:
     * *ORIGIN\n 89"): the repeat-alias memo (TODO.restructure/71)
     * answered doc 2's "*ORIGIN" from doc 1's memoized ordinal ACROSS
     * the document boundary — the whole-buffer parse emitted the
     * alias (resolving it) while the chunked feed (which resets the
     * engine per cut) correctly failed: transport changed semantics.
     * Anchors are per-document; the memo invalidates with them. */
    const char* y = ": &ORIGIN{}\n*ORIGIN\n---\nt: *ORIGIN\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    EXPECT_EQ(doc, nullptr) << y; /* doc 2's alias must NOT resolve */
    yeptris_document_free(doc);
    /* within ONE document the memo still serves (the merge-key law) */
    const char* y2 = "a: &x 1\nb: *x\nc: *x\n";
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(y2, strlen(y2), &st2);
    ASSERT_NE(doc2, nullptr) << y2;
    yeptris_document_free(doc2);
}

/* The repeat-alias memo must not serve a stale ordinal across a
 * same-document redefinition: anchor_define's table law is last
 * definition wins, so an alias written after a second '&x' binds the
 * NEW node (and re-checks its placement). The 1-slot memo kept doc
 * 1's ordinal and 'd' silently re-bound 'a' instead of 'c'. */
TEST(Parse, AliasAfterRedefinitionBindsLastDefinition) {
    const char* y = "a: &x 1\nb: *x\nc: &x 2\nd: *x\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    YeptrisNode b = yeptris_node_map_get(root, "b", 1);
    ASSERT_NE(b, nullptr);
    ASSERT_EQ(yeptris_node_kind(b), YEPTRIS_NODE_ALIAS) << y;
    EXPECT_EQ(val(yeptris_node_alias_target(b)), "1") << y;
    YeptrisNode d = yeptris_node_map_get(root, "d", 1);
    ASSERT_NE(d, nullptr);
    ASSERT_EQ(yeptris_node_kind(d), YEPTRIS_NODE_ALIAS) << y;
    EXPECT_EQ(val(yeptris_node_alias_target(d)), "2") << y;
    yeptris_document_free(doc);
}

/* The repeat-alias memo must keep an alternating corpus exact WITHOUT
 * mixing lanes: the merge key's '*base' rides between fresh '*xN'
 * aliases (the anchor-heavy shape), and every lane's binding stays
 * exact — memo policy changes (a second slot, LRU reshuffles) may
 * never alter which node an alias binds. */
TEST(Parse, AliasMemoSurvivesAnchorAlternation) {
    const char* y = "base: &def0\n"
                    "  a: 1\n"
                    "i0:\n"
                    "  <<: *def0\n"
                    "  x: &x0 ten\n"
                    "  y: *x0\n"
                    "i1:\n"
                    "  <<: *def0\n"
                    "  x: &x1 twenty\n"
                    "  y: *x1\n"
                    "i2:\n"
                    "  <<: *def0\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    struct Expect {
        const char* key;
        const char* target;
    };
    const Expect cases[] = {
        {"y", "ten"},    /* i0's *x0 */
        {"y", "twenty"}, /* i1's *x1 */
    };
    for (int i = 0; i < 2; i++) {
        std::string iname = "i" + std::to_string(i);
        YeptrisNode item = yeptris_node_map_get(root, iname.c_str(), iname.size());
        ASSERT_NE(item, nullptr) << iname;
        YeptrisNode yv = yeptris_node_map_get(item, "y", 1);
        ASSERT_NE(yv, nullptr) << iname;
        ASSERT_EQ(yeptris_node_kind(yv), YEPTRIS_NODE_ALIAS) << iname;
        EXPECT_EQ(val(yeptris_node_alias_target(yv)), cases[i].target) << iname;
        /* the merge key still rides the stable slot: same 'def0' node */
        YeptrisNode mk = yeptris_node_map_get(item, "<<", 2);
        ASSERT_NE(mk, nullptr) << iname;
        ASSERT_EQ(yeptris_node_kind(mk), YEPTRIS_NODE_ALIAS) << iname;
        YeptrisNode bt = yeptris_node_alias_target(mk);
        ASSERT_NE(bt, nullptr) << iname;
        size_t alen = 0;
        const char* an = yeptris_node_anchor(bt, &alen);
        ASSERT_NE(an, nullptr) << iname;
        EXPECT_EQ(std::string(an, alen), "def0") << iname;
    }
    /* the trailing '*def0' answers from the memo after two fresh lanes */
    YeptrisNode i2 = yeptris_node_map_get(root, "i2", 2);
    ASSERT_NE(i2, nullptr);
    YeptrisNode mk = yeptris_node_map_get(i2, "<<", 2);
    ASSERT_NE(mk, nullptr);
    ASSERT_EQ(yeptris_node_kind(mk), YEPTRIS_NODE_ALIAS);
    size_t alen = 0;
    const char* an = yeptris_node_anchor(yeptris_node_alias_target(mk), &alen);
    ASSERT_NE(an, nullptr);
    EXPECT_EQ(std::string(an, alen), "def0");
    yeptris_document_free(doc);
}

/* ---- the document-boundary law (issue #900) -------------------------- */

namespace {
int push_count(void* ctx, const YeptrisEvent* ev) {
    (void)ev;
    (*(int*)ctx)++;
    return 0;
}
} // namespace

TEST(Parse, DocumentMarkerLineOpensNoBlockCollection) {
    /* issue #900's six-row premise refuted: a block collection cannot
     * open on the "--- " line at all. libyaml 0.2.5/90a56d4, Psych 5
     * and PyYAML (pure and C) all fail at the pair separator — the
     * document indicator disables block entries until a line break —
     * and the suite pins the class INVALID (9KBC, CXX2). Before this
     * fix the engine opened the pair and died at the FOLLOWING line
     * with the generic default-arm "unexpected parser state". Each
     * route sharing the engine must read the same code, message and
     * position. */
    struct Case {
        const char* y;
        uint32_t line, col;
        const char* msg;
    };
    const Case cases[] = {
        {"--- a: 1\n", 1, 6, "mapping values are not allowed in this context"},
        {"--- a: 1\na: 3\n", 1, 6, "mapping values are not allowed in this context"},
        {"--- a: 1\nhello\n", 1, 6, "mapping values are not allowed in this context"},
        {"--- a: 1\n- x\n", 1, 6, "mapping values are not allowed in this context"},
        {"--- a: 1\n--- a: 2\n--- a: 3\n", 1, 6, "mapping values are not allowed in this context"},
        {"--- a: 1\n--- a: 2\na: 3\n", 1, 6, "mapping values are not allowed in this context"},
        {"--- a: 1\n...\na: 3\n", 1, 6, "mapping values are not allowed in this context"},
        {"--- \"a\": 1\n", 1, 8, "mapping values are not allowed in this context"},
        {"--- &a a: b\n", 1, 9, "mapping values are not allowed in this context"},
        {"--- !!map a: b\n", 1, 12, "mapping values are not allowed in this context"},
        {"--- - x\n", 1, 5, "block sequence entries are not allowed in this context"},
        {"--- ? a\n: b\n", 1, 5, "mapping keys are not allowed in this context"},
    };
    for (const Case& c : cases) {
        const size_t n = strlen(c.y);
        /* the default (record-tape) route and the eager engine route */
        for (int route = 0; route < 2; route++) {
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument doc = route == 0 ? yeptris_parse_ytape_ex(c.y, n, nullptr, &st)
                                             : yeptris_parse_eager_ex(c.y, n, nullptr, &st);
            EXPECT_EQ(doc, nullptr) << c.y;
            EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << c.y;
            const yep_error* err = yep_error_tls();
            EXPECT_EQ(err->code, YEP_ERR_DOC_BOUNDARY) << c.y;
            EXPECT_STREQ(err->msg, c.msg) << c.y;
            EXPECT_EQ(err->line, c.line) << c.y;
            EXPECT_EQ(err->col, c.col) << c.y;
            yeptris_document_free(doc);
        }
        /* the push route (one more sink over the same engine) */
        int events = 0;
        EXPECT_EQ(yeptris_push_parse(c.y, n, push_count, &events), YEPTRIS_ERROR_PARSE) << c.y;
        EXPECT_EQ(yep_error_tls()->code, YEP_ERR_DOC_BOUNDARY) << c.y;
        EXPECT_STREQ(yep_error_tls()->msg, c.msg) << c.y;
        EXPECT_EQ(yep_error_tls()->line, c.line) << c.y;
        EXPECT_EQ(yep_error_tls()->col, c.col) << c.y;
        EXPECT_EQ(events, 2) << c.y; /* STREAM_START + DOCUMENT_START */
    }
    /* scalars, flow nodes, block scalars and properties on the marker
     * line stay legal — the oracle and the suite agree (27NA, 2G84,
     * 35KP; props then the node on following lines, 2XXW/CXX2's
     * legal twin). */
    const char* ok[] = {"--- a\n",    "--- [1, 2]\n",        "--- {a: b}\n",     "--- |\n  x\n",
                        "--- &a x\n", "--- !!map\n  a: 1\n", "--- !!seq\n- x\n", "--- &a\n- x\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y << ": " << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(yeptris_document_count(doc), (size_t)1) << y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, BareDocumentAfterExplicitIsAbsorbedNotANewDocument) {
    /* the issue's Expected ("3 documents") is refuted by the oracle:
     * libyaml, Psych and PyYAML all read the column-0 content as a
     * CONTINUATION of the explicit document's open root collection.
     * "---\na: 1\n---\na: 2\na: 3\n" is 2 documents; a: 3 is the
     * second pair of document 2 (six scalars in the oracle's event
     * stream). The marker-line law keeps the inline twin ("--- a: 1")
     * out of the boundary question entirely (it fails at 1:6). */
    {
        const char* y = "---\na: 1\n---\na: 2\na: 3\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        ASSERT_EQ(yeptris_document_count(doc), (size_t)2) << y;
        YeptrisNode d2 = yeptris_document_root(doc, 1);
        ASSERT_NE(d2, nullptr);
        EXPECT_EQ(yeptris_node_kind(d2), YEPTRIS_NODE_MAPPING);
        EXPECT_EQ(yeptris_node_map_count(d2), (size_t)2); /* a: 2 and a: 3 */
        yeptris_document_free(doc);
    }
    /* a second root with no document marker is libyaml's parser error,
     * now carried with its words instead of the default arm */
    struct Case {
        const char* y;
        uint32_t line, col;
        const char* msg;
    };
    const Case cases[] = {
        {"word1 # c\nword2\n", 2, 1, "did not find expected <document start>"},
        {"---\n[1]\n[2]\n", 3, 1, "did not find expected <document start>"},
        {"---\na: 1\n- x\n", 3, 1, "did not find expected key"},
    };
    for (const Case& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        EXPECT_EQ(doc, nullptr) << c.y;
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << c.y;
        EXPECT_EQ(yep_error_tls()->code, YEP_ERR_DOC_BOUNDARY) << c.y;
        EXPECT_STREQ(yep_error_tls()->msg, c.msg) << c.y;
        EXPECT_EQ(yep_error_tls()->line, c.line) << c.y;
        EXPECT_EQ(yep_error_tls()->col, c.col) << c.y;
        yeptris_document_free(doc);
    }
    /* the SUITE outweighs the oracle where they split (the conformance
     * bar; ledger.txt's 7Z25 row): a bare document after "..." is a
     * REAL document; libyaml rejects ("did not find expected
     * <document start>") and the divergence stays carried. */
    {
        const char* y = "---\nscalar1\n...\nkey: value\n"; /* suite 7Z25 */
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(yeptris_document_count(doc), (size_t)2) << y;
        yeptris_document_free(doc);

        const char* y2 = "---\na: 1\n...\na: 3\n"; /* the 7Z25 class */
        st = YEPTRIS_OK;
        doc = yeptris_parse(y2, strlen(y2), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(yeptris_document_count(doc), (size_t)2) << y2;
        yeptris_document_free(doc);

        /* suite HWV9: a lone "..." is an empty stream, not a document */
        const char* y3 = "...\n";
        st = YEPTRIS_OK;
        doc = yeptris_parse(y3, strlen(y3), &st);
        EXPECT_EQ(doc, nullptr) << y3;
        EXPECT_EQ(st, YEPTRIS_OK) << y3;
    }
}

TEST(Parse, FlowSequenceMultiLineImplicitKeyCarriesLibyamlWords) {
    /* "[a\n: b]": an implicit key cannot span lines. The rejection is
     * libyaml's parser error, now carried with its words and its
     * context mark (the '[' that opened the sequence) instead of the
     * default arm's "unexpected parser state" at the ':'. Lines and
     * columns are Psych's (Psych::SyntaxError#line/#column). */
    struct Case {
        const char* y;
        uint32_t line, col;
    };
    const Case cases[] = {
        {"implements: [unclosed\n  : : :\n\t- bad", 1, 13},
        {"implementations: [unclosed\n  : : :\n", 1, 18},
        {"[a\n: b]\n", 1, 1},
        {"k: [a, b\n  : c]\n", 1, 4},
        {"[[a\n: b]]\n", 1, 2},
        {"{k: [a\n: b]}\n", 1, 5},
        {"[a: [b\n: c]]\n", 1, 5},
        {"- [x, y\n  z: 1]\n", 1, 3},
        {"x:\n  - [a\n     b: c]\n", 2, 5},
    };
    const char* msg = "did not find expected ',' or ']' while parsing a flow sequence";
    for (const Case& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        EXPECT_EQ(doc, nullptr) << c.y;
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << c.y;
        EXPECT_EQ(yep_error_tls()->code, YEP_ERR_UNEXPECTED) << c.y;
        EXPECT_STREQ(yep_error_tls()->msg, msg) << c.y;
        EXPECT_EQ(yep_error_tls()->line, c.line) << c.y;
        EXPECT_EQ(yep_error_tls()->col, c.col) << c.y;
        yeptris_document_free(doc);
    }
    /* acceptance is unchanged: single-line pairs, explicit keys and
     * multi-line entries without a ':' still parse */
    const char* ok[] = {"[a: b]\n", "[? a\n : b]\n", "[a,\n b]\n", "[a\n b]\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y << ": " << yeptris_last_error(nullptr, nullptr);
        yeptris_document_free(doc);
    }
    /* a neighbouring flow rejection keeps the default arm and its mark */
    {
        const char* y = "[s: 2:]\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_EQ(yep_error_tls()->code, YEP_ERR_UNEXPECTED) << y;
        EXPECT_STREQ(yep_error_tls()->msg, "unexpected parser state") << y;
        EXPECT_EQ(yep_error_tls()->line, 1u) << y;
        EXPECT_EQ(yep_error_tls()->col, 6u) << y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, SecondPairSeparatorOnValueLineCarriesLibyamlWords) {
    /* "a: b: c": a second pair separator on a block value's line. The
     * rejection is libyaml's scanner error, now carried with its words
     * instead of the default arm's "unexpected parser state"; the mark
     * stays at that ':'. Lines and columns are Psych's
     * (Psych::SyntaxError#line/#column). */
    struct Case {
        const char* y;
        uint32_t line, col;
    };
    const Case cases[] = {
        {"invalid: yaml: content: [unclosed", 1, 14},
        {"properties:\n  standalone_executable:\n    type: boolean\n"
         "    description: DEPRECATED: Use invocation.type instead\n",
         4, 28},
        {"a: b: c", 1, 5},
        {"a: b: c\n", 1, 5},
        {"a: b:\n", 1, 5},
        {"a: b: c: d\n", 1, 5},
        {"k: v\na: b: c\n", 2, 5},
        {"a:\n  b: c: d", 2, 7},
        {"- a: b: c", 1, 7},
        {"a: 'b': c", 1, 7},
        {"a: \"b\": c", 1, 7},
        {"a: ' b ': c\n", 1, 9},
    };
    const char* msg = "mapping values are not allowed in this context";
    for (const Case& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        EXPECT_EQ(doc, nullptr) << c.y;
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << c.y;
        EXPECT_EQ(yep_error_tls()->code, YEP_ERR_UNEXPECTED) << c.y;
        EXPECT_STREQ(yep_error_tls()->msg, msg) << c.y;
        EXPECT_EQ(yep_error_tls()->line, c.line) << c.y;
        EXPECT_EQ(yep_error_tls()->col, c.col) << c.y;
        yeptris_document_free(doc);
    }
    /* acceptance is unchanged: a ':' without a following space, a
     * comment, a quoted ':', a flow pair and nested block pairs still
     * parse */
    const char* ok[] = {"a: b:c\n",    "a: b #: c\n",  "a: b :c\n",       "a: 'b:c'\n",
                        "a: [b: c]\n", "a:\n  b: c\n", "- a: b\n  c: d\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y << ": " << yeptris_last_error(nullptr, nullptr);
        yeptris_document_free(doc);
    }
    /* a neighbouring rejection keeps the default arm and its mark: the
     * flow-collection key after a value still marks its opener */
    {
        const char* y = "a: [b]: c\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_EQ(yep_error_tls()->code, YEP_ERR_UNEXPECTED) << y;
        EXPECT_STREQ(yep_error_tls()->msg, "unexpected parser state") << y;
        EXPECT_EQ(yep_error_tls()->line, 1u) << y;
        EXPECT_EQ(yep_error_tls()->col, 4u) << y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, SiblingPairFlushesBufferedExplicitKey) {
    /* issue #570 (the nightly's run 38261610465, "? &a\nt: &b\n*a"):
     * a same-column PLAIN-START pair line under an explicit key was
     * consumed as the key's CONTENT — the buffered "&a" key stranded
     * inside it, and the trailing "*a" emitted an alias to an anchor
     * that no longer existed in the output. The continuation now
     * stops at such pairs (dashes keep the old path — a block seq is
     * the key's content, the catch-38154662070 pin's shape): the null
     * value flushes, the pair proceeds, and the anchor emits. */
    const char* y = "? &a\nt: &b\n*a";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    int has_anchor = 0;
    for (size_t i = 0; i + 1 < l1; i++) {
        if (memcmp(s1 + i, "&a", 2) == 0) {
            has_anchor = 1;
        }
    }
    EXPECT_EQ(has_anchor, 1) << s1; /* the anchor emits with its key */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
    /* the unanchored twin keeps its tree */
    const char* y2 = "? a\nb: c\n";
    YeptrisStatus st3 = YEPTRIS_OK;
    YeptrisDocument doc3 = yeptris_parse(y2, strlen(y2), &st3);
    ASSERT_NE(doc3, nullptr);
    YeptrisNode root3 = yeptris_document_root(doc3, 0);
    ASSERT_NE(root3, nullptr);
    EXPECT_EQ(yeptris_node_map_count(root3), 2u);
    yeptris_document_free(doc3);
}

TEST(Parse, PendAnchorDisplacedBySecondAnchorRejects) {
    /* catch 78 (the nightly's run 38271222289, "&a\n&a1\nF: *a" and
     * its '? &a' twin): a second props line carrying its own ANCHOR
     * displaced the pend anchor via same-line-wins — the displaced
     * anchor stayed defined in the nametab, so the trailing alias
     * emitted a reference the emitted document never defined and the
     * re-parse failed. libyaml rejects every nesting variant
     * ("did not find expected <document start>" / "did not find
     * expected key"); a TAG-only continuation stays legal. */
    const char* bad[] = {"&a\n&1\nF: *a\n", "? &a \n &a1\nF: *a\n", "k: &a\n  &b v\n",
                         "&a\n&b v\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << y;
    }
    const char* good[] = {"&a\n!!str v\n", "k:\n  &a\n  !!str v\n"};
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, PropsOnlyLineAtPairPositionRejects) {
    /* catch 79 (the nightly's run 38275208009): a props-only line at an
     * ESTABLISHED pair position ("k: 1\n!!t: &b\n  n: m\nz: *b") was
     * consumed as node props — the pair's key event vanished, the key's
     * tag leaked onto the value node, and a long-tag value then lost
     * its anchor at emit: the trailing alias emitted a reference the
     * emitted document never defined. libyaml rejects every
     * props-only-line-at-pair-position shape ("could not find expected
     * ':' while scanning a simple key"); node-position props lines
     * stay legal (the root tagged map, the first pair of a fresh map). */
    const char* bad[] = {"k: 1\n!!t: v\n", "k: 1\n!!t: &b\n  n: m\nz: *b\n", "k: 1\n!!t\n  n: m\n",
                         "k: 1\n&a\n  n: m\n", "k: 1\n&a\n- x\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << y;
    }
    const char* good[] = {"!!t: &b\n  n: m\n", "!!t\n  n: m\n", "!!t x: v\n",
                          "a:\n  !!t: &c\n    n: m\n"};
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, MultiLineFlowFloorAndMarkParity) {
    /* catch 80 (the nightly's run 38280372447): the JSON fast path's
     * floor scan stopped at the flow's close, so the closer's own line
     * escaped the suite-strict 9C9N floor whenever the span took the
     * fast path — while short spans (chunk cuts, small documents) took
     * the general kernel and rejected: whole vs chunked feeds
     * disagreed over the same bytes. The fast scan now covers the
     * closer line; the pre-scan also restores its line state with the
     * cursor, so the slow path's open event marks at the '{' exactly
     * like the fast path's. */
    const char* reject = "k: {\n\n} \n---\nk2: v\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(reject, strlen(reject), &st);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    /* compat has no floor: libyaml/Psych accept the same shape */
    YeptrisParseOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.schema = YEPTRIS_SCHEMA_11_COMPAT;
    st = YEPTRIS_OK;
    doc = yeptris_parse_ex(reject, strlen(reject), &opts, &st);
    EXPECT_NE(doc, nullptr);
    if (doc != NULL) {
        yeptris_document_free(doc);
    }
    /* the open mark matches across the fast and slow routes: a short
     * key rides the slow kernel, a 30-byte key clears the fast path's
     * span gate — both must mark the flow at the '{' */
    struct {
        const char* y;
        uint32_t open_col; /* the '{' column */
    } marks[] = {
        {"k: {\n  x: 1\n  }\n", 4},
        {"k000000000000000000000000000: {\n  x: 1\n  }\n", 31},
    };
    for (const auto& m : marks) {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        ASSERT_EQ(yeptris_recorder_feed(rec, m.y, strlen(m.y), 1), YEPTRIS_OK);
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        int found = 0;
        for (size_t i = 0; i < n; i++) {
            if (rs[i].type == YEPTRIS_EV_MAPPING_START && (rs[i].flags & YEPTRIS_EF_FLOW)) {
                EXPECT_EQ(rs[i].line, 1u) << m.y;
                EXPECT_EQ(rs[i].col, m.open_col) << m.y;
                found = 1;
            }
        }
        EXPECT_EQ(found, 1) << m.y;
        yeptris_recorder_free(rec);
    }
}

TEST(Parse, QPairStateResetsAtDocBoundary) {
    /* catch 81 (the nightly's run 38287390219): doc 4's flow set
     * q_key_pending and the '---' boundary left it set, so doc 5's
     * bare ':' skipped its empty-key event — the whole-buffer stream
     * lost a record the chunked feed (per-run reset) emitted. The
     * boundary clears the pair state now, and the bare ':' key event
     * carries the ':' mark instead of a zeroed one. */
    const char* y = "---\n{\n a: b, : c\n}\n---\n# c\n:\n";
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 1), YEPTRIS_OK);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    int bare_map = 0, bare_key = 0, bare_val = 0;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_MAPPING_START && rs[i].line == 7) {
            bare_map = 1;
        }
        if (rs[i].type == YEPTRIS_EV_SCALAR && rs[i].line == 7 && rs[i].col == 1 &&
            rs[i].value_len == 0) {
            bare_key = 1; /* the empty key, marked at the ':' */
        }
        if (rs[i].type == YEPTRIS_EV_SCALAR && rs[i].line == 7 && rs[i].col == 2 &&
            rs[i].value_len == 0) {
            bare_val = 1; /* the empty value */
        }
    }
    EXPECT_EQ(bare_map, 1);
    EXPECT_EQ(bare_key, 1);
    EXPECT_EQ(bare_val, 1);
    yeptris_recorder_free(rec);
    /* and the whole stream matches the chunked feed record for record */
    YeptrisRecorder whole = yeptris_recorder_new();
    ASSERT_NE(whole, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(whole, y, strlen(y), 1), YEPTRIS_OK);
    size_t nw = 0;
    yeptris_recorder_records(whole, &nw);
    YeptrisRecorder ch = yeptris_recorder_new();
    ASSERT_NE(ch, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(ch, y, 9, 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(ch, y + 9, strlen(y) - 9, 1), YEPTRIS_OK);
    size_t nc = 0;
    yeptris_recorder_records(ch, &nc);
    EXPECT_EQ(nw, nc);
    yeptris_recorder_free(whole);
    yeptris_recorder_free(ch);
}

TEST(Feed, BlockScalarFoldIsNeverCut) {
    /* catch 82 (the nightly's run 38291177166): the step scan had no
     * block-scalar state — a cut inside an open fold changed the
     * scalar's value ("@>\n---\n" whole vs chunked), and fold content
     * like "'* bullet" poisoned the scanner's quote state. The scan
     * now consumes a fold's lines wholesale and cuts only after the
     * reader's own fold-end rule: a dedented line that is not blank,
     * not a comment, not a marker. */
    const char* y = ">\n--- folded\n line\n\n next\n   '* bullet\n\n# Comment\n---\n";
    YeptrisRecorder whole = yeptris_recorder_new();
    ASSERT_NE(whole, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(whole, y, strlen(y), 1), YEPTRIS_OK);
    size_t nw = 0;
    const YeptrisEventRecord* rw = yeptris_recorder_records(whole, &nw);
    /* catch 95's refinement (run 38544774709): the col-0 '--- folded'
     * line is a DOCUMENT boundary, not the fold's content — libyaml
     * and Psych give doc 1 = "" (the empty block scalar) and doc 2 =
     * "folded line". The cut discipline this pin guards is unchanged:
     * whole and chunked streams stay identical. */
    EXPECT_EQ(nw, 11u); /* libyaml: three docs — doc 1's fold empty, the
                         * folded plain, the final empty doc */
    YeptrisRecorder ch = yeptris_recorder_new();
    ASSERT_NE(ch, nullptr);
    size_t half = strlen(y) / 2;
    ASSERT_EQ(yeptris_recorder_feed(ch, y, half, 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(ch, y + half, strlen(y) - half, 1), YEPTRIS_OK);
    size_t nc = 0;
    const YeptrisEventRecord* rc2 = yeptris_recorder_records(ch, &nc);
    ASSERT_NE(rc2, nullptr);
    EXPECT_EQ(nw, nc);
    int same = 1;
    for (size_t i = 0; i < nw && i < nc; i++) {
        if (rw[i].type != rc2[i].type || rw[i].line != rc2[i].line || rw[i].col != rc2[i].col ||
            rw[i].value_len != rc2[i].value_len) {
            same = 0;
        }
    }
    EXPECT_TRUE(same);
    yeptris_recorder_free(whole);
    yeptris_recorder_free(ch);
}

TEST(Feed, DocInlineBlockScalarIsNeverCut) {
    /* catch 83 (the nightly's run 38352718743): the scan's header
     * check only fired at line starts, so "--- |" left the fold
     * untracked — its flow-looking content ("b,w: [|PS-<...") poisoned
     * the quote/flow state and the split diverged. Doc-inline folds
     * follow the root rule (only a later marker ends them), so the
     * marker arm now opens the state and the scan holds everything. */
    const char* y = "--- |\nb,w: [|PS-<dobe-1be-2.0\n\nb,[|PS-<dobe-2be-2.0\n\nb,w: [x]\n";
    YeptrisRecorder whole = yeptris_recorder_new();
    ASSERT_NE(whole, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(whole, y, strlen(y), 1), YEPTRIS_OK);
    size_t nw = 0;
    const YeptrisEventRecord* rw = yeptris_recorder_records(whole, &nw);
    size_t fold_len = 0;
    for (size_t i = 0; i < nw; i++) {
        if (rw[i].type == YEPTRIS_EV_SCALAR) {
            fold_len = rw[i].value_len;
            break;
        }
    }
    EXPECT_GT(fold_len, 0u);
    YeptrisRecorder ch = yeptris_recorder_new();
    ASSERT_NE(ch, nullptr);
    size_t third = strlen(y) / 3;
    ASSERT_EQ(yeptris_recorder_feed(ch, y, third, 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(ch, y + third, strlen(y) - 2 * third, 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(ch, y + 2 * third, third + 2, 1), YEPTRIS_OK);
    size_t nc = 0;
    yeptris_recorder_records(ch, &nc);
    EXPECT_EQ(nw, nc);
    yeptris_recorder_free(whole);
    yeptris_recorder_free(ch);
}

TEST(Parse, PropsThenKeyIndicatorOnLineRejects) {
    /* catch 84 (the nightly's run 38355778230, "? &a ? &a&a ? &a ?.
     * &a ? a\n: ?. &a ? a\n:-: *a"): node properties followed by a
     * second '?' key indicator on the SAME line opened the nested key
     * map with the props dropped — the displaced anchor stayed defined
     * in the nametab while never emitting, so the trailing alias
     * emitted a dangling reference and the round-trip failed. libyaml:
     * "mapping keys are not allowed in this context"; the cross-line
     * twin composes and the props-less "? ? b" is a legal nested key. */
    const char* bad[] = {"? &a ? b\n: v\n", "? &a ? b\n", "k: &a ? b\n", "? &a ? b : v\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << y;
    }
    const char* good[] = {"? ? b\n: v\n", "? &a\n  ? b\n  : v\n"};
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, NodeCarriesOneAnchorAndOneTag) {
    /* catch 156 (the nightly's run 39506629301): "&va2: &node2" kept
     * only the SECOND anchor, so a value-only property line anchored
     * the map below it while libyaml (which ends anchor names at ':')
     * read an empty anchored pair. The suite's 4JVG ("Scalar value
     * with two anchors", fail: true) makes the second property of a
     * kind an error; one anchor plus one tag in either order stays
     * legal, on one line or split across the parent line.
     * (The r228 props-led follower law re-read the RIDING composite
     * "&va2: &node2" as libyaml's anchored-null-key pair — the two
     * anchors split across the two nodes, one each — so it moved to
     * AnchoredColonRidingSurvivesTheFlowLaw; 4JVG is two anchors on
     * ONE node and still errors below.) */
    const char* bad[] = {
        "a: &x &y b\n", "a: &x &y\n",  "a: !t !u b\n", "top2: &node2\n  &v2 val2\n",
        "&x &y a\n",    "!t1 !t2 a\n",
    };
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << y;
    }
    const char* good[] = {
        "a: &x b\n",       "a: &x !t b\n", "a: !t &x b\n", "a: &x\n  !t b\n",
        "a: !t\n  &x b\n", "&x !t a: b\n", "!t &x a: b\n",
    };
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Feed, PlainContentQuoteIsNeverTracked) {
    /* catch 85 (the nightly's run 38359507422): the scan opened quote
     * state on a quote byte after any indicator char — "A!'- %YAML" is
     * a PLAIN whose apostrophe is content, but the phantom quote state
     * suppressed the "--- |" fold and the later cut orphaned the
     * "%YAML" directive from its "---", shifting the document-start
     * mark by a line. Quotes now open only at a WORD start; a word
     * that began with an indicator still admits a quoted node after
     * it ("&a 'x'", "- 'x'"). */
    /* %Y-AML: a valid directive name (catch 115's law rejects
     * %Y'AML -- the apostrophe ends the name and is no blank --
     * matching libyaml) */
    const char* y = "A!'- %YAML 0.2\n--- |\n!e-2.0\n...\n%Y-AML 1.2\n---\n# Empty\n...\n";
    YeptrisRecorder whole = yeptris_recorder_new();
    ASSERT_NE(whole, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(whole, y, strlen(y), 1), YEPTRIS_OK);
    size_t nw = 0;
    yeptris_recorder_records(whole, &nw);
    YeptrisRecorder ch = yeptris_recorder_new();
    ASSERT_NE(ch, nullptr);
    size_t half = strlen(y) / 2;
    ASSERT_EQ(yeptris_recorder_feed(ch, y, half, 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(ch, y + half, strlen(y) - half, 1), YEPTRIS_OK);
    size_t nc = 0;
    yeptris_recorder_records(ch, &nc);
    EXPECT_EQ(nw, nc);
    yeptris_recorder_free(whole);
    yeptris_recorder_free(ch);
    /* a quote after an indicator-led word is still tracked */
    const char* q = "&a 'x\n y'\n---\nz: 1\n";
    YeptrisRecorder w2 = yeptris_recorder_new();
    ASSERT_NE(w2, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(w2, q, strlen(q), 1), YEPTRIS_OK);
    size_t n2 = 0;
    const YeptrisEventRecord* r2 = yeptris_recorder_records(w2, &n2);
    int folded = 0;
    for (size_t i = 0; i < n2; i++) {
        if (r2[i].type == YEPTRIS_EV_SCALAR && r2[i].style == 2 /* single-quoted */) {
            folded = 1;
        }
    }
    EXPECT_EQ(folded, 1);
    yeptris_recorder_free(w2);
}

TEST(Feed, FlowAdjacentQuoteIsTracked) {
    /* catch 86 (the nightly's run 38366643713): the word-start quote
     * rule armed tok_start only across spaces, so the quote in
     * "{\"O\" ..." — adjacent to the '{' with no space — went
     * untracked: the scan counted the ']' inside the quoted scalar as
     * closing the flow, cut at a '---' that the engine never saw
     * outside the quote, and the chunked feed died on an unterminated
     * quoted scalar the whole parse had closed. Flow separators now
     * re-arm tok_start immediately. */
    const char* y = "{\"a ]\": 1}\n---\nk: v\n";
    YeptrisRecorder whole = yeptris_recorder_new();
    ASSERT_NE(whole, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(whole, y, strlen(y), 1), YEPTRIS_OK);
    size_t nw = 0;
    yeptris_recorder_records(whole, &nw);
    EXPECT_GT(nw, 4u); /* both docs parsed */
    YeptrisRecorder ch = yeptris_recorder_new();
    ASSERT_NE(ch, nullptr);
    size_t half = strlen(y) / 2;
    ASSERT_EQ(yeptris_recorder_feed(ch, y, half, 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(ch, y + half, strlen(y) - half, 1), YEPTRIS_OK);
    size_t nc = 0;
    yeptris_recorder_records(ch, &nc);
    EXPECT_EQ(nw, nc);
    yeptris_recorder_free(whole);
    yeptris_recorder_free(ch);
}

TEST(Emit, ExplicitPairValueKeepsItsAnchor) {
    /* catch 87 (the nightly's run 38371134997): the block map's
     * explicit-key arm wrote "? key" then ": " and emitted the value
     * directly — skipping the simple arm's emit_props_tail + fresh
     * line for a nested block collection. An anchored map value lost
     * its anchor (or, once the props call went in, glued it to the
     * first key: "&basename"), and a later alias emitted a dangling
     * reference the re-parse rejected. */
    const char* y = "? k: &base\n   n: m\nz: *base\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    yeptris_document_free(doc);
    st = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st);
    EXPECT_NE(doc2, nullptr) << s1;
    if (doc2 != NULL) {
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
        free(s2);
        yeptris_document_free(doc2);
    }
    /* the anchor must appear in the output */
    EXPECT_NE(strstr(s1, "&base"), nullptr) << s1;
    free(s1);
}

TEST(Parse, LeadingBomContentRidesQuoted) {
    /* the nightly's run 38258674337 ("\xff\xfe\xff\xfe:\x00" — a
     * UTF-16LE double-BOM transcodes to a CONTENT U+FEFF as a plain
     * key): the plain-safety predicate let a LEADING U+FEFF ride raw —
     * the re-parse consumed it as a document BOM and the key became
     * empty, every round shedding it. Only its escape ("\uFEFF") is
     * byte-stable; mid-token BOMs ride plain. */
    const char* y = "\xef\xbb\xbf: v\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, FlowPlainsQuoteSeparators) {
    /* the nightly's run 38255134508 ("! &a\n? ~2: &)J  :(((( 6e"):
     * the flow-rendered pair's VALUE carried ": " — a second mapping
     * separator inside one flow entry ("{a: b : c}" dies at the
     * second ':' per the completed-pair law, catch 60). The gate
     * gains ':' and its explicit-key twin '?'. */
    const char* y = "! &a\n? ~2: &)J  :(((( 6e";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, FlowPlainsQuoteAnchorIndicators) {
    /* the nightly's run 38250474732 ("! &a\n? ~2: &)J  :(((( &e"):
     * the explicit key's nested pair rendered FLOW and its value
     * "&)J :(((( &e" rode PLAIN — the '&' opened an anchor scan on
     * ')' and the re-parse died ("did not find expected alphabetic or
     * numeric character while scanning an anchor"). The flow-context
     * DQ gate gains '&' and its alias twin '*'. The suite's M2N8
     * ("- ? : x" must parse) is untouched — the PARSE side keeps the
     * form (the suite outranks Psych here). */
    const char* y = "! &a\n? ~2: &)J  :(((( &e";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, PropsLineUnderExplicitKeyRejects) {
    /* the nightly's run 38207965687 ("? &a\n&F\n: *a"): a props-only
     * line continuing an explicit '?' key — the key would span lines
     * waiting for a ':' that its own props absorb, and the absorption
     * DROPPED the key's anchor so the emission wrote an alias to an
     * anchor that no longer existed. libyaml rejects the shape
     * ("could not find expected ':' while scanning a simple key");
     * we match. */
    const char* bad[] = {"? &a\n&F\n: *a", "? &e\n! &e\n: v\n", "? &e\n!!t\n: v\n",
                         "- &a\n  ? &e\n  ! &e\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        yeptris_document_free(doc);
    }
    /* the legal explicit-key shapes ride */
    const char* ok[] = {"? &a\n: *a\n", "? &a\n  b\n: v\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, AnchoredKeyCountsItsAnchorName) {
    /* the nightly's run 38206305189: the written-token estimate
     * counted the key's tag (catch 63) but NOT its anchor — and
     * anchor names carry interior colons (Y2GN), so a ~1700-byte
     * name rode a 2-byte key past the re-parse's 1024 law and the
     * emission never re-parsed. The anchor's written length now
     * counts; over-limit anchored keys ride the explicit form. */
    char y[1200];
    {
        size_t o = 0;
        y[o++] = '&';
        y[o++] = 'a';
        for (int i = 0; i < 1100; i++) {
            y[o++] = ':';
        }
        y[o++] = ' ';
        y[o++] = 'k';
        y[o++] = ':';
        y[o++] = ' ';
        y[o++] = 'v';
        y[o] = '\0';
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    EXPECT_EQ(s1[0], '?') << s1; /* the explicit form */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, AnchoredColonBeforeFlowOpensTheImplicitNullKey) {
    /* the nightly's round 29 (yeptris#700, crash-47eb4054): "&k2:
     * [1,\n2]" — libyaml ACCEPTS the shape (the anchor names the
     * implicit-null KEY, the flow is the value), so the riding-colon
     * law (2SXE) must yield exactly where its result is observable
     * in the differential: a name ending at a riding colon whose
     * follower is a flow collection un-consumes the colon. The
     * plain-led twins keep riding (libyaml rejects those: "&a: key:
     * v" is 2SXE, "&a: value" / W5VH's value position — suite-VALID,
     * ledgered). */
    const char* y = "&k2: [1, 2]";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    ASSERT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
    ASSERT_EQ(yeptris_node_map_count(root), 1u);
    YeptrisNode key = nullptr, value = nullptr;
    ASSERT_EQ(yeptris_node_map_at(root, 0, &key, &value), YEPTRIS_OK);
    /* the KEY is the implicit null carrying the anchor, colon-free */
    EXPECT_EQ(yeptris_node_kind(key), YEPTRIS_NODE_SCALAR);
    EXPECT_EQ(val(key), "");
    size_t alen = 0;
    const char* aname = yeptris_node_anchor(key, &alen);
    ASSERT_NE(aname, nullptr);
    EXPECT_EQ(std::string(aname, alen), "k2");
    /* the VALUE is the flow sequence, unanchored */
    ASSERT_EQ(yeptris_node_kind(value), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(value), 2u);
    EXPECT_EQ(val(yeptris_node_seq_at(value, 0)), "1");
    EXPECT_EQ(val(yeptris_node_seq_at(value, 1)), "2");
    yeptris_document_free(doc);

    /* the empty flow mapping twin (an INDENTED close — the col-0
     * close rides the same floor law as the col-0 continuation) */
    const char* e = "&k2: {\n  }";
    YeptrisDocument doc2 = yeptris_parse(e, strlen(e), &st);
    ASSERT_NE(doc2, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root2 = yeptris_document_root(doc2, 0);
    ASSERT_EQ(yeptris_node_kind(root2), YEPTRIS_NODE_MAPPING);
    YeptrisNode k2 = nullptr, v2 = nullptr;
    ASSERT_EQ(yeptris_node_map_at(root2, 0, &k2, &v2), YEPTRIS_OK);
    aname = yeptris_node_anchor(k2, &alen);
    ASSERT_NE(aname, nullptr);
    EXPECT_EQ(std::string(aname, alen), "k2");
    EXPECT_EQ(yeptris_node_kind(v2), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(yeptris_node_map_count(v2), 0u);
    yeptris_document_free(doc2);

    /* an INDENTED continuation parses (the flow floor holds) */
    const char* ind = "&k2: [1,\n 2]";
    YeptrisDocument doc3 = yeptris_parse(ind, strlen(ind), &st);
    ASSERT_NE(doc3, nullptr) << yeptris_last_error(NULL, NULL);
    yeptris_document_free(doc3);
    /* the col-0 continuation rides the ledgered 9C9N floor law —
     * the anchored twin rejects exactly like its unanchored one */
    const char* flat = "&k2: [1,\n2]";
    YeptrisDocument doc4 = yeptris_parse(flat, strlen(flat), &st);
    EXPECT_EQ(doc4, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    yeptris_document_free(doc4);
}

TEST(Parse, AnchoredColonBeforeBlockHeaderOpensTheImplicitNullKey) {
    /* the block-header twin of the flow law (the nightly's round 31,
     * crash-4cbeede1): "&kk: |" — libyaml ACCEPTS, the anchor names
     * the implicit-null KEY (truncated at the riding colon) and the
     * block scalar is the value; before the yield the colon rode onto
     * the name ("kk:") and the map lost the pair's value event. */
    const char* y = "&kk: |\n      &tirelue9\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    ASSERT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
    ASSERT_EQ(yeptris_node_map_count(root), 1u);
    YeptrisNode key = nullptr, value = nullptr;
    ASSERT_EQ(yeptris_node_map_at(root, 0, &key, &value), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_kind(key), YEPTRIS_NODE_SCALAR);
    EXPECT_EQ(val(key), "");
    size_t alen = 0;
    const char* aname = yeptris_node_anchor(key, &alen);
    ASSERT_NE(aname, nullptr);
    EXPECT_EQ(std::string(aname, alen), "kk");
    /* the VALUE is the literal block scalar, clip-chomped */
    ASSERT_EQ(yeptris_node_kind(value), YEPTRIS_NODE_SCALAR);
    EXPECT_EQ(yeptris_node_style(value), YEPTRIS_STYLE_LITERAL);
    EXPECT_EQ(val(value), "&tirelue9\n"); /* clip keeps the one break */
    yeptris_document_free(doc);

    /* the folded-header twin yields the same law */
    const char* f = "&kf: >\n      val\n";
    YeptrisDocument doc2 = yeptris_parse(f, strlen(f), &st);
    ASSERT_NE(doc2, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root2 = yeptris_document_root(doc2, 0);
    ASSERT_EQ(yeptris_node_kind(root2), YEPTRIS_NODE_MAPPING);
    YeptrisNode k2 = nullptr, v2 = nullptr;
    ASSERT_EQ(yeptris_node_map_at(root2, 0, &k2, &v2), YEPTRIS_OK);
    aname = yeptris_node_anchor(k2, &alen);
    ASSERT_NE(aname, nullptr);
    EXPECT_EQ(std::string(aname, alen), "kf");
    EXPECT_EQ(yeptris_node_style(v2), YEPTRIS_STYLE_FOLDED);
    EXPECT_EQ(val(v2), "val\n");
    yeptris_document_free(doc2);
}

TEST(Parse, AnchoredColonRidingSurvivesTheFlowLaw) {
    /* the riding law's own shapes are untouched by the flow-follower
     * un-consume: plain-led followers keep the colon in the name */
    struct {
        const char* y;
        const char* anchor;
    } rides[] = {
        {"&a: key: v", "a:"},   /* 2SXE: the colon rides onto the key */
        {"&a: value", "a:"},    /* plain-led root scalar */
        {"a: &b: c", "b:"},     /* W5VH's value position */
        {"&a::: k: v", "a:::"}, /* a colon RUN rides whole */
    };
    for (const auto& r : rides) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(r.y, strlen(r.y), &st);
        ASSERT_NE(doc, nullptr) << r.y << ": " << yeptris_last_error(NULL, NULL);
        /* walk to the anchored node: root, its first pair's key or
         * value — the anchor must carry the FULL riding name */
        bool found = false;
        std::string seen;
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        if (yeptris_node_kind(root) == YEPTRIS_NODE_SCALAR) {
            size_t l = 0;
            const char* a = yeptris_node_anchor(root, &l);
            if (a != nullptr) {
                seen.assign(a, l);
                found = seen == r.anchor;
            }
        } else if (yeptris_node_kind(root) == YEPTRIS_NODE_MAPPING) {
            for (size_t i = 0; i < yeptris_node_map_count(root) && !found; i++) {
                YeptrisNode k = nullptr, v = nullptr;
                if (yeptris_node_map_at(root, i, &k, &v) != YEPTRIS_OK) {
                    continue;
                }
                size_t l = 0;
                const char* a = yeptris_node_anchor(k, &l);
                if (a != nullptr) {
                    seen.assign(a, l);
                    found = seen == r.anchor;
                }
                if (!found && v != nullptr) {
                    a = yeptris_node_anchor(v, &l);
                    if (a != nullptr) {
                        seen.assign(a, l);
                        found = seen == r.anchor;
                    }
                }
            }
        }
        EXPECT_TRUE(found) << r.y << ": anchor '" << r.anchor << "' not found (saw '" << seen
                           << "')";
        yeptris_document_free(doc);
    }
    /* the props-led follower law (the r228 nightly) splits the pair:
     * "&va2: &node2" un-consumes the riding colon (the crossed
     * &node2 run is the VALUE's own property), so each node keeps
     * one anchor — libyaml's reading; the 4JVG two-anchors-on-ONE-
     * node error no longer applies to the pair split */
    const char* d = "top5:\n  &va2: &node2 # comment\n  key2: two";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(d, strlen(d), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    bool split_ok = false;
    YeptrisNode top5 = yeptris_document_root(doc, 0);
    if (top5 != nullptr && yeptris_node_kind(top5) == YEPTRIS_NODE_MAPPING) {
        for (size_t i = 0; i < yeptris_node_map_count(top5) && !split_ok; i++) {
            YeptrisNode k = nullptr, v = nullptr;
            if (yeptris_node_map_at(top5, i, &k, &v) != YEPTRIS_OK || v == nullptr ||
                yeptris_node_kind(v) != YEPTRIS_NODE_MAPPING) {
                continue;
            }
            /* top5's value: pair 0 is (empty key anchored va2) ->
             * (empty value anchored node2) — libyaml's byte-exact
             * reading */
            for (size_t j = 0; j < yeptris_node_map_count(v) && !split_ok; j++) {
                YeptrisNode k2 = nullptr, v2 = nullptr;
                if (yeptris_node_map_at(v, j, &k2, &v2) != YEPTRIS_OK) {
                    continue;
                }
                size_t lk = 0, lv = 0;
                const char* ak = k2 ? yeptris_node_anchor(k2, &lk) : nullptr;
                const char* av = v2 ? yeptris_node_anchor(v2, &lv) : nullptr;
                if (ak != nullptr && lk == 3 && memcmp(ak, "va2", 3) == 0 && av != nullptr &&
                    lv == 5 && memcmp(av, "node2", 5) == 0) {
                    split_ok = true;
                }
            }
        }
    }
    EXPECT_TRUE(split_ok) << "&va2: &node2 anchors must split across the pair";
    yeptris_document_free(doc);
}

TEST(Parse, MidTokenHashIsContentInPropLines) {
    /* the nightly's run 38204470906 ("  ? e\n  ? &e ?#"): the props-
     * line classifier treated a MID-TOKEN '#' as a comment — "&a ?#:"
     * scanned as props+comment (only_props) and failed, while the
     * same plain parses fine unanchored ("?# : v"). '#' opens a
     * comment only after a blank; mid-token it is content (libyaml
     * accepts "&a ?#:" as {a: "?#"} shapes). The emit re-spelled the
     * explicit key as "&a ?#:" — a form our own parser then rejected.
     */
    const char* ok[] = {"&a ?#: v\n", "e:\n&a ?#x:\n", "e:\n&a x#:\n", "?#:\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
    /* a '#' after a blank is still a comment: props-only lines keep
     * their law (the S2900 family regression guard) */
    const char* bad[] = {"k: &x\n!!map\na: b\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, DeepAnchoredPendingRidesTheEngine) {
    /* the nightly's run 38202382251 ("4:\n4: r\n5:\n &5\n 5: e"): an
     * anchored pending BELOW the root frame dropped its pairs at EOF —
     * the tree lost the anchored map and every round shed bytes. The
     * deferral only flushes at depth 1; deeper anchored pendings now
     * bail to the engine, which resolves them. The depth-1 anchored
     * shape keeps the fused path. */
    const char* y = "4:\n4: r\n5:\n &5\n 5: e";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_map_count(root), 3u) << "the anchored map must survive";
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
    /* the depth-1 anchored pending keeps the fused path */
    const char* y2 = "b: &5\n  c: d\n";
    YeptrisStatus st3 = YEPTRIS_OK;
    YeptrisDocument doc3 = yeptris_parse(y2, strlen(y2), &st3);
    ASSERT_NE(doc3, nullptr);
    YeptrisNode root3 = yeptris_document_root(doc3, 0);
    ASSERT_NE(root3, nullptr);
    YeptrisNode k = NULL, v = NULL;
    ASSERT_EQ(yeptris_node_map_at(root3, 0, &k, &v), 0);
    EXPECT_NE(v, nullptr);
    yeptris_document_free(doc3);
}

TEST(Parse, TaggedEmptyKeyRidesTheExplicitForm) {
    /* the nightly's run 38200627503: the written-token estimate
     * EARLY-RETURNED on an empty key value, before the tag arm — a
     * TAGGED EMPTY key wrote ~2300 bytes of escaped tag as a simple
     * key and the emission died at the re-parse's 1024 law. The tag
     * arm must run for empty keys too. */
    char y[512]; /* "!<400 underscores> : v" — a TAGGED EMPTY key */
    {
        size_t o = 0;
        y[o++] = '!';
        y[o++] = '!';
        y[o++] = 'm';
        y[o++] = 'a';
        y[o++] = 'p';
        for (int i = 0; i < 400; i++) {
            y[o++] = '_';
        }
        y[o++] = ' ';
        y[o++] = ':';
        y[o++] = ' ';
        y[o++] = 'v';
        y[o] = '\0';
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    EXPECT_EQ(s1[0], '?') << s1; /* the explicit form */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, MultilineTaggedBlockKeyRidesSimple) {
    /* the nightly's run 38181819580 (":\n! |\n r\n:"): the clip-chomp
     * twin of catch 64's key — its content keeps the trailing break,
     * so the style chooser demotes it to QUOTED even in the explicit
     * path (as_key), and promoting it would UNSTABILIZE the emission
     * (round two parses a quoted style and rides simple). Only
     * SINGLE-LINE tagged block keys keep the block form; the
     * multiline ones ride simple in both rounds, stably. */
    const char* y = ":\n! |\n r\n:";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    EXPECT_EQ(strstr(s1, "? "), (char*)NULL) << s1; /* the simple form */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, TaggedBlockKeyRidesTheExplicitForm) {
    /* the nightly's run 38177622733 (":\n! |-\n r\n:"): a TAGGED
     * literal block keeps the block form in sc_route even single-line
     * (the #290 law), so as a map KEY its value separator glued onto
     * the block's CONTENT line (colons are data there) — the re-parse
     * read a different tree and every round shed bytes. Such keys ride
     * the explicit form, which keeps the block form too — both rounds
     * agree. Untagged/empty block styles demote to quoted/plain and
     * ride simple stably (the suite's 5WE3). */
    const char* y = ":\n! |-\n r\n:";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
    /* the props-emit-once law, explicit-key side: the key's tag rode
     * "? " AND the node's own header — "? !\n  ! |-..." */
    const char* y2 = "a: !x |\n  k\n: v\n";
    YeptrisStatus st3 = YEPTRIS_OK;
    YeptrisDocument doc3 = yeptris_parse(y2, strlen(y2), &st3);
    ASSERT_NE(doc3, nullptr);
    size_t l3 = 0;
    char* s3 = yeptris_serialize(doc3, &l3);
    ASSERT_NE(s3, nullptr);
    int tags = 0;
    for (size_t i = 0; i + 2 < l3; i++) {
        if (memcmp(s3 + i, "!x", 2) == 0) {
            tags++;
        }
    }
    EXPECT_EQ(tags, 1) << s3;
    free(s3);
    yeptris_document_free(doc3);
}

TEST(Parse, TaggedKeyRidesTheExplicitFormWhenEscapedOverLimit) {
    /* the nightly's run 38176016091: a key carrying a ~975-byte tag
     * whose raw bytes escape as %XX (wr_tag_uri escapes even '_') —
     * the written token inflated past 1024 and the emission never
     * re-parsed ("simple key exceeds 1024"). The written-token law
     * counts the TAG too; an over-limit tagged key rides the explicit
     * form. A short-tagged key stays simple. */
    {
        std::string y = "!!map";
        y.append(340, '_');  /* escapes to 1020 tag bytes written */
        y.append(" k: v\n"); /* the tag rides the KEY, as in the crasher */
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr);
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr);
        EXPECT_EQ(s1[0], '?') << s1; /* the explicit form */
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
    {
        /* props BEFORE the key line-start tag the key itself */
        const char* y = "!!map k: v\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr);
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr);
        EXPECT_EQ(s1[0], '!') << s1; /* still the simple form */
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, FlowPairValueColonRejects) {
    /* the nightly's run 38168927841 (":\n!\n? [s: 2:]\n: -"): the
     * engine accepted "[s: 2:]" and nested a second single-pair
     * wrapper inside the first pair's VALUE slot — unbalanced events,
     * the DOM silently dropped the "2". libyaml rejects every
     * completed-pair-plus-colon shape; the legal multi-pair and
     * trailing-comma shapes must keep parsing. */
    const char* bad[] = {"[s: 2:]",     "[a: b: c]", "[s: : v]",
                         "[s: [b]: c]", "[s: 2\n:]", "[a\n: b: c]"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        yeptris_document_free(doc);
    }
    const char* good[] = {"[a: b, c: d]", "[s: , x]", "[s:]", "{a: b}", "[a: b]"};
    for (const char* y : good) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, NestedBlockCollectionRidesFlowEmit) {
    /* a block-styled collection placed inside a flow member (the
     * mutation API builds this freely) must render FLOW — its block
     * dash is not node content inside brackets. The pre-fix emit
     * wrote "- " under "[" and the output never re-parsed. */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse("[a]", 3, &st);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    YeptrisNode child = yeptris_node_new_sequence(doc);
    ASSERT_NE(child, nullptr);
    YeptrisNode scalar = yeptris_node_new_scalar(doc, "b", 1, YEPTRIS_STYLE_PLAIN);
    ASSERT_NE(scalar, nullptr);
    ASSERT_EQ(yeptris_node_seq_add(child, scalar), 0);
    ASSERT_EQ(yeptris_node_seq_add(root, child), 0);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    int has_member = 0;
    for (size_t i = 0; i + 3 < l1; i++) {
        if (memcmp(s1 + i, "[b]", 3) == 0) {
            has_member = 1;
        }
    }
    EXPECT_EQ(has_member, 1) << s1;
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, RootPropsEmitOnce) {
    /* the nightly's run 38167237445 ("! &a\n  ? &e)J  !((( &e..."):
     * the root-collection props rode their own leading line AND the
     * empty collection re-emitted them inline — "! &a\n! &a {}" —
     * and every round shed a line. The catch-56 law, root side: an
     * empty propertied collection takes the inline empty-form. */
    /* The original "? &e)J  !((( &e" line carried a second anchor,
     * which the suite's 4JVG makes an error (catch 156); the surviving
     * line keeps the tagged/anchored empty key that the root props
     * must not double-emit. */
    const char* y = "! &a\n  ? &e)J\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    int anchors = 0;
    for (size_t i = 0; i + 2 < l1; i++) {
        if (memcmp(s1 + i, "&a", 2) == 0) {
            anchors++;
        }
    }
    EXPECT_EQ(anchors, 1) << s1;
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, RootDedentBelowRootIndentIsSecondRoot) {
    /* corrected law (catch 39, run 38115641999, " k2: v2\nk1: v\n
     * k2: v2"): a line that DEDENTS below a root map's own column is a
     * SECOND ROOT without "---" — an error in libyaml ("did not find
     * expected <document start>"), Psych's load_stream, and the 1.2
     * grammar; Psych.load only "accepts" because it stops reading at
     * the first document end. The earlier catch-31 tolerance (flat
     * siblings) diverged from every reference and made the engine and
     * runner disagree (the runner flat, the engine nested). Both
     * routes now reject; the suite has no case pinning the shape. */
    const char* ins[] = {" k2: v2\nk1: v\n k2: v2", /* the catch */
                         " k2: v2\nk1: v\n k2: v2\n",
                         " i1ak: ?o\nfr: ?ff\n", /* catch 31 */
                         " a: x\nb: y\n",
                         "  k: v\nj: w\n",
                         " a:\nb: 2\n",  /* pending key */
                         " a: 1\n- b\n", /* dash line */
                         " a: 1\nb",     /* bare scalar */
                         " - a\n- b\n"}; /* seq variant */
    for (const char* y : ins) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        int ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                                 &out, &olen);
        EXPECT_NE(ms, 0) << y; /* parseable-implies-marshalable, both ways */
        free(out);
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    /* the LEGAL neighbors stay accepted: same-column siblings (with a
     * comment between), markers after root content, nesting */
    const char* ok[] = {" a: 1\n b: 2\n", " a: 1\n# c\n b: 2\n", " a: 1\n--- b\n",
                        " a: 1\n...\n",   " - a\n - b\n",        "a:\n  b: 1\nc: 2\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, NullFlowSeqItemEmitsTilde) {
    /* the nightly fuzz_roundtrip re-parse trap (2026-10-11, run
     * 38106246351, "? - \n  - 2002-07-*2Yon"): a null first item in a
     * FLOW sequence emitted as nothing — "[, x]", which libyaml and
     * Psych alike reject ("did not find expected node content"). The
     * flow-seq item position now rides '~'. */
    const char* y = "? - \n  - 2002-07-*2Yon\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    int tilde_first = 0;
    for (size_t i = 0; i + 2 <= l1; i++) {
        if (memcmp(s1 + i, "[~", 2) == 0) {
            tilde_first = 1;
            break;
        }
    }
    EXPECT_TRUE(tilde_first) << s1;
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0);
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, FlowPlainQuotesAndEscapesTakeTheQuotedRoute) {
    /* the nightly fuzz_roundtrip re-parse trap (2026-10-11, run
     * 38107485738, "? !str a\"\u1: -,,..."): a plain scalar carrying
     * '"' and '\' rode plain INSIDE a flow map, where the bytes flip
     * the scanner into quoted/escape mode ("unterminated quoted
     * scalar"). The catch-25 flow gate now covers them. */
    const char* y = "? !str a\"\\u1: -,,,,,,,,,:0tr!st\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
    ASSERT_NE(doc2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc2, &l2);
    EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0);
    free(s2);
    yeptris_document_free(doc2);
    free(s1);
    yeptris_document_free(doc);
}

TEST(Parse, PlainPrefixDocumentMarkersQuote) {
    /* the nightly fuzz_roundtrip re-parse trap (2026-10-11, run
     * 38109609214, "--- --- >\nlfoo ]..."): a multi-line plain whose
     * folded value STARTS with "--- " emitted plain — at line start it
     * re-reads as a document marker. The bare-marker check now covers
     * the prefix forms ("--- x", "... x"); libyaml quotes both. */
    const char* ins[] = {"--- --- >\nlfoo ]\nin>\na  ]\nine3\n", "---\na: --- x\n", "k: ... x\n"};
    for (const char* y : ins) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, ChainedSameColumnPendingsKeepTheTree) {
    /* the nightly fuzz_roundtrip byte-instability trap (2026-10-11,
     * run 38110714729, "a:\na:\n  b:\n  f: g\nh: i:Q\n i"): a chained
     * same-column pending ("a:" then "a:") whose container carries
     * valued pairs corrupted the runner's frame mapping — the OPEN'd
     * map swallowed the second key as the first pair's value
     * ("a: a"). The runner now bails the shape to the engine, whose
     * tree is byte-identical to the input. */
    const char* ins[] = {"a:\na:\n  b: c\nh: v\n", "x:\na:\n  b: c\nh: v\n",
                         "a:\na:\n  b:\n  f: g\nh: i:Q\n i\n"};
    for (const char* y : ins) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        /* the tree round-trips: the second serialization is byte-equal
         * after the first normalizes the multiline plain */
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, EmptyKeyLineIsNotAValue) {
    /* the nightly fuzz_roundtrip byte-instability trap (2026-10-09,
     * run 38001436710, input "- &a\n :"): a ':'-led (empty-key) line
     * arriving as following-lines VALUE content was accepted and each
     * serialize round drifted. libyaml errors on every form of this
     * family ("did not find expected key"); the legitimate empty-key
     * document forms (root ': v', '? :') do NOT pass through the
     * following-lines arm and are unchanged. */
    const char* bad[] = {"- &a\n :", "&a\n :", "- &a\n  : ", "- &b &a\n :", "a:\n  : v"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_NE(st, YEPTRIS_OK) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"? a\n: b"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, RunnerSeqItemPlainFirst) {
    /* the nightly fuzz_roundtrip marshal trap (2026-10-09, run
     * 38004241214, input "x:\n- ]\"#"): the fused runner's sequence
     * item capture accepted a plain item starting with ']' — parse
     * OK, marshal reject. Psych rejects every form. The item bail now
     * requires yep_plain_first_ok like the key/value sites. */
    const char* bad[] = {"x:\n- ]\"#", "- ]", "- ,x", "- }x", "- @x", "- `x"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_NE(st, YEPTRIS_OK) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    /* a plain item with an INTERIOR quote stays legal */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse("a: b\"c", 6, &st2);
    EXPECT_NE(doc2, nullptr);
    if (doc2 != NULL) {
        yeptris_document_free(doc2);
    }
}

TEST(Parse, NoncharactersEscapeInOutput) {
    /* the nightly fuzz_roundtrip re-parse trap (2026-10-10, run
     * 38012213661, input "[\"\\uFFFE\"]"): the printable validator
     * rejects raw U+FFFE/U+FFFF, but their \\u ESCAPES pass as input;
     * emitted raw, the document became un-re-parseable. The emitter
     * now re-escapes the pair (libyaml's own form). */
    const char* ins[] = {"[\"\\uFFFE\"]", "[\"\\uFFFF\"]", "\"\\uFFFE\""};
    for (const char* y : ins) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, MarshalHonorsTheEncodingGate) {
    /* the nightly fuzz_roundtrip marshal trap (2026-10-10, run
     * 38013837979, a UTF-16BE doc whose raw bytes contain "-s"):
     * the value-drain entry (marshal/visit/drain) fed RAW UTF-16/32
     * bytes to the engine while yeptris_parse accepted them via the
     * transcode front-end — parseable-implies-marshalable broken.
     * The drains now share the parse entry's encoding gate. */
    static const unsigned char bytes[] = {0xfe, 0xff, 0x36, 0x01, 0x75, 0x73, 0x3a,
                                          0x0a, 0x2d, 0x73, 0xff, 0xf6, 0x2c, 0x61};
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse((const char*)bytes, sizeof bytes, &st);
    ASSERT_NE(doc, nullptr);
    char* out = NULL;
    size_t olen = 0;
    YeptrisStatus ms = yeptris_marshal((const char*)bytes, sizeof bytes, YEPTRIS_SCHEMA_11_COMPAT,
                                       YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
    EXPECT_EQ(ms, YEPTRIS_OK) << "parseable input must be marshalable";
    EXPECT_GT(olen, 0u);
    yeptris_marshal_free(out);
    yeptris_document_free(doc);
}

TEST(Parse, LineEndDashIsAnIndicator) {
    /* the nightly fuzz_roundtrip byte-instability trap (2026-10-10,
     * run 38015183615, input "n:\n- -\t"): the runner's nested-dash
     * detection required a FOLLOWING blank byte, so a line-ending '-'
     * was captured as the plain scalar "-" — parse of the emitted
     * form then disagreed with parse of the input (tab-form [[nil]]
     * vs space-form [["-"]]). A dash at line end is an indicator;
     * both forms now parse [[nil]] like Psych and round-trip stable. */
    const char* ins[] = {"n:\n- -\t", "n:\n- -", "a:\n- -\t", "- -"};
    for (const char* y : ins) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, DocEndMarkerOwnsItsLine) {
    /* the nightly fuzz_roundtrip marshal trap (2026-10-10, run
     * 38016589629, "a: b\n... vi an :  }"): the fused runners had no
     * document-marker law — a '...' line carrying content was
     * swallowed as a plain pair while the engine (and Psych) reject.
     * Both runners now hand marker lines to the engine. */
    const char* bad[] = {"a: b\n... vi an :  }\n", "Map&nopine: Doals\n... vi an :  }\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_NE(st, YEPTRIS_OK) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"a: b\n...\n", "a: b\n... \n", "Map&nopine: Doals\n"};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        char* out = NULL;
        size_t olen = 0;
        YeptrisStatus ms = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT,
                                           YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
        EXPECT_EQ(ms, YEPTRIS_OK) << y;
        yeptris_marshal_free(out);
        yeptris_document_free(doc);
    }
}

TEST(Parse, FlatRunKeyPlainFirst) {
    /* the nightly fuzz_roundtrip marshal trap (2026-10-10, run
     * 38018116500, "<: .ba\n]ge: 21"): the flat-run's line-head bail
     * listed '[' but never enforced plain-first — a ']' sibling key
     * was captured (parse OK) while the marshal rejected. Psych
     * rejects the family. */
    const char* bad[] = {"<: .ba\n]ge: 21\n", "]ge: 21\n", "a:\n  ]ge: 21\n", "k: ,v\n"};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_NE(st, YEPTRIS_OK) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, UEscapesStayUnder10FFFF) {
    /* the nightly fuzz_roundtrip re-parse trap (2026-10-10, run
     * 38051533028, "\"\\UA66DA66D\""): an 8-digit \U escape can name
     * code points far past U+10FFFF — parse accepted an unencodable
     * one and the emitted bytes never re-parsed. Psych rejects above
     * the boundary; U+10FFFF itself accepts. */
    const char* bad[] = {"\"\\UA66DA66D\"", "\"\\U00110000\""};
    for (const char* y : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << y;
        EXPECT_NE(st, YEPTRIS_OK) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    const char* ok[] = {"\"\\U0010FFFF\"", "\"\\U0001F600\""};
    for (const char* y : ok) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << y;
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st2);
        ASSERT_NE(doc2, nullptr) << y << " -> " << s1;
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << y;
        free(s2);
        yeptris_document_free(doc2);
        free(s1);
        yeptris_document_free(doc);
    }
}

TEST(Parse, ScalarRoot) {
    const char* y = "hello";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    ASSERT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(yeptris_document_count(doc), 1u);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_SCALAR);
    EXPECT_EQ(val(root), "hello");
    EXPECT_EQ(yeptris_node_style(root), YEPTRIS_STYLE_PLAIN);
    yeptris_document_free(doc);
}

TEST(Parse, BlockMapping) {
    const char* y = "name: yeptris\nlang: c\nfast: true";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(yeptris_node_map_count(root), 3u);
    EXPECT_EQ(map_str(root, "name"), "yeptris");
    EXPECT_EQ(map_str(root, "lang"), "c");
    EXPECT_EQ(map_str(root, "fast"), "true");
    yeptris_document_free(doc);
}

TEST(Parse, NestedBlock) {
    const char* y = "outer:\n"
                    "  middle:\n"
                    "    inner: 1\n"
                    "  sibling: 2\n"
                    "after: 3\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_map_count(root), 2u);
    YeptrisNode outer = yeptris_node_map_get(root, "outer", 5);
    ASSERT_NE(outer, nullptr);
    EXPECT_EQ(yeptris_node_kind(outer), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(map_str(root, "after"), "3");
    YeptrisNode middle = yeptris_node_map_get(outer, "middle", 6);
    ASSERT_NE(middle, nullptr);
    EXPECT_EQ(map_str(middle, "inner"), "1");
    EXPECT_EQ(map_str(outer, "sibling"), "2");
    yeptris_document_free(doc);
}

TEST(Parse, SequencesAndCompact) {
    const char* y = "- one\n"
                    "- two\n"
                    "-\n"
                    "  - nested\n"
                    "  - items\n"
                    "- key: value\n"
                    "  k2: v2\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(root), 4u);
    EXPECT_EQ(val(yeptris_node_seq_at(root, 0)), "one");
    EXPECT_EQ(val(yeptris_node_seq_at(root, 1)), "two");
    YeptrisNode nested = yeptris_node_seq_at(root, 2);
    ASSERT_NE(nested, nullptr);
    EXPECT_EQ(yeptris_node_kind(nested), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(nested), 2u);
    EXPECT_EQ(val(yeptris_node_seq_at(nested, 1)), "items");
    YeptrisNode compact = yeptris_node_seq_at(root, 3);
    ASSERT_NE(compact, nullptr);
    EXPECT_EQ(yeptris_node_kind(compact), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(map_str(compact, "key"), "value");
    EXPECT_EQ(map_str(compact, "k2"), "v2");
    yeptris_document_free(doc);
}

TEST(Parse, IndentlessSequenceValue) {
    const char* y = "key:\n"
                    "- a\n"
                    "- b\n"
                    "other: 1\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_map_count(root), 2u);
    YeptrisNode seq = yeptris_node_map_get(root, "key", 3);
    ASSERT_NE(seq, nullptr);
    EXPECT_EQ(yeptris_node_kind(seq), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(seq), 2u);
    EXPECT_EQ(val(yeptris_node_seq_at(seq, 0)), "a");
    EXPECT_EQ(map_str(root, "other"), "1");
    yeptris_document_free(doc);
}

TEST(Parse, FlowCollections) {
    const char* y = "list: [1, two, \"three\", [4, 5]]\n"
                    "map: {a: 1, b: [x, y], c: {d: 2}}\n"
                    "empty_list: []\n"
                    "empty_map: {}\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_map_count(root), 4u);

    YeptrisNode list = yeptris_node_map_get(root, "list", 4);
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(yeptris_node_kind(list), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(list), 4u);
    EXPECT_EQ(val(yeptris_node_seq_at(list, 0)), "1");
    EXPECT_EQ(val(yeptris_node_seq_at(list, 1)), "two");
    EXPECT_EQ(val(yeptris_node_seq_at(list, 2)), "three");
    YeptrisNode inner = yeptris_node_seq_at(list, 3);
    ASSERT_NE(inner, nullptr);
    EXPECT_EQ(yeptris_node_seq_count(inner), 2u);
    EXPECT_EQ(val(yeptris_node_seq_at(inner, 0)), "4");

    YeptrisNode map = yeptris_node_map_get(root, "map", 3);
    ASSERT_NE(map, nullptr);
    EXPECT_EQ(yeptris_node_kind(map), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(yeptris_node_map_count(map), 3u);
    EXPECT_EQ(map_str(map, "a"), "1");
    YeptrisNode bseq = yeptris_node_map_get(map, "b", 1);
    ASSERT_NE(bseq, nullptr);
    EXPECT_EQ(yeptris_node_seq_count(bseq), 2u);
    EXPECT_EQ(val(yeptris_node_seq_at(bseq, 1)), "y");
    YeptrisNode cmap = yeptris_node_map_get(map, "c", 1);
    ASSERT_NE(cmap, nullptr);
    EXPECT_EQ(map_str(cmap, "d"), "2");

    YeptrisNode el = yeptris_node_map_get(root, "empty_list", 10);
    ASSERT_NE(el, nullptr);
    EXPECT_EQ(yeptris_node_seq_count(el), 0u);
    YeptrisNode em = yeptris_node_map_get(root, "empty_map", 9);
    ASSERT_NE(em, nullptr);
    EXPECT_EQ(yeptris_node_map_count(em), 0u);
    yeptris_document_free(doc);
}

TEST(Parse, QuotedScalars) {
    const char* y = "single: 'it''s here'\n"
                    "double: \"line\\nbreak\\ttab\"\n"
                    "unicode: \"\\x41\\u00e9\"\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(map_str(root, "single"), "it's here");
    std::string d = map_str(root, "double");
    EXPECT_EQ(d, std::string("line\nbreak\ttab"));
    EXPECT_EQ(map_str(root, "unicode"), "Aé");
    yeptris_document_free(doc);
}

TEST(Parse, QuotedEscapedBreakCountsFollowingBreaks) {
    /* fuzz catch 145 (nightly 39391528633): after an escaped line break,
     * every following break is one newline. The continuation used to
     * swallow the escaped break, then fold the rest with the plain N-1
     * rule, dropping one break (libyaml/libfyaml: 4 breaks after the
     * escape -> 4 newlines, not 3). */
    const struct {
        const char* in;
        const char* want;
    } cases[] = {
        {"\"a\\\r\rb\"\n", "a\nb"},   {"\"a\\\r\r\rb\"\n", "a\n\nb"},
        {"\"a\\\r \rb\"\n", "a\nb"},  {"\"a\\\r  \r\rb\"\n", "a\n\nb"},
        {"\"a  \\\rb\"\n", "a  b"},   {"\"a\\\r\n\r\nb\"\n", "a\nb"},
        {"\"a\\\r\nb\"\n", "ab"},     {"\"a\\\n  b\"\n", "ab"},
        {"\"a\\\n  \nb\"\n", "a\nb"}, {"\"\r\n o\\\r\r\r\r\r:b\"\n", " o\n\n\n\n:b"},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.in, strlen(c.in), &st);
        ASSERT_NE(doc, nullptr) << c.in;
        EXPECT_EQ(val(yeptris_document_root(doc, 0)), c.want) << c.in;
        yeptris_document_free(doc);
    }
}

TEST(Parse, PlainMultilineFold) {
    const char* y = "key: this is\n"
                    "  a folded\n"
                    "  plain scalar\n"
                    "other: 1\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(map_str(root, "key"), "this is a folded plain scalar");
    EXPECT_EQ(map_str(root, "other"), "1");
    yeptris_document_free(doc);
}

TEST(Parse, BlockScalars) {
    const char* y = "lit: |\n"
                    "  line one\n"
                    "  line two\n"
                    "folded: >\n"
                    "  folds\n"
                    "  into one\n"
                    "strip: |-\n"
                    "  no newline\n"
                    "keep: |+\n"
                    "  keep\n"
                    "\n"
                    "\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(map_str(root, "lit"), "line one\nline two\n");
    EXPECT_EQ(map_str(root, "folded"), "folds into one\n");
    EXPECT_EQ(map_str(root, "strip"), "no newline");
    EXPECT_EQ(map_str(root, "keep"), "keep\n\n\n");
    yeptris_document_free(doc);
}

TEST(Parse, PlainStopSetsMatchRuntimeBuild) {
    /* the constants must equal what the old per-call build produced */
    unsigned char b[32], f[32];
    yep_stopset_clear(b);
    yep_stopset_add(b, '\n');
    yep_stopset_add(b, '\r');
    yep_stopset_add(b, ':');
    yep_stopset_add(b, '#');
    yep_stopset_clear(f);
    memcpy(f, b, 32);
    const unsigned char fs[5] = {',', '[', ']', '{', '}'};
    for (int i = 0; i < 5; i++) {
        yep_stopset_add(f, fs[i]);
    }
    yep_stopset ss;
    yep_stopset_init(&ss, b);
    EXPECT_EQ(0, memcmp(&yep_plain_stop_block, &ss, sizeof(ss)));
    yep_stopset_init(&ss, f);
    EXPECT_EQ(0, memcmp(&yep_plain_stop_flow, &ss, sizeof(ss)));

    /* the break set (\n/\r) — the engine's quote path shares it */
    unsigned char brk[32];
    yep_stopset_clear(brk);
    yep_stopset_add(brk, '\n');
    yep_stopset_add(brk, '\r');
    yep_stopset_init(&ss, brk);
    EXPECT_EQ(0, memcmp(&yep_break_stopset, &ss, sizeof(ss)));
}

namespace {
int ref_colon_terminates(const char* p, size_t len, size_t colon, int flow) {
    size_t next = colon + 1;
    if (next >= len) {
        return 1;
    }
    unsigned char c = (unsigned char)p[next];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        return 1;
    }
    if (flow && yep_ct_is(c, YEP_CT_FLOW_IND)) {
        return 1;
    }
    return 0;
}

/* The byte-loop scan_plain the SWAR tiny path must match span for span. */
yep_span scan_plain_reference(const char* p, size_t len, size_t pos, int flow) {
    const yep_stopset* stop = flow ? &yep_plain_stop_flow : &yep_plain_stop_block;
    yep_span s;
    s.start = (uint32_t)pos;
    s.end = (uint32_t)pos;
    s.term = YEP_TERM_EOF;
    size_t i = pos;
    while (i < len) {
        size_t at = i;
        while (at < len && !yep_stopset_test(stop->bitmap, (unsigned char)p[at])) {
            at++;
        }
        unsigned char c = (at < len) ? (unsigned char)p[at] : 0;
        if (at == len) {
            i = len;
            s.term = YEP_TERM_EOF;
            break;
        }
        if (c == '\n' || c == '\r') {
            i = at;
            s.term = YEP_TERM_EOL;
            break;
        }
        if (c == ':') {
            if (ref_colon_terminates(p, len, at, flow)) {
                i = at;
                s.term = YEP_TERM_COLON;
                break;
            }
            i = at + 1;
            continue;
        }
        if (c == '#') {
            if (at == s.start || (at > s.start && (p[at - 1] == ' ' || p[at - 1] == '\t'))) {
                i = at;
                s.term = YEP_TERM_COMMENT;
                break;
            }
            i = at + 1;
            continue;
        }
        i = at;
        s.term = YEP_TERM_FLOW;
        break;
    }
    size_t e = i;
    while (e > s.start && (p[e - 1] == ' ' || p[e - 1] == '\t')) {
        e--;
    }
    s.end = (uint32_t)e;
    return s;
}
} /* namespace */

TEST(Parse, ScanPlainSwarTinyMatchesByteReference) {
    uint64_t seed = 0x9E3779B9ull;
    auto next = [&seed]() {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return (uint32_t)(seed >> 33);
    };
    auto check = [&](const std::string& s, size_t pos, int flow) {
        yep_span got = yep_scan_plain(s.data(), s.size(), pos, flow);
        yep_span want = scan_plain_reference(s.data(), s.size(), pos, flow);
        ASSERT_EQ(got.start, want.start) << "pos=" << pos << " flow=" << flow << " s='" << s << "'";
        ASSERT_EQ(got.end, want.end) << "pos=" << pos << " flow=" << flow << " s='" << s << "'";
        ASSERT_EQ(got.term, want.term) << "pos=" << pos << " flow=" << flow << " s='" << s << "'";
    };
    /* exhaustive over a 4-char interaction core (colon/hash/space/lit),
     * lengths crossing the 8-byte word boundary, both stop sets */
    const std::string core = "a:#,";
    for (int flow = 0; flow <= 1; flow++) {
        for (uint32_t len = 0; len <= 24; len++) {
            uint64_t variants = 1ull << (2 * (len > 8 ? 8 : len));
            for (uint64_t v = 0; v < variants; v++) {
                std::string s;
                uint64_t bits = v;
                for (uint32_t j = 0; j < len; j++) {
                    s += core[bits & 3u];
                    bits >>= 2;
                    if (j == 7 && len > 8) {
                        s += core[(v >> 13) & 3u]; /* word-boundary flavors */
                    }
                }
                check(s, 0, flow);
            }
            /* random strings over the full member + filler alphabet */
            const std::string alphabet = "ab: #\n\t\r,[]{}X\x01\x7f";
            for (int r = 0; r < 300; r++) {
                std::string s;
                uint32_t n = 1 + next() % 100;
                for (uint32_t j = 0; j < n; j++) {
                    s += alphabet[next() % alphabet.size()];
                }
                size_t pos = (r % 3 == 0) ? (next() % s.size()) : 0;
                check(s, pos, flow);
            }
        }
    }
    /* directed spans: multi-hit words, mid-token '#', non-terminating ':' */
    check("aaaa:bbbb:cccc\nd", 0, 0);
    check("aaa#bbb: c", 0, 0);
    check("a:b:c ", 0, 0);
    check("k:  v ", 3, 0);
    check("a,b]c{d}e:f", 0, 1);
    check("x:a[b]c{d}e,f g", 1, 1);
    check("trailing spaces   ", 0, 0);
    check("a{b}c", 0, 0); /* flow members do not stop block scans */
}

TEST(Parse, NormBreakLeadsMatchRuntimeBuild) {
    /* the literal must equal what yep_stopset_init builds for {C2, E2}
     * (the Unicode break lead bytes) — a drift would silently skip the
     * NEL/LS/PS normalization on every parse */
    unsigned char b[32];
    yep_stopset_clear(b);
    yep_stopset_add(b, 0xC2);
    yep_stopset_add(b, 0xE2);
    yep_stopset ss;
    yep_stopset_init(&ss, b);
    EXPECT_EQ(0, memcmp(&yep_norm_break_leads, &ss, sizeof(ss)));
}

/* The r104 nightly's composition (crash-955b6f217c, the fuzz_diff
 * carry): PS-led plain fold runs plus an anchor whose name leaves
 * libyaml's charset. yeptris's side is DESIGNED behavior — the plain
 * fold algebra (n breaks fold to n-1 newlines, one to a space) and the
 * suite's ns-anchor-char law (a ':' rides an anchor name when its
 * follower is no separator; printable exotics stay in the name) — and
 * libyaml's twin is the documented 1.1-vs-1.2 divergence (Y2GN/2SXE/
 * W5VH): its [0-9A-Za-z_-] charset truncates at the ':', so
 * "&k::<WON>" names "k::<WON>" here while libyaml names "k" and reads
 * "::<WON>" as the plain's head. The differential arm classifies the
 * pair (test/fuzz/corpus/parse/anchor-charset-ps-crcr-additive-deep.bin
 * is the corpus seed). */
TEST(Parse, PlainFoldAlgebraPsLedRunsAndAnchorCharset) {
    struct {
        const char* y;
        const char* want;
    } cases[] = {
        {"a:(\xE2\x80\xA9\rb", "a:(\nb"},               /* PS+CR: 2 breaks -> n-1 */
        {"a:(\xE2\x80\xA9\xE2\x80\xA9\rb", "a:(\n\nb"}, /* 3 breaks -> n-1 = 2 */
        {"a:(\n\n\nb", "a:(\n\nb"},                     /* the LF twin (3 breaks): same algebra */
        {"a:(\xE2\x80\xA8\rb", "a:(\nb"},               /* the LS twin */
    };
    for (const auto& c : cases) {
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        ASSERT_NE(doc, nullptr) << "input=" << c.y << " err=" << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        size_t vl = 0;
        const char* v = yeptris_node_value(root, &vl);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(std::string(v, vl), std::string(c.want)) << c.y;
        yeptris_document_free(doc);
    }
    /* the artifact's head: the anchor carries the ':'-riding name (and
     * the printable exotic); the plain's leading PS+CR blank line folds
     * away and the PS+CR+CR run folds to n-1 = 2 newlines */
    {
        const char* y = "&k::(\xE2\x82\xA9\rj:(\xE2\x80\xA9\r\rT";
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << "err=" << yeptris_last_error(NULL, NULL);
        ASSERT_EQ(yeptris_document_count(doc), 1u);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        size_t al = 0;
        const char* a = yeptris_node_anchor(root, &al);
        ASSERT_NE(a, nullptr);
        EXPECT_EQ(std::string(a, al), std::string("k::(\xE2\x82\xA9"));
        size_t vl = 0;
        const char* v = yeptris_node_value(root, &vl);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(std::string(v, vl), std::string("j:(\n\nT"));
        yeptris_document_free(doc);
    }
}

TEST(Parse, PlainTrailingBreakRunsClipAtEof) {
    /* the r105 nightly's dig (nightly 41432246664): trailing break
     * runs at EOF, including runs that mix PS/LS/NEL into LF/CR. The
     * designed 1.2 law: a PLAIN scalar carries no trailing breaks —
     * s-plain ends at the final break and the run never reaches the
     * value — so every shape here parses to exactly "v". libyaml
     * clips plain trailing runs at EOF the same way (the pure shape
     * is EQUAL on both engines, no comparator arm needed); the
     * keep-N-1-at-EOF form is libyaml's BLOCK-clip-chomping law, where
     * the suite sides with yeptris (L24T#2) and yeptris keeps the
     * synthesized break — the clip-breakless family (issue #146,
     * comparator carry PR #640, pinned as
     * BlockClipAtBreaklessEofKeepsTheBreak). Plain != block: the clip
     * here is the grammar, not chomping. */
    struct {
        const char* y;
    } cases[] = {
        {"v\n"},                       /* single break */
        {"v\n\n"},                     /* LF run */
        {"v\n\xE2\x80\xA9"},           /* LF PS */
        {"v\n\xE2\x80\xA9\n"},         /* LF PS LF */
        {"v\n\xE2\x80\xA8\r"},         /* LF LS CR */
        {"v\r\n\xC2\x85\xE2\x80\xA9"}, /* CRLF NEL PS */
    };
    for (const auto& c : cases) {
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        ASSERT_NE(doc, nullptr) << "input=" << c.y << " err=" << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        size_t vl = 0;
        const char* v = yeptris_node_value(root, &vl);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(std::string(v, vl), "v") << c.y;
        yeptris_document_free(doc);
    }
    /* the keyed twin: the run trails the PAIR's value, same clip */
    {
        const char* y = "k: v\n\xE2\x80\xA9\n";
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << "err=" << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(map_str(root, "k"), "v") << y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, PsMixedRunFoldsNMinus1AndPropsLeadClips) {
    /* the r105 artifact's engine law (crash-73d10cce..., the fuzz_diff
     * carry, corpus seed anchor-charset-ps-fold-replace-run.bin):
     * "&I:V\n<PS>\n+". Two designed legs. (1) The ':' rides the anchor
     * name (the suite's ns-anchor-char law, the r104 twin), so the
     * props line carries NO content — the leading LF-PS-LF break run
     * folds away ENTIRELY and the value is the final line alone.
     * libyaml truncates the name at ':' and reads ":V" as the plain's
     * head, which turns the run into a mid-scalar one. (2) A
     * mid-scalar run mixing PS/LS into LF/CR folds n-1 (every break
     * normalizes; the r104 pin's algebra), where libyaml joins the
     * PS/LS verbatim and folds only its LF/CR count — the documented
     * rendering divergence the fold walk's replace arm reconciles. */
    struct {
        const char* y;
        const char* want;
    } cases[] = {
        {"v\n\xE2\x80\xA9\n+w", "v\n\n+w"},               /* LF PS LF: n-1 = 2 */
        {"v\n\xE2\x80\xA8\r+w", "v\n\n+w"},               /* the LS/CR twin */
        {"v\n\xE2\x80\xA9\xE2\x80\xA9\n+w", "v\n\n\n+w"}, /* 4 breaks -> 3 */
        {"v\n\n\n+w", "v\n\n+w"},                         /* the LF twin: same algebra */
    };
    for (const auto& c : cases) {
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        ASSERT_NE(doc, nullptr) << "input=" << c.y << " err=" << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        size_t vl = 0;
        const char* v = yeptris_node_value(root, &vl);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(std::string(v, vl), std::string(c.want)) << c.y;
        yeptris_document_free(doc);
    }
    /* the artifact byte-exact: anchor "I:V", value "+" */
    {
        const char* y = "&I:V\n\xE2\x80\xA9\n+";
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << "err=" << yeptris_last_error(NULL, NULL);
        ASSERT_EQ(yeptris_document_count(doc), 1u);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        size_t al = 0;
        const char* a = yeptris_node_anchor(root, &al);
        ASSERT_NE(a, nullptr);
        EXPECT_EQ(std::string(a, al), "I:V") << y;
        size_t vl = 0;
        const char* v = yeptris_node_value(root, &vl);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(std::string(v, vl), "+") << y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, UnicodeBreaksNormalizeLookalikesStay) {
    /* real NEL/LS/PS normalize to a line break (folded plain picks up
     * a space); the lookalike byte runs must ride through untouched */
    /* NEL/LS/PS normalize to a line break BEFORE parsing, so each one
     * below is exactly a '\n' in libyaml terms: an indented plain
     * continuation folds with a space, and a break between pairs
     * creates a second pair. The lookalike byte runs must ride through
     * untouched (the detector's real predicate). */
    struct {
        const char* y;
        const char* want;
    } cases[] = {
        {"k: a\xC2\x85"
         " b\n",
         "a b"}, /* NEL fold */
        {"k: a\xE2\x80\xA8"
         " b\n",
         "a b"}, /* LS fold */
        {"k: a\xE2\x80\xA9"
         " b\n",
         "a b"}, /* PS fold */
        {"k: 012345678\xC2\x85"
         " x\n",
         "012345678 x"},                           /* past the byte loop's word */
        {"k: \xC2\xA0x\n", "\xC2\xA0x"},           /* NBSP: C2 lead, not a break */
        {"k: v\xE2\x80\x93x\n", "v\xE2\x80\x93x"}, /* en dash: E2 80, not A8/A9 */
    };
    for (const auto& c : cases) {
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        ASSERT_NE(doc, nullptr) << "input=" << c.y << " err=" << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(map_str(root, "k"), c.want) << c.y;
        yeptris_document_free(doc);
    }
    /* the pair-splitting shape: the NEL line break ends the 'k' pair */
    {
        const char* y = "k: v\xC2\x85"
                        "j: w\n";
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(yeptris_node_map_count(root), 2u);
        EXPECT_EQ(map_str(root, "k"), "v");
        EXPECT_EQ(map_str(root, "j"), "w");
        yeptris_document_free(doc);
    }
}
TEST(Parse, CrBeforeExoticBreakKeepsBothBreaks) {
    /* the r188 nightly (run 42410383201, main 42c22b2, crash-
     * 9804dfee0001eb3191e6833a692bec5efda96e53): the break normalizer
     * rewrote NEL/LS/PS to '\n' without looking at the preceding byte,
     * so a lone raw CR riding just before a rewrite fused with the
     * replacement into a phantom CRLF pair -- the readers count CR LF
     * as ONE break while the input's CR + NEL were TWO, and the plain
     * fold's (n-1) newline tally halved (";!\r<NEL>\r;\r" read
     * ";!\n;" where libyaml and the spec fold ";!\n\n;"). The copy now
     * rewrites that CR to '\n' as well: both are one break, and LF LF
     * keeps the pair's count wherever the fold law counts breaks. The
     * continuations sit indented: a block plain ends at column 0 (the
     * key's floor), so the col-0 twins are parse errors in BOTH
     * engines and fold nothing. */
    struct {
        const char* y;
        const char* want;
    } cases[] = {
        {"k: a\r\xC2\x85\r  b\n", "a\n\nb"},     /* CR NEL CR: three breaks */
        {"k: a\r\xE2\x80\xA8\r  b\n", "a\n\nb"}, /* CR LS CR: three breaks */
        {"k: \"a\r\xC2\x85\r  b\"\n", "a\n\nb"}, /* the pair inside a quoted fold */
        {"k: a\r\r"
         "\xC2\x85"
         "  b\n",
         "a\n\nb"}, /* CR CR NEL: four bytes, three breaks */
    };
    for (const auto& c : cases) {
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        ASSERT_NE(doc, nullptr) << "input=" << c.y << " err=" << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(map_str(root, "k"), c.want) << c.y;
        yeptris_document_free(doc);
    }
    { /* the artifact itself: a bare root scalar riding CR NEL CR */
        const char* y = ";!\r\xC2\x85\r;\r";
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(val(root), ";!\n\n;");
        yeptris_document_free(doc);
    }
}
TEST(Parse, KeptRawUnicodeBreaksRideTheEngineRoute) {
    /* A mid-plain quote fools the quote-aware break normalizer: the
     * PS survives raw inside what it believes is a quoted region, and
     * the packed-tape fused runner (whose plain walk predates the
     * multibyte break cut) rode it into the value — parse_ex accepted
     * what libyaml rejects ("while scanning a simple key"; the
     * nightly's crash-2b7a62e9). A document still carrying raw
     * sequences parses on the engine route: same verdicts. */
    const char* reject = "k: --:\"a 'c\xE2\x80\xA9"
                         "d'b\"\n"
                         "j: '\xE2\x80\xA9"
                         "d'\n";
    {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(reject, strlen(reject), &st);
        ASSERT_EQ(doc, nullptr) << "libyaml rejects this shape";
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    }
    { /* the legal rider: a raw LS inside what the normalizer tracks as
       * a quoted run keeps parsing (the engine's carried fold law) */
        const char* y = "k: --:\"a\xE2\x80\xA8"
                        " 'c d'b\"\n"
                        "j: 'x'\n";
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(map_str(root, "k"), "--:\"a 'c d'b\"");
        yeptris_document_free(doc);
    }
}
TEST(Parse, AnchorsAndAliases) {
    const char* y = "base: &b\n"
                    "  x: 1\n"
                    "same: *b\n"
                    "scalar_anchor: &s hello\n"
                    "ref: *s\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    YeptrisNode base = yeptris_node_map_get(root, "base", 4);
    ASSERT_NE(base, nullptr);
    EXPECT_EQ(yeptris_node_kind(base), YEPTRIS_NODE_MAPPING);
    size_t alen = 0;
    const char* a = yeptris_node_anchor(base, &alen);
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(std::string(a, alen), "b");
    YeptrisNode same = yeptris_node_map_get(root, "same", 4);
    ASSERT_NE(same, nullptr);
    EXPECT_EQ(yeptris_node_kind(same), YEPTRIS_NODE_ALIAS);
    YeptrisNode target = yeptris_node_alias_target(same);
    ASSERT_NE(target, nullptr);
    EXPECT_EQ(yeptris_node_kind(target), YEPTRIS_NODE_MAPPING);
    /* *s aliases a scalar: the value comes from the target. */
    YeptrisNode ref = yeptris_node_map_get(root, "ref", 3);
    ASSERT_NE(ref, nullptr);
    EXPECT_EQ(yeptris_node_kind(ref), YEPTRIS_NODE_ALIAS);
    YeptrisNode starget = yeptris_node_alias_target(ref);
    ASSERT_NE(starget, nullptr);
    EXPECT_EQ(val(starget), "hello");
    yeptris_document_free(doc);
}

/* A props-only line followed by its node: the pend anchor VIEW and its
 * ordinal id must ride together (same-line-wins) into block sequences,
 * flow collections, and scalars — the id alone reaching the DOM was the
 * self-referencing-structures bug (empty error, found by the Ruby port
 * spec: "--- &id001\n- *id001"). */
TEST(Parse, PendAnchorIdRidesTheView) {
    struct {
        const char* yaml;
        const char* key;
        YeptrisNodeKind kind;
    } cases[] = {
        {"--- &id001\n- *id001\n", NULL, YEPTRIS_NODE_SEQUENCE},
        {"k: &a\n  [b, 1]\nr: *a\n", "k", YEPTRIS_NODE_SEQUENCE},
        {"k: &a\n  {b: 1}\nr: *a\n", "k", YEPTRIS_NODE_MAPPING},
        {"k: &a\n  word\nr: *a\n", "k", YEPTRIS_NODE_SCALAR},
    };
    for (const auto& c : cases) {
        YeptrisStatus st;
        YeptrisDocument doc = yeptris_parse(c.yaml, strlen(c.yaml), &st);
        ASSERT_NE(doc, nullptr) << c.yaml << " -> " << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        YeptrisNode node = c.key ? yeptris_node_map_get(root, c.key, strlen(c.key)) : root;
        ASSERT_NE(node, nullptr) << c.yaml;
        EXPECT_EQ(yeptris_node_kind(node), c.kind) << c.yaml;
        size_t alen = 0;
        const char* an = yeptris_node_anchor(node, &alen);
        ASSERT_NE(an, nullptr) << c.yaml;
        EXPECT_EQ(std::string(an, alen), c.key ? "a" : "id001") << c.yaml;
        const char* ref_name = c.key ? "r" : NULL;
        YeptrisNode ref = ref_name ? yeptris_node_map_get(root, ref_name, 1) : nullptr;
        if (ref_name) {
            ASSERT_NE(ref, nullptr) << c.yaml;
            EXPECT_EQ(yeptris_node_kind(ref), YEPTRIS_NODE_ALIAS) << c.yaml;
            YeptrisNode target = yeptris_node_alias_target(ref);
            ASSERT_NE(target, nullptr) << c.yaml;
            EXPECT_EQ(yeptris_node_id(target), yeptris_node_id(node)) << c.yaml;
        } else {
            /* the self-referencing sequence: element 0 aliases the root */
            YeptrisNode el = yeptris_node_seq_at(node, 0);
            ASSERT_NE(el, nullptr) << c.yaml;
            EXPECT_EQ(yeptris_node_kind(el), YEPTRIS_NODE_ALIAS) << c.yaml;
            EXPECT_EQ(yeptris_node_id(yeptris_node_alias_target(el)), yeptris_node_id(node))
                << c.yaml;
        }
        yeptris_document_free(doc);
    }
}

TEST(Parse, Tags) {
    const char* y = "a: !!str 123\nb: !custom v\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    YeptrisNode a = yeptris_node_map_get(root, "a", 1);
    ASSERT_NE(a, nullptr);
    size_t tlen = 0;
    const char* t = yeptris_node_tag(a, &tlen);
    ASSERT_NE(t, nullptr);
    EXPECT_EQ(std::string(t, tlen), "tag:yaml.org,2002:str");
    EXPECT_EQ(val(a), "123");
    YeptrisNode b = yeptris_node_map_get(root, "b", 1);
    t = yeptris_node_tag(b, &tlen);
    ASSERT_NE(t, nullptr);
    EXPECT_EQ(std::string(t, tlen), "!custom");
    yeptris_document_free(doc);
}

TEST(Parse, MultipleDocuments) {
    const char* y = "---\nfirst: 1\n---\nsecond: 2\n...\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    EXPECT_EQ(yeptris_document_count(doc), 2u);
    YeptrisNode r0 = yeptris_document_root(doc, 0);
    ASSERT_NE(r0, nullptr);
    EXPECT_EQ(map_str(r0, "first"), "1");
    YeptrisNode r1 = yeptris_document_root(doc, 1);
    ASSERT_NE(r1, nullptr);
    EXPECT_EQ(map_str(r1, "second"), "2");
    yeptris_document_free(doc);
}

TEST(Parse, CommentsAndBlanks) {
    const char* y = "# leading comment\n"
                    "\n"
                    "key: value # trailing\n"
                    "\n"
                    "# another\n"
                    "next: 2\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_map_count(root), 2u);
    EXPECT_EQ(map_str(root, "key"), "value");
    EXPECT_EQ(map_str(root, "next"), "2");
    yeptris_document_free(doc);
}

TEST(Parse, NullValues) {
    const char* y = "empty:\nother: ~\nnul: null\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(map_str(root, "empty"), "");
    EXPECT_EQ(map_str(root, "other"), "~");
    EXPECT_EQ(map_str(root, "nul"), "null");
    yeptris_document_free(doc);
}

/* The block-level flow indent floor (9C9N/VJP3) is a yaml-test-suite
 * rule libyaml never enforced: real-world locale files close multi-line
 * flow collections at their parent's column. The strict 1.2 engine
 * keeps the floor (the conformance suite demands the rejection); the
 * 11-COMPAT surface (the psych/libyaml parity entry every Ruby adapter
 * rides) must accept what libyaml accepts — isodoc's i18n-en.yaml is
 * the real-world breaker (metanorma-standoc CI, 2026-09-26). */
TEST(Parse, CompatGrammarFlowFloorParity) {
    struct {
        const char* y;
        int core_ok;     /* the strict engine's verdict */
        int root_is_map; /* compat: the root node's kind */
    } cases[] = {
        /* close at the parent's column — libyaml accepts, suite rejects */
        {"a: {\n  x: 1\n}\nb: 3\n", 0, 1},
        /* 9C9N: continuation line at the parent's column */
        {"flow: [a,\nb,\nc]", 0, 1},
        /* VJP3#1: every line at column 0 */
        {"k: {\nk\n:\nv\n}", 0, 1},
        /* shapes both engines accept */
        {"a: {x: 1}\n", 1, 1},
        {"a: {x: 1,\n y: 2}\n", 1, 1},
        {"[\n1,\n2\n]", 1, 0},
    };
    for (const auto& c : cases) {
        YeptrisParseOptions opts;
        memset(&opts, 0, sizeof(opts));

        opts.schema = YEPTRIS_SCHEMA_12_CORE;
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_ex(c.y, strlen(c.y), &opts, &st);
        EXPECT_EQ(st == YEPTRIS_OK, c.core_ok != 0) << "core input: " << c.y;
        yeptris_document_free(doc);

        opts.schema = YEPTRIS_SCHEMA_11_COMPAT;
        st = YEPTRIS_OK;
        doc = yeptris_parse_ex(c.y, strlen(c.y), &opts, &st);
        ASSERT_EQ(st, YEPTRIS_OK) << "compat input: " << c.y;
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(yeptris_node_kind(root) == YEPTRIS_NODE_MAPPING, c.root_is_map != 0) << c.y;
        yeptris_document_free(doc);
    }

    /* the compat parse is libyaml's, not just accepted: the outdented
     * continuation is flow content ("a", "b", "c" — not block keys) */
    const char* y = "flow: [a,\nb,\nc]";
    YeptrisParseOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.schema = YEPTRIS_SCHEMA_11_COMPAT;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_ex(y, strlen(y), &opts, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(doc, 0);
    YeptrisNode seq = yeptris_node_map_get(root, "flow", 4);
    ASSERT_NE(seq, nullptr);
    EXPECT_EQ(yeptris_node_kind(seq), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(seq), 3u);
    EXPECT_EQ(val(yeptris_node_seq_at(seq, 2)), "c");
    yeptris_document_free(doc);
}

TEST(Parse, Errors) {
    struct {
        const char* y;
        YeptrisStatus want;
    } cases[] = {
        {"key: [1, 2", YEPTRIS_ERROR_PARSE},          /* unterminated flow */
        {"key: \"unterminated", YEPTRIS_ERROR_PARSE}, /* unterminated quote */
        {"bad: *missing", YEPTRIS_ERROR_PARSE},       /* undefined alias */
        {"a: 1\n\tb: 2\n", YEPTRIS_ERROR_PARSE},      /* tab indent */
        {"[1,,2]", YEPTRIS_ERROR_PARSE},              /* doubled comma */
        {"a: b: c", YEPTRIS_ERROR_PARSE},             /* mapping values not allowed */
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        EXPECT_EQ(doc, nullptr) << "input: " << c.y;
        EXPECT_EQ(st, c.want) << "input: " << c.y;
        if (doc == nullptr) {
            uint32_t line = 0, col = 0;
            const char* msg = yeptris_last_error(&line, &col);
            EXPECT_STRNE(msg, "") << "input: " << c.y;
            EXPECT_GE(line, 1u) << "error position expected: " << c.y;
        }
        yeptris_document_free(doc);
    }
}

TEST(Parse, EmptyAndWhitespace) {
    for (const char* y : {"", "\n", "   \n", "# only a comment\n"}) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << "input: [" << y << "]";
        EXPECT_EQ(st, YEPTRIS_OK) << "empty input is not an error: [" << y << "]";
    }
}

/* A properties-only document ("---\n!\n") ends at the boundary: the
 * props belong to its empty scalar and must never swallow the next
 * document as their value (found by the realworld bench corpus). */
TEST(Parse, PropsOnlyDocumentThenBoundary) {
    struct {
        const char* y;
        const char* tag;
        const char* anchor;
    } cases[] = {
        {"---\n!\n---\nfoo: bar\n", "!", ""},
        {"---\n!tag\n---\nfoo: bar\n", "!tag", ""},
        {"---\n&a\n---\nfoo: bar\n", "", "a"},
        {"---\n!\n...\nfoo: bar\n", "!", ""},
        {"---\n!\n# comment\n---\nfoo: bar\n", "!", ""},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        ASSERT_NE(doc, nullptr) << c.y << ": " << yeptris_last_error(NULL, NULL);
        ASSERT_EQ(yeptris_document_count(doc), 2u) << c.y;
        YeptrisNode first = yeptris_document_root(doc, 0);
        ASSERT_NE(first, nullptr) << c.y;
        EXPECT_EQ(yeptris_node_kind(first), YEPTRIS_NODE_SCALAR) << c.y;
        EXPECT_EQ(val(first), "") << c.y;
        size_t tl = 0;
        const char* tp = yeptris_node_tag(first, &tl);
        std::string tag = tp ? std::string(tp, tl) : std::string();
        EXPECT_EQ(tag, c.tag) << c.y;
        YeptrisNode second = yeptris_document_root(doc, 1);
        ASSERT_NE(second, nullptr) << c.y;
        EXPECT_EQ(yeptris_node_kind(second), YEPTRIS_NODE_MAPPING) << c.y;
        EXPECT_EQ(map_str(second, "foo"), "bar") << c.y;
        yeptris_document_free(doc);
    }
}

/* 2JQS: two empty-key pairs — suite-valid, libyaml-rejected; the bench
 * corpus keeps it out of the shared race but parse behavior is pinned. */
TEST(Parse, EmptyKeyPairs) {
    const char* y = ": a\n: b\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(yeptris_node_map_count(root), 2u);
    EXPECT_EQ(map_str(root, ""), "a");
    yeptris_document_free(doc);
}

TEST(Parse, DeepNestingGuard) {
    std::string y;
    for (int i = 0; i < 1200; i++) {
        y += "a:\n";
        for (int j = 0; j <= i; j++) {
            y += " ";
        }
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.c_str(), y.size(), &st);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
}

/* ---- strict JSON mode (TODO.impl/08C) -------------------------------- */

TEST(JsonMode, StrictAcceptsAndRejects) {
    struct {
        const char* j;
        int accept;
    } cases[] = {
        {"{\"a\": 1}", 1}, {"[1, 2, 3]", 1}, {"42", 1},      {"\"x\"", 1},       {"true", 1},
        {"null", 1},       {"-0.5e+10", 1},  {" [ 1 ] ", 1}, {"{\"a\": 1,}", 0}, {"[1,,2]", 0},
        {"01", 0},         {"+1", 0},        {".5", 0},      {"{'a': 1}", 0},    {"[unquoted]", 0},
        {"{\"a\" 1}", 0},  {"[1 2]", 0},     {"", 0},        {"[1] x", 0},       {"[", 0},
        {"\"\\uDd\"", 0},  {"\"\\a\"", 0},   {"nan", 0},     {"[1.0e]", 0},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_json(c.j, strlen(c.j), &st);
        EXPECT_EQ(doc != nullptr, c.accept != 0) << c.j;
        yeptris_document_free(doc);
    }
}

TEST(JsonMode, DomQueries) {
    const char* j = "{\"name\": \"yeptris\", \"n\": 42, \"pi\": 3.5, \"ok\": true, \"no\": null}";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_json(j, strlen(j), &st);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(map_str(root, "name"), "yeptris");
    int64_t n = 0;
    EXPECT_EQ(yeptris_node_int(yeptris_node_map_get(root, "n", 1), &n), YEPTRIS_OK);
    EXPECT_EQ(n, 42);
    double pi = 0;
    EXPECT_EQ(yeptris_node_float(yeptris_node_map_get(root, "pi", 2), &pi), YEPTRIS_OK);
    EXPECT_DOUBLE_EQ(pi, 3.5);
    int b = 0;
    EXPECT_EQ(yeptris_node_bool(yeptris_node_map_get(root, "ok", 2), &b), YEPTRIS_OK);
    EXPECT_EQ(b, 1);
    /* JSON null: the literal text with the null tag (Psych: nil) */
    YeptrisNode no = yeptris_node_map_get(root, "no", 2);
    EXPECT_EQ(val(no), "null");
    yeptris_document_free(doc);
}

TEST(JsonMode, EscapesAndDeep) {
    const char* j = "{\"k\": \"a\\nb\\u00e9\\ud834\\udd1e\", \"arr\": [[[[1]]]]}";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_json(j, strlen(j), &st);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    EXPECT_EQ(map_str(root, "k"), "a\nb\xC3\xA9\xF0\x9D\x84\x9E");
    yeptris_document_free(doc);
    std::string deep = "[[[[[[[[[[10]]]]]]]]]]";
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse_json(deep.c_str(), deep.size(), &st2);
    EXPECT_NE(doc2, nullptr);
    yeptris_document_free(doc2);
}

/* ruby #168: the bulk children drain — one walk instead of the
 * per-index O(i) seq_at/map_at loops (the 80k-row relaton index paid
 * n^2/2 sibling steps). */
TEST(NodeChildren, BulkDrainMatchesIndexedAccess) {
    const char* y = "top:\n"
                    "  - one\n"
                    "  - [a, b]\n"
                    "  - k: v\n"
                    "    k2: v2\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);

    /* count-only: no handles allocated, same count as seq_count */
    EXPECT_EQ(yeptris_node_children(root, NULL, 0), 2u);

    /* mapping: key,value interleaved — one walk equals map_at pairs */
    YeptrisNode kids[2];
    EXPECT_EQ(yeptris_node_children(root, kids, 2), 2u);
    EXPECT_EQ(val(kids[0]), "top");
    YeptrisNode seq = kids[1];
    ASSERT_NE(seq, nullptr);
    EXPECT_EQ(yeptris_node_kind(seq), YEPTRIS_NODE_SEQUENCE);

    EXPECT_EQ(yeptris_node_children(seq, NULL, 0), 3u);
    YeptrisNode items[3];
    EXPECT_EQ(yeptris_node_children(seq, items, 3), 3u);
    EXPECT_EQ(val(items[0]), "one");
    EXPECT_EQ(yeptris_node_kind(items[1]), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_kind(items[2]), YEPTRIS_NODE_MAPPING);

    /* differential: the drain's values equal seq_at's, in order */
    for (size_t i = 0; i < 3; i++) {
        EXPECT_EQ(yeptris_node_id(items[i]), yeptris_node_id(yeptris_node_seq_at(seq, i)));
    }

    /* the nested mapping: pairs interleaved — the map_at equivalence */
    YeptrisNode m = items[2];
    YeptrisNode pairs[4];
    EXPECT_EQ(yeptris_node_children(m, pairs, 4), 4u);
    for (size_t i = 0; i < 2; i++) {
        YeptrisNode k, v;
        ASSERT_EQ(yeptris_node_map_at(m, i, &k, &v), 0);
        EXPECT_EQ(yeptris_node_id(pairs[2 * i]), yeptris_node_id(k));
        EXPECT_EQ(yeptris_node_id(pairs[2 * i + 1]), yeptris_node_id(v));
    }
    yeptris_document_free(doc);
}

TEST(NodeChildren, ScalarsAndShortBuffers) {
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse_json("[10, 20, 30]", strlen("[10, 20, 30]"), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);

    /* a scalar has no children */
    YeptrisNode ten = yeptris_node_seq_at(root, 0);
    ASSERT_NE(ten, nullptr);
    EXPECT_EQ(yeptris_node_children(ten, NULL, 0), 0u);

    /* a short buffer fills what fits and still returns the total */
    YeptrisNode one[1];
    EXPECT_EQ(yeptris_node_children(root, one, 1), 3u);
    EXPECT_EQ(val(one[0]), "10");

    /* NULL handle */
    EXPECT_EQ(yeptris_node_children(NULL, NULL, 0), 0u);
    yeptris_document_free(doc);
}

TEST(NodeChildren, LargeSequenceDrainsOnce) {
    /* the repro shape from ruby #168: 80k top-level rows */
    std::string y = "- k: 1\n";
    y.reserve(y.size() * 80000);
    for (int i = 1; i < 80000; i++) {
        y += "- k: 1\n";
    }
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y.c_str(), y.size(), &st);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_children(root, NULL, 0), 80000u);
    std::vector<YeptrisNode> kids(80000);
    EXPECT_EQ(yeptris_node_children(root, kids.data(), kids.size()), 80000u);
    EXPECT_EQ(yeptris_node_kind(kids[79999]), YEPTRIS_NODE_MAPPING);
    yeptris_document_free(doc);
}

/* #377: the lazy child-index — indexed access must reflect mutations
 * (every link/unlink invalidates the cache) and stay differential
 * with the drain. */
TEST(NodeChildren, IndexedAccessSurvivesMutation) {
    const char* y = "- one\n- two\n- three\n";
    YeptrisStatus st;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);

    /* warm the cache */
    EXPECT_EQ(val(yeptris_node_seq_at(root, 2)), "three");

    /* mutate: append + delete, then re-index */
    YeptrisNode four = yeptris_node_new_scalar(doc, "four", 4, YEPTRIS_STYLE_PLAIN);
    ASSERT_NE(four, nullptr);
    ASSERT_EQ(yeptris_node_seq_add(root, four), YEPTRIS_OK);
    EXPECT_EQ(yeptris_node_seq_count(root), 4u);
    EXPECT_EQ(val(yeptris_node_seq_at(root, 3)), "four");
    EXPECT_EQ(val(yeptris_node_seq_at(root, 2)), "three");

    ASSERT_EQ(yeptris_node_seq_del(root, 0), YEPTRIS_OK);
    EXPECT_EQ(val(yeptris_node_seq_at(root, 0)), "two");
    EXPECT_EQ(val(yeptris_node_seq_at(root, 2)), "four");

    /* differential: the drain agrees with the index after mutation */
    YeptrisNode kids[3];
    ASSERT_EQ(yeptris_node_children(root, kids, 3), 3u);
    for (size_t i = 0; i < 3; i++) {
        EXPECT_EQ(yeptris_node_id(kids[i]), yeptris_node_id(yeptris_node_seq_at(root, i)));
    }
    yeptris_document_free(doc);
}

TEST(Parse, NestedExplicitPairNullsAtOwnLevels) {
    /* catch 88 (the nightly's run 38387614146): nested '? ?' pairs
     * stacked two pending nulls over a single depth slot — the inner
     * clobbered the outer's level, the outer null flushed inside the
     * wrong map, and the DOM alternation desynced. The pending levels
     * are a stack now: each '?' pair's null flushes directly inside
     * its own map (the libyaml oracle: {{{"k" => "a"} => nil} =>
     * nil}). */
    const char* y = "? ? k : a\n";
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 1), YEPTRIS_OK);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    ASSERT_NE(rs, nullptr);
    int map_starts = 0, map_ends = 0, nulls = 0;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_MAPPING_START) {
            map_starts++;
        }
        if (rs[i].type == YEPTRIS_EV_MAPPING_END) {
            map_ends++;
        }
        if (rs[i].type == YEPTRIS_EV_SCALAR && rs[i].value_len == 0) {
            nulls++;
        }
    }
    EXPECT_EQ(map_starts, 3);
    EXPECT_EQ(map_ends, 3);
    EXPECT_EQ(nulls, 2); /* one per '?' pair, none missing, none doubled */
    yeptris_recorder_free(rec);
}

TEST(Parse, TruncatedExplicitPairNullsAtEveryLevel) {
    /* the nightly's round 24 (crash-bcc0f52c): a pending '?' pair
     * whose value opened deeper frames lost its null two ways —
     * e_pair_value_done popped the DEEPER pending (the depth check ran
     * after the value parse) and the ':'-line completion cleared the
     * shared flag while the stack still held the outer entry. Each
     * pending pair's null flushes inside its own map (the libyaml
     * oracle for both shapes below). */
    const char* cases[] = {
        "? a:\n   ? b",
        "? a:\n        ? 9\n        :",
    };
    for (const char* y : cases) {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
        ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        ASSERT_NE(rs, nullptr);
        int map_starts = 0, map_ends = 0, nulls = 0;
        for (size_t i = 0; i < n; i++) {
            if (rs[i].type == YEPTRIS_EV_MAPPING_START) {
                map_starts++;
            }
            if (rs[i].type == YEPTRIS_EV_MAPPING_END) {
                map_ends++;
            }
            if (rs[i].type == YEPTRIS_EV_SCALAR && rs[i].value_len == 0) {
                nulls++;
            }
        }
        EXPECT_EQ(map_starts, 3) << y;
        EXPECT_EQ(map_ends, 3) << y;
        /* two nulls per shape: the inner pair's value + the outer
         * pair's value. (libyaml additionally EMPTIES the inner pair's
         * key at EOF — its simple-key law — so its stream shows three;
         * the recorder route keeps the key's bytes, the sem-dump route
         * matches libyaml — the route-identity ledger carries it.) */
        EXPECT_EQ(nulls, 2) << y;
        yeptris_recorder_free(rec);
    }
}

TEST(Parse, ExplicitKeyCompactMapValueBindsOuterPair) {
    /* issue #1980 (the grammar-derived generator's explicit-key cell):
     * an explicit key whose compact mapping uses explicit-key entries
     * ("?\n  ? a\n  : b\n: v"). The inner ':' line completed the inner
     * pair and cleared the single q_key_pending flag while the outer
     * slot was still pending, so the outer value line read as a bare
     * ':' entry — yeptris emitted { {a: b} => null }, { null => v },
     * { null => null } where libyaml reads one pair: { {a: b} => v }
     * (the same shape with an all-empty inner pair). The pending stack
     * is the law: a ':' line at a pending slot's own map depth
     * completes that slot. */
    struct {
        const char* y;
        const char* inner_key;
        const char* inner_val;
        const char* outer_val;
    } cases[] = {
        {"?\n  ? a\n  : b\n: v\n", "a", "b", "v"},
        {"?\n  ?\n  :\n:\n", "", "", ""},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.y, strlen(c.y), &st);
        ASSERT_NE(doc, nullptr) << c.y << ": " << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr) << c.y;
        ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING) << c.y;
        ASSERT_EQ(yeptris_node_map_count(root), (size_t)1) << c.y;
        YeptrisNode k = nullptr, v = nullptr;
        ASSERT_EQ(yeptris_node_map_at(root, 0, &k, &v), YEPTRIS_OK) << c.y;
        ASSERT_EQ(yeptris_node_kind(k), YEPTRIS_NODE_MAPPING) << c.y;
        ASSERT_EQ(yeptris_node_map_count(k), (size_t)1) << c.y;
        YeptrisNode ik = nullptr, iv = nullptr;
        ASSERT_EQ(yeptris_node_map_at(k, 0, &ik, &iv), YEPTRIS_OK) << c.y;
        EXPECT_EQ(val(ik), c.inner_key) << c.y;
        EXPECT_EQ(val(iv), c.inner_val) << c.y;
        EXPECT_EQ(val(v), c.outer_val) << c.y;
        yeptris_document_free(doc);
    }
}

TEST(Emit, NestedExplicitPairRoundTripsWithAnchors) {
    /* catch 88's full minimum, minus the second anchor of the original
     * "? ? &? &a : a" line: adjacent anchors are the suite's 4JVG
     * error (catch 156); the surviving `&a` is the one this shape
     * kept. The nested '?' nulls plus the anchored empty value of the
     * following pair remain — the dropped anchor left the trailing
     * alias dangling and the emitted document failed to re-parse. */
    const char* y = ":\n  ? ? &a : a\n  ?\"&d!se: &base\nU name <: *base\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    yeptris_document_free(doc);
    /* the anchor must survive the emit for the alias to resolve */
    EXPECT_NE(strstr(s1, "&base"), nullptr) << s1;
    st = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st);
    EXPECT_NE(doc2, nullptr) << s1;
    if (doc2 != NULL) {
        size_t l2 = 0;
        char* s2 = yeptris_serialize(doc2, &l2);
        EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
        free(s2);
        yeptris_document_free(doc2);
    }
    free(s1);
}

TEST(Parse, FlowNumberKeyRidesTheGeneralKernel) {
    /* catch 89 (the nightly's run 38513849602): the JSON fast path's
     * lenient walk accepted "{9:1}" — invalid JSON, a number key — and
     * emitted {9 -> 1}, while a chunked feed fell under the <24-byte
     * gate to the general kernel, which reads "9:1" as one plain
     * scalar. Whole and chunked streams diverged on the same bytes.
     * The fast paths are byte-for-byte JSON now; number/literal keys
     * take the general kernel's colon rules in both modes. */
    const char* y = "{9:1}\n---\n  ? ? &a :\n";
    size_t len = strlen(y);
    /* the recorder resets at every feed entry — accumulate per feed,
     * the fuzz_feed harness's discipline */
    typedef struct {
        uint16_t type;
        uint32_t line, col;
        uint32_t vlen;
    } pin_rec;
    pin_rec acc[2][128];
    size_t an[2] = {0, 0};
    int key_len = -1;
    for (int mode = 0; mode < 2; mode++) {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        if (mode == 0) {
            ASSERT_EQ(yeptris_recorder_feed(rec, y, len, 0), YEPTRIS_OK);
            size_t n = 0;
            const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
            for (size_t i = 0; i < n && an[0] < 128; i++) {
                acc[0][an[0]].type = rs[i].type;
                acc[0][an[0]].line = rs[i].line;
                acc[0][an[0]].col = rs[i].col;
                acc[0][an[0]].vlen = rs[i].value_len;
                if (rs[i].type == YEPTRIS_EV_SCALAR && rs[i].line == 1 && rs[i].col == 2) {
                    key_len = (int)rs[i].value_len;
                }
                an[0]++;
            }
        } else {
            for (size_t off = 0; off < len; off++) {
                ASSERT_EQ(yeptris_recorder_feed(rec, y + off, 1, 0), YEPTRIS_OK);
                size_t n = 0;
                const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
                for (size_t i = 0; i < n && an[1] < 128; i++) {
                    acc[1][an[1]].type = rs[i].type;
                    acc[1][an[1]].line = rs[i].line;
                    acc[1][an[1]].col = rs[i].col;
                    acc[1][an[1]].vlen = rs[i].value_len;
                    an[1]++;
                }
            }
        }
        ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        for (size_t i = 0; i < n && an[mode] < 128; i++) {
            acc[mode][an[mode]].type = rs[i].type;
            acc[mode][an[mode]].line = rs[i].line;
            acc[mode][an[mode]].col = rs[i].col;
            acc[mode][an[mode]].vlen = rs[i].value_len;
            an[mode]++;
        }
        yeptris_recorder_free(rec);
    }
    /* the flow key is the plain scalar "9:1" (3 bytes), not 9 */
    EXPECT_EQ(key_len, 3);
    /* whole vs chunked: identical streams */
    ASSERT_EQ(an[0], an[1]);
    for (size_t i = 0; i < an[0]; i++) {
        ASSERT_EQ(acc[0][i].type, acc[1][i].type);
        ASSERT_EQ(acc[0][i].line, acc[1][i].line);
        ASSERT_EQ(acc[0][i].col, acc[1][i].col);
        ASSERT_EQ(acc[0][i].vlen, acc[1][i].vlen);
    }
}

TEST(Parse, FlowKeyLookaheadRestoresTheLineState) {
    /* catch 90 (the nightly's run 38518507064): the flow key
     * detection's ws lookahead crossed the newline after a value and
     * the no-colon rollback restored the cursor but not the line
     * state — e->line stayed one high, the multi-line flow's END
     * (and every mark after it) parsed one line low. Whole feeds took
     * the JSON fast path (its own line walk) and never noticed. */
    const char* y = "{\n\"b\":\"\"\n}\n--- #\n...\n%TA\n";
    typedef struct {
        uint16_t type;
        uint32_t line, col;
    } pin_rec;
    pin_rec acc[2][64];
    size_t an[2] = {0, 0};
    for (int mode = 0; mode < 2; mode++) {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        /* the recorder resets at every feed entry — accumulate per
         * feed (the fuzz_feed harness's discipline) */
        size_t n = 0;
        const YeptrisEventRecord* rs = NULL;
        if (mode == 0) {
            ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
            rs = yeptris_recorder_records(rec, &n);
            for (size_t i = 0; i < n && an[0] < 64; i++) {
                acc[0][an[0]].type = rs[i].type;
                acc[0][an[0]].line = rs[i].line;
                acc[0][an[0]].col = rs[i].col;
                an[0]++;
            }
        } else {
            for (size_t off = 0; off < strlen(y); off++) {
                ASSERT_EQ(yeptris_recorder_feed(rec, y + off, 1, 0), YEPTRIS_OK);
                rs = yeptris_recorder_records(rec, &n);
                for (size_t i = 0; i < n && an[1] < 64; i++) {
                    acc[1][an[1]].type = rs[i].type;
                    acc[1][an[1]].line = rs[i].line;
                    acc[1][an[1]].col = rs[i].col;
                    an[1]++;
                }
            }
        }
        ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
        rs = yeptris_recorder_records(rec, &n);
        for (size_t i = 0; i < n && an[mode] < 64; i++) {
            acc[mode][an[mode]].type = rs[i].type;
            acc[mode][an[mode]].line = rs[i].line;
            acc[mode][an[mode]].col = rs[i].col;
            an[mode]++;
        }
        yeptris_recorder_free(rec);
    }
    /* the multi-line flow's END marks at the '}' (libyaml: 3:1) */
    int map_end_line = -1;
    for (size_t i = 0; i < an[0]; i++) {
        if (acc[0][i].type == YEPTRIS_EV_MAPPING_END && map_end_line == -1) {
            map_end_line = (int)acc[0][i].line;
        }
    }
    EXPECT_EQ(map_end_line, 3);
    /* whole vs chunked: identical marks everywhere */
    ASSERT_EQ(an[0], an[1]);
    for (size_t i = 0; i < an[0]; i++) {
        ASSERT_EQ(acc[0][i].type, acc[1][i].type);
        ASSERT_EQ(acc[0][i].line, acc[1][i].line);
        ASSERT_EQ(acc[0][i].col, acc[1][i].col);
    }
}

TEST(Parse, BreakNormalizationKeepsTheInputLength) {
    /* catch 91 (the nightly's run 38524928004): the NUL/LS/PS break
     * normalizer's copy was measured with strlen(), so an input with a
     * NUL was truncated at it. The charset gate now refuses a raw NUL
     * up front (issue #2020): both the whole and the chunked feeds
     * answer YEPTRIS_ERROR_ENCODING with zero records — never the old
     * truncated empty stream — and a valid LS-multibyte stream still
     * records identically whole vs byte-chunked. */
    typedef struct {
        uint16_t type;
        uint32_t line, col;
    } pin_rec;
    const char nul_y[] = "\0\n---\r\xE2\x80\xA8";
    const size_t nul_len = sizeof(nul_y) - 1;
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        EXPECT_EQ(yeptris_recorder_feed(rec, nul_y, nul_len, 1), YEPTRIS_ERROR_ENCODING);
        size_t n = 99;
        (void)yeptris_recorder_records(rec, &n);
        EXPECT_EQ(n, 0u);
        yeptris_recorder_free(rec);

        YeptrisRecorder rec2 = yeptris_recorder_new();
        ASSERT_NE(rec2, nullptr);
        YeptrisStatus st = YEPTRIS_OK;
        for (size_t off = 0; off < nul_len && st == YEPTRIS_OK; off++) {
            st = yeptris_recorder_feed(rec2, nul_y + off, 1, 0);
        }
        EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING);
        yeptris_recorder_free(rec2);
    }
    const char y[] = "a: 1\n---\r\xE2\x80\xA8"
                     "b: 2\n";
    pin_rec acc[2][64];
    size_t an[2] = {0, 0};
    const size_t len = sizeof(y) - 1;
    for (int mode = 0; mode < 2; mode++) {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        size_t n = 0;
        const YeptrisEventRecord* rs = NULL;
        if (mode == 0) {
            ASSERT_EQ(yeptris_recorder_feed(rec, y, len, 1), YEPTRIS_OK);
            rs = yeptris_recorder_records(rec, &n);
            for (size_t i = 0; i < n && an[0] < 64; i++) {
                acc[0][an[0]].type = rs[i].type;
                acc[0][an[0]].line = rs[i].line;
                acc[0][an[0]].col = rs[i].col;
                an[0]++;
            }
        } else {
            for (size_t off = 0; off < len; off++) {
                ASSERT_EQ(yeptris_recorder_feed(rec, y + off, 1, 0), YEPTRIS_OK);
                rs = yeptris_recorder_records(rec, &n);
                for (size_t i = 0; i < n && an[1] < 64; i++) {
                    acc[1][an[1]].type = rs[i].type;
                    acc[1][an[1]].line = rs[i].line;
                    acc[1][an[1]].col = rs[i].col;
                    an[1]++;
                }
            }
            ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
            rs = yeptris_recorder_records(rec, &n);
            for (size_t i = 0; i < n && an[1] < 64; i++) {
                acc[1][an[1]].type = rs[i].type;
                acc[1][an[1]].line = rs[i].line;
                acc[1][an[1]].col = rs[i].col;
                an[1]++;
            }
        }
        yeptris_recorder_free(rec);
    }
    /* whole vs chunked: identical streams — and not the truncated one */
    EXPECT_GT(an[0], 2u);
    ASSERT_EQ(an[0], an[1]);
    for (size_t i = 0; i < an[0]; i++) {
        ASSERT_EQ(acc[0][i].type, acc[1][i].type);
        ASSERT_EQ(acc[0][i].line, acc[1][i].line);
        ASSERT_EQ(acc[0][i].col, acc[1][i].col);
    }
}

TEST(Parse, StepScanTracksFlowValueQuotes) {
    /* catch 93 (the nightly's run 38534965021): step_scan's space
     * handler set tok_start = word_led, so after a plain-led key the
     * quote at the flow VALUE position was not tracked — the cut
     * landed inside the quoted span ("{f '}\n--- '}": whole saw the
     * far close and ate the '---' marker, chunked errored on the
     * unterminated prefix). In a flow a space always ends the token. */
    const char* y = "{f '}\n--- '}\n";
    /* whole and chunked must agree (both reject: the quote is
     * unterminated in the whole buffer too once tracked) */
    typedef struct {
        uint16_t type;
        uint32_t line, col;
    } pin_rec;
    pin_rec a[32] = {}, b[32] = {};
    size_t an = 0, bn = 0;
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        yeptris_recorder_feed(rec, y, strlen(y), 1);
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        for (size_t i = 0; i < n && an < 32; i++) {
            a[an].type = rs[i].type;
            a[an].line = rs[i].line;
            a[an].col = rs[i].col;
            an++;
        }
        yeptris_recorder_free(rec);
    }
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        for (size_t off = 0; off < strlen(y); off++) {
            yeptris_recorder_feed(rec, y + off, 1, 0);
            size_t n = 0;
            const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
            for (size_t i = 0; i < n && bn < 32; i++) {
                b[bn].type = rs[i].type;
                b[bn].line = rs[i].line;
                b[bn].col = rs[i].col;
                bn++;
            }
        }
        yeptris_recorder_feed(rec, "", 0, 1);
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        for (size_t i = 0; i < n && bn < 32; i++) {
            b[bn].type = rs[i].type;
            b[bn].line = rs[i].line;
            b[bn].col = rs[i].col;
            bn++;
        }
        yeptris_recorder_free(rec);
    }
    ASSERT_GT(an, 0u);
    ASSERT_EQ(an, bn);
    for (size_t i = 0; i < an; i++) {
        ASSERT_EQ(a[i].type, b[i].type);
        ASSERT_EQ(a[i].line, b[i].line);
        ASSERT_EQ(a[i].col, b[i].col);
    }
}

TEST(Parse, FlowPreScanIncompleteDefersOnPartialFeeds) {
    /* catch 92 (the nightly's run 38530395946): e_skip_flow's
     * "unclosed at buffer end" return fired identically for partial
     * step feeds and complete buffers. A cut before the flow's '}'
     * ('{ !< }\n--- }') made the '{' arm bail before MAP_START in the
     * chunked path while whole (with the '}') emitted it — different
     * record counts for the same bytes. The pre-scan now defers when
     * the engine is mid-stream (parsing_final = 0); complete-buffer
     * errors are unchanged. */
    const char* y = "{ !< }\n--- }\n";
    typedef struct {
        uint16_t type;
        uint32_t line, col;
    } pin_rec;
    pin_rec a[32] = {}, b[32] = {};
    size_t an = 0, bn = 0;
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        yeptris_recorder_feed(rec, y, strlen(y), 1);
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        for (size_t i = 0; i < n && an < 32; i++) {
            a[an].type = rs[i].type;
            a[an].line = rs[i].line;
            a[an].col = rs[i].col;
            an++;
        }
        yeptris_recorder_free(rec);
    }
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        for (size_t off = 0; off < strlen(y); off++) {
            yeptris_recorder_feed(rec, y + off, 1, 0);
            size_t n = 0;
            const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
            for (size_t i = 0; i < n && bn < 32; i++) {
                b[bn].type = rs[i].type;
                b[bn].line = rs[i].line;
                b[bn].col = rs[i].col;
                bn++;
            }
        }
        yeptris_recorder_feed(rec, "", 0, 1);
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        for (size_t i = 0; i < n && bn < 32; i++) {
            b[bn].type = rs[i].type;
            b[bn].line = rs[i].line;
            b[bn].col = rs[i].col;
            bn++;
        }
        yeptris_recorder_free(rec);
    }
    ASSERT_GT(an, 0u);
    ASSERT_EQ(an, bn);
    for (size_t i = 0; i < an; i++) {
        ASSERT_EQ(a[i].type, b[i].type);
        ASSERT_EQ(a[i].line, b[i].line);
        ASSERT_EQ(a[i].col, b[i].col);
    }
}

TEST(Parse, FastPathLineWalkCountsLoneCR) {
    /* catch 96 (the nightly's run 38549939326): the JSON fast path's
     * line walk counted only '\n' — a lone '\r' inside a JSON-class
     * flow ("[\n \r ]" is valid JSON: \r is JSON whitespace) never
     * advanced the line, so whole mode's marks sat one line low while
     * the chunked prefix (general kernel, which walks \r) marked
     * correctly. yep_scan_advance_line is scan's SSOT — the DOM
     * builder shares the fix. */
    const char* y = "[\n \r ]|.\n---\ntop6: seven\n";
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    yeptris_recorder_feed(rec, y, strlen(y), 0);
    yeptris_recorder_feed(rec, "", 0, 1);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    ASSERT_NE(rs, nullptr);
    /* the flow's SEQ_END marks at the ']' — line 3 (after the \r
     * break), col 2 */
    int seq_end_line = -1, seq_end_col = -1;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_SEQUENCE_END && seq_end_line == -1) {
            seq_end_line = (int)rs[i].line;
            seq_end_col = (int)rs[i].col;
        }
    }
    EXPECT_EQ(seq_end_line, 3);
    EXPECT_EQ(seq_end_col, 2);
    yeptris_recorder_free(rec);
}

TEST(Parse, FastPathBoundaryCRCounts) {
    /* catch 97 (the nightly's run 38563005475): the JSON fast path's
     * line walk skipped a lone '\r' sitting exactly at the walk
     * boundary (advance_line cannot peek at p[to] — it does not know
     * the buffer end), so whole mode's flow END marked one line low
     * ("[\n  \r ]|.\n---": SEQ_END on line 2) while the chunked cut
     * (general kernel) and libyaml marked line 3. The engine's
     * jx_advance_line wrapper corrects the boundary case with its own
     * length. */
    const char* y = "[\n  \r ]|.\n---\ntop3: seven\n";
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    /* the input errors after the flow ('|.' past the close) — the
     * SEQ_END that precedes the error is what this pin checks */
    yeptris_recorder_feed(rec, y, strlen(y), 1);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    ASSERT_NE(rs, nullptr);
    int seq_end_line = -1;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_SEQUENCE_END && seq_end_line == -1) {
            seq_end_line = (int)rs[i].line;
        }
    }
    /* libyaml: the flow END lands on line 3 (after the \r break) */
    EXPECT_EQ(seq_end_line, 3);
    yeptris_recorder_free(rec);
}

TEST(Parse, FlowSingleLineSkipsNothingWithCR) {
    /* catch 98 (the nightly's run 38585830922): the JSON fast path's
     * single_line check memchr'd only for '\n' — a '{\r\r\r\r}' span
     * (valid JSON: \r is whitespace) was treated as single-line and
     * the per-event line walk never ran, so the MAP_END marked on
     * line 1 while the general kernel (and libyaml) counted four
     * breaks (MAP- at 5:1). A span carrying any \r takes the walk. */
    const char* y = "{\r\r\r\r} + \"muliweUE;\r---\n";
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    /* the input errors after the flow ('+' past the close) — the
     * MAP_END that precedes the error is what this pin checks */
    yeptris_recorder_feed(rec, y, strlen(y), 1);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    ASSERT_NE(rs, nullptr);
    int map_end_line = -1;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_MAPPING_END && map_end_line == -1) {
            map_end_line = (int)rs[i].line;
        }
    }
    /* libyaml: MAP- at 5:1 (four \r breaks) */
    EXPECT_EQ(map_end_line, 5);
    yeptris_recorder_free(rec);
}

TEST(Parse, AliasToUnplacedAnchorRejects) {
    /* catch 94 (the nightly's run 38541356075) + round 100's twin
     * (run 38590936636): an anchor whose node has not been PLACED
     * yet still resolved through the nametab, so the parse accepted
     * the document while its emit re-ordered the anchor and the
     * alias — the re-parse rejected the output. Anchors are marked
     * placed at every placement site (emit_now, the classified
     * pair's fused placement, the flow commit's subtree range) and
     * a TRUE forward reference rejects like libyaml's "found
     * undefined alias" (pinned at the bottom). */
    /* the real c94 artifact bytes. Round 101 showed the alias here
     * was BACKWARD all along: c94's rejection came from the flow
     * explicit-key drop (catch 99) — the "? &a t" key event was
     * never emitted, so &a never placed and "*a" looked forward.
     * With the key emitted the document parses and roundtrips. */
    const char c94[] =
        "\x5b\x76\x29\x31\x2e\x2e\x2e\x2c\x0d\x0d\x0d\x0d\x0d\x0d\x0d\x0d\x0d\x0d\x0d\x0d\x0d\x0d"
        "\x0d\x0d\x0d\x3f\x20\x26\x61\x0a\x74\x2c\x26\x62\x20\x0a\x3a\x20\x2a\x61\x0d\x3f\x20\x26"
        "\x61\x0a\x74\x0d\x0d\x0d\x0d\x7a\x75\x65\x5d";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(c94, sizeof(c94) - 1, &st);
    ASSERT_NE(doc, nullptr) << "the backward alias parses (catch 99's key drop fixed)";
    {
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr);
        yeptris_document_free(doc);
        st = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st);
        EXPECT_NE(doc2, nullptr) << s1;
        if (doc2 != NULL) {
            yeptris_document_free(doc2);
        }
        free(s1);
    }
    /* true forward references still reject */
    {
        const char* fwd = "[*a, &a 1]";
        st = YEPTRIS_OK;
        YeptrisDocument fwd_doc = yeptris_parse(fwd, strlen(fwd), &st);
        EXPECT_EQ(fwd_doc, nullptr) << "the forward reference must reject";
        if (fwd_doc != NULL) {
            yeptris_document_free(fwd_doc);
        }
    }
    /* backward aliases stay legal: the anchor placed before the alias */
    const char* ok = "base: &b\n  x: 1\nsame: *b\nscalar: &s hello\nref: *s\n";
    st = YEPTRIS_OK;
    doc = yeptris_parse(ok, strlen(ok), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    yeptris_document_free(doc);
    st = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_parse(s1, l1, &st);
    EXPECT_NE(doc2, nullptr) << s1;
    if (doc2 != NULL) {
        yeptris_document_free(doc2);
    }
    free(s1);
}

TEST(Parse, RecorderCarriesDanglingAlias) {
    /* the composer split's other half (#847 r101): the recorder is an
     * event consumer, not a composer — its stream carries the ALIAS
     * event for ANY name (libyaml's scanner emits it; only libyaml's
     * composer rejects), and the parse must not fail. The name rides
     * the arena for the host's resolution (the ruby materializer and
     * the py loader raise on an unknown one). */
    const char* y = "bad: *missing\n";
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 1), YEPTRIS_OK);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    size_t alen = 0;
    const char* arena = yeptris_recorder_arena(rec, &alen);
    int found = 0;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_ALIAS) {
            found = 1;
            ASSERT_LE(rs[i].value_off + rs[i].value_len, alen);
            EXPECT_EQ(rs[i].value_len, 7u);
            EXPECT_EQ(memcmp(arena + rs[i].value_off, "missing", 7), 0);
        }
    }
    EXPECT_EQ(found, 1) << y;
    yeptris_recorder_free(rec);
    /* flow: the same carry inside a flow sequence, alias before its
     * anchor (the AliasToUnplacedAnchorRejects shape) */
    const char* f = "[*a, &a 1]\n";
    rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(rec, f, strlen(f), 1), YEPTRIS_OK);
    rs = yeptris_recorder_records(rec, &n);
    arena = yeptris_recorder_arena(rec, &alen);
    found = 0;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_ALIAS) {
            found = 1;
            ASSERT_LE(rs[i].value_off + rs[i].value_len, alen);
            EXPECT_EQ(rs[i].value_len, 1u);
            EXPECT_EQ(memcmp(arena + rs[i].value_off, "a", 1), 0);
        }
    }
    EXPECT_EQ(found, 1) << f;
    yeptris_recorder_free(rec);
}

static int on_count_events(void* ctx, const YeptrisEvent* ev) {
    (void)ev;
    (*(int*)ctx)++;
    return 0;
}

TEST(Parse, UnterminatedQuoteInPrescanDefersNotErrors) {
    /* catch 104 (the nightly's run 38688200266): an UNBALANCED flow
     * span made the pre-scan walk past its bracket into the following
     * lines, where its quote branch errored on an unterminated quote
     * BEFORE the flow's first events — while the chunked feed had
     * already streamed the map open and its first entry (fuzz_feed:
     * whole n=2 / chunked n=4). The pre-scan only decides the key
     * question: an unterminated quote is NOT-A-KEY (return 0), and the
     * real parse streams the flow open and errors on the bad bytes —
     * the same point the chunked route's final parse does. The spec
     * verdict stands (yaml-1.2.2: two nodes without a separator in a
     * flow mapping reject; ns-plain-first excludes c-indicator). */
    const char* y = "{t\"{3002\"}\n--- '";
    int events = 0;
    yeptris_push_parse(y, strlen(y), on_count_events, &events);
    EXPECT_GT(events, 2) << "the flow's open events must precede the error";
}

TEST(Parse, CommentLineEndsPlainWithoutFolding) {
    /* catch 125 (the nightly's run 39034157221): a '#' opening a
     * continuation line went through yep_scan_plain as an EMPTY piece
     * that still took a fold slot -- the fold inserted its break
     * space and "a\n#" parsed as "a " where libyaml ends the scalar
     * at the comment ("a"). The continuation loop now terminates at a
     * leading '#' without folding. */
    const char* y = "a\n#";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    YeptrisNode root = yeptris_document_root(doc, 0);
    size_t vl = 99;
    const char* v = yeptris_node_value(root, &vl);
    ASSERT_NE(v, nullptr);
    EXPECT_EQ(vl, (size_t)1);
    EXPECT_EQ(v[0], 'a');
    yeptris_document_free(doc);

    /* the mid-document twin (in a map: a second root node would be
     * an error, matching libyaml): the comment still ends the value
     * and the next key is NOT swallowed into the plain */
    const char* y2 = "k: a\n# c\nj: 1\n";
    st = YEPTRIS_OK;
    doc = yeptris_parse(y2, strlen(y2), &st);
    ASSERT_NE(doc, nullptr);
    root = yeptris_document_root(doc, 0);
    YeptrisNode j = yeptris_node_map_get(root, "j", 1);
    ASSERT_NE(j, nullptr);
    v = yeptris_node_value(j, &vl);
    ASSERT_NE(v, nullptr);
    EXPECT_EQ(vl, (size_t)1);
    EXPECT_EQ(v[0], '1');
    yeptris_document_free(doc);
}

TEST(Parse, Utf16ContentBomRidesLikeUtf8) {
    /* catch 132 (the nightly's run 39058773258): UTF-16LE mark + U+FEFF
     * + U+FEFE -- the mark is consumed once and the content U+FEFF
     * rides, the SAME law the UTF-8 twin pins in
     * PushRouteLoneUtf8BomIsEmptyStream's double-BOM half (libyaml is
     * internally inconsistent: its UTF-8 path keeps the content BOM,
     * its UTF-16 reader drops it -- the diff harness carries the shape
     * as a documented divergence). */
    const char y[] = "\xff\xfe\xff\xfe\xfe\xfe";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, sizeof(y) - 1, &st);
    ASSERT_NE(doc, nullptr);
    size_t l = 0;
    const char* v = yeptris_node_value(yeptris_document_root(doc, 0), &l);
    ASSERT_NE(v, nullptr);
    EXPECT_EQ(l, (size_t)6); /* U+FEFF + U+FEFE, both 3-byte UTF-8 */
    EXPECT_EQ((unsigned char)v[0], 0xEF);
    EXPECT_EQ((unsigned char)v[3], 0xEF);
    yeptris_document_free(doc);
}

TEST(Parse, FlowQPlainPerSuite) {
    /* catch 131 (the nightly's run 39054546716): libyaml (pinned
     * 90a56d4) makes a KEY token for a flow '?' with ANY follower
     * ("[?p]" -> {p: null}), but yaml-test-suite pins the PLAIN
     * reading -- HM87 "[?x]" -> "=VAL :?x", 652Z "{ ?foo: bar }" ->
     * "=VAL :?foo" -- and the suite is the conformance bar. The diff
     * harness carries the divergence as a documented comparator
     * (yd_qflow_divergence); mid-plain '?' stays content. */
    const char* ys[] = {"[?x]", "{ ?foo: bar }"};
    for (int v = 0; v < 2; v++) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(ys[v], strlen(ys[v]), &st);
        ASSERT_NE(doc, nullptr) << ys[v];
        size_t l = 99;
        const char* sv = NULL;
        if (v == 0) {
            YeptrisNode e = yeptris_node_seq_at(yeptris_document_root(doc, 0), 0);
            sv = yeptris_node_value(e, &l);
        } else {
            YeptrisNode k = nullptr;
            YeptrisNode val = nullptr;
            ASSERT_EQ(yeptris_node_map_at(yeptris_document_root(doc, 0), 0, &k, &val), 0);
            sv = yeptris_node_value(k, &l);
        }
        ASSERT_NE(sv, nullptr);
        EXPECT_EQ(l, v == 0 ? (size_t)2 : (size_t)4);
        EXPECT_EQ(sv[0], '?'); /* the '?' rides the plain, per HM87/652Z */
        yeptris_document_free(doc);
    }
    /* mid-plain stays content either way */
    const char* y3 = "[a?b]";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y3, strlen(y3), &st);
    ASSERT_NE(doc, nullptr);
    size_t l = 0;
    const char* sv = yeptris_node_value(yeptris_node_seq_at(yeptris_document_root(doc, 0), 0), &l);
    ASSERT_NE(sv, nullptr);
    EXPECT_EQ(l, (size_t)3);
    yeptris_document_free(doc);
}

TEST(Parse, FlowQQuotedFollowerStaysPlain) {
    /* catch 149 (the nightly's run 39452709881, crash-4490f97c): the
     * flow-'?' family's QUOTED follower. libyaml's scanner makes a KEY
     * token for a flow '?' with any follower ("{?\"a\": 1}" -> key a),
     * while YAML 1.2 ns-plain-first admits it: '"' is ns-plain-safe in
     * flow, so "?\"a\"" can start a plain scalar. The suite pins the
     * plain reading for the plain followers (HM87/652Z); this case
     * follows the same rule, and the diff harness carries the
     * composition (yd_qflow_adjacent_divergence). */
    const char* y = "{?\"a\": 1}";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << y;
    YeptrisNode k = nullptr;
    YeptrisNode v = nullptr;
    ASSERT_EQ(yeptris_node_map_at(yeptris_document_root(doc, 0), 0, &k, &v), 0);
    size_t l = 0;
    const char* sv = yeptris_node_value(k, &l);
    ASSERT_NE(sv, nullptr);
    EXPECT_EQ(std::string(sv, l), "?\"a\"");
    l = 0;
    sv = yeptris_node_value(v, &l);
    ASSERT_NE(sv, nullptr);
    EXPECT_EQ(std::string(sv, l), "1");
    yeptris_document_free(doc);
}

TEST(Parse, FlowQColonKeyStaysPlain) {
    /* catch 151 (the nightly's run 39469989528, crash-575cf6ed): a flow
     * explicit key starting with ':' adjacent to a non-space. 1.2's
     * ns-plain-first admits ":cic l" as a plain scalar — the suite
     * pins that reading (HM87 "[:x]" -> "=VAL ::x"; 58MP "{x: :x}" ->
     * "=VAL ::x") — so the key is the plain scalar, never an empty key
     * plus a value. libyaml's scanner makes a VALUE token of the
     * leading ':' instead; the diff harness carries the composition
     * (yd_qflow_colon_divergence). */
    const char* y = "{?\n:cic l}";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << y;
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_EQ(yeptris_node_map_count(root), 1u);
    YeptrisNode k = nullptr;
    YeptrisNode v = nullptr;
    ASSERT_EQ(yeptris_node_map_at(root, 0, &k, &v), 0);
    size_t l = 0;
    const char* sv = yeptris_node_value(k, &l);
    ASSERT_NE(sv, nullptr);
    EXPECT_EQ(std::string(sv, l), ":cic l");
    EXPECT_EQ(yeptris_node_kind(v), YEPTRIS_NODE_SCALAR);
    l = 99;
    (void)yeptris_node_value(v, &l);
    EXPECT_EQ(l, (size_t)0);
    yeptris_document_free(doc);
}

TEST(Parse, KeepChompIgnoresBreaklessEofFragment) {
    /* catch 130 (the nightly's run 39050759339): keep-chomping counted
     * the final blank line even though it carries NO break at EOF --
     * "|+\n " parsed as "\n" where libyaml ends the empty scalar at
     * "". Complete blank lines keep their breaks ("|+\n\n\n" is
     * "\n\n", oracle-checked). */
    const char* y = "|+\n ";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr);
    size_t l = 99;
    const char* v = yeptris_node_value(yeptris_document_root(doc, 0), &l);
    (void)v;
    EXPECT_EQ(l, (size_t)0); /* nothing to keep: the fragment has no break */
    yeptris_document_free(doc);

    /* two COMPLETE blank lines keep both breaks */
    const char* y2 = "|+\n\n\n";
    st = YEPTRIS_OK;
    doc = yeptris_parse(y2, strlen(y2), &st);
    ASSERT_NE(doc, nullptr);
    l = 0;
    v = yeptris_node_value(yeptris_document_root(doc, 0), &l);
    ASSERT_NE(v, nullptr);
    EXPECT_EQ(l, (size_t)2);
    yeptris_document_free(doc);
}

TEST(Parse, CommentInternalBreakArmsLineStart) {
    /* catch 133 (the nightly's run 39062394941): the comment-internal
     * NEL/LS/PS branch ended the comment but left the line-start state
     * disarmed -- the post-break '#' read as content, the ']' inside
     * it closed the scan's flow while the engine's stayed open, and
     * the next --- cut landed inside that flow ("{\n#\u2029#]\n---"
     * whole 2 / chunked 3). Ending a comment at a multibyte break arms
     * the same line-start state as the main path's break branches. */
    const char* ys[] = {"{\n#\xe2\x80\xa9#]\n---\n{[{\"\"][{\"\"",
                        "{\n#\xc2\x85#]\n---\n{[{\"\"][{\"\""};
    for (int v = 0; v < 2; v++) {
        const char* y = ys[v];
        size_t ylen = strlen(y);

        size_t whole_n = 0;
        {
            YeptrisRecorder rec = yeptris_recorder_new();
            ASSERT_NE(rec, nullptr);
            (void)yeptris_recorder_feed(rec, y, ylen, 1);
            (void)yeptris_recorder_records(rec, &whole_n);
            yeptris_recorder_free(rec);
        }

        /* the harness's law: a rejected feed ends the stream */
        size_t chunked_n = 0;
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        for (size_t i = 0; i < ylen; i++) {
            YeptrisStatus fst = yeptris_recorder_feed(rec, y + i, 1, i + 1 == ylen);
            size_t n = 0;
            (void)yeptris_recorder_records(rec, &n);
            chunked_n += n;
            if (fst != YEPTRIS_OK) {
                break;
            }
        }
        yeptris_recorder_free(rec);
        EXPECT_EQ(chunked_n, whole_n) << "break variant " << v;
    }
}

TEST(Parse, ExplicitKeySiblingDashColonKeepsNullPair) {
    /* catch 128 (the nightly's run 39045959147): the '?'-fix's dash
     * carve-out was too coarse -- "-:" is a dash with a NON-SPACE
     * follower, a plain key "-" and never the pending key's content
     * ("?\n-:" and the CR twin lost the {null: null} pair, one pair
     * where libyaml yields two). A dash+space seq entry stays the
     * key's content (the catch-38154662070 shape, still pinned). */
    const char* ys[] = {"?\n-:", "?\r-:"};
    for (int v = 0; v < 2; v++) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(ys[v], strlen(ys[v]), &st);
        ASSERT_NE(doc, nullptr) << ys[v];
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
        EXPECT_EQ(yeptris_node_map_count(root), (size_t)2);
        size_t l = 99;
        YeptrisNode k, val;
        ASSERT_EQ(yeptris_node_map_at(root, 0, &k, &val), YEPTRIS_OK);
        (void)yeptris_node_value(k, &l);
        EXPECT_EQ(l, (size_t)0); /* the null key survived */
        ASSERT_EQ(yeptris_node_map_at(root, 1, &k, &val), YEPTRIS_OK);
        const char* sv = yeptris_node_value(k, &l);
        ASSERT_NE(sv, nullptr);
        EXPECT_EQ(l, (size_t)1);
        EXPECT_EQ(sv[0], '-');
        yeptris_document_free(doc);
    }
}

TEST(Parse, ExplicitKeySiblingQLineKeepsNullPair) {
    /* catch 127 (the nightly's run 39041682907): a '?'-led line at the
     * pending explicit key's own column was swallowed as the key's
     * CONTENT (the continuation condition excluded only ':'), so the
     * pending pair lost its null value -- "?\n?:" parsed as one pair
     * where libyaml yields two ({null: null} and {"?": null}). A
     * same-column '?' line is never content: indicator or plain-key
     * pair alike, the pending key completes (null value) and the main
     * loop re-dispatches the line. The CR twin rides the same law. */
    const char* ys[] = {"?\n?:", "?\r?:"};
    for (int v = 0; v < 2; v++) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(ys[v], strlen(ys[v]), &st);
        ASSERT_NE(doc, nullptr) << ys[v];
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
        EXPECT_EQ(yeptris_node_map_count(root), (size_t)2);
        /* pair 1: null => null (a null node's value is the empty
         * string, not nullptr) */
        YeptrisNode k1, v1;
        ASSERT_EQ(yeptris_node_map_at(root, 0, &k1, &v1), YEPTRIS_OK);
        size_t l = 99;
        (void)yeptris_node_value(k1, &l);
        EXPECT_EQ(l, (size_t)0);
        (void)yeptris_node_value(v1, &l);
        EXPECT_EQ(l, (size_t)0);
        /* pair 2: "?" => null */
        ASSERT_EQ(yeptris_node_map_at(root, 1, &k1, &v1), YEPTRIS_OK);
        const char* sv = yeptris_node_value(k1, &l);
        ASSERT_NE(sv, nullptr);
        EXPECT_EQ(l, (size_t)1);
        EXPECT_EQ(sv[0], '?');
        yeptris_document_free(doc);
    }
}

TEST(Parse, DocEndMarkerLoneCRBreaksTheLine) {
    /* catch 103 (the nightly's run 38684686593): the "..." marker's
     * trailing-content check skipped '\r' as whitespace, so the next
     * line's "---" read as junk on the marker's own line — the whole
     * parse of "...\r---\n" errored while the chunked feed's boundary
     * split the lines correctly (fuzz_feed: whole st=1 / chunked st=0).
     * A lone '\r' is a line break: the follower set accepts it. */
    const char* y = "...\r---\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_NE(doc, nullptr) << y;
    yeptris_document_free(doc);
    /* trailing junk after a plain break still rejects */
    const char* bad = "... ---\n";
    st = YEPTRIS_OK;
    YeptrisDocument bad_doc = yeptris_parse(bad, strlen(bad), &st);
    EXPECT_EQ(bad_doc, nullptr) << bad;
    if (bad_doc != NULL) {
        yeptris_document_free(bad_doc);
    }
}

TEST(Parse, FusedNestedFlowOpenMarkIsTheOpener) {
    /* catch 122 (the nightly's run 39027960012): the fused JSON-class
     * walk's NESTED opener marked one column right -- "(i + 1 - ls) + 1"
     * is one past the indicator -- while the outer opener and the
     * general kernel mark the opener itself. A >=24-byte span routes
     * fused while the <24-byte chunked prefix routes general, so "[[]"
     * marked the inner SEQ_START 1:3 (whole) vs 1:2 (chunked). The
     * chunking identity cannot pin it (byte chunks cut the span the
     * same way both sides), so assert the mark itself. */
    /* the spaces pad the span past the 24-byte fused threshold without
     * changing the tree; printable bytes only (the recorder's charset
     * gate now refuses the raw 0x05/0x00 controls the old fuzz artifact
     * carried — issue #2020) */
    std::string y = "[[]";
    y.append(20, ' ');
    y += "]";
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    (void)yeptris_recorder_feed(rec, y.data(), y.size(), 1);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    ASSERT_GE(n, (size_t)4);
    EXPECT_EQ(rs[2].type, YEPTRIS_EV_SEQUENCE_START);
    EXPECT_EQ(rs[2].line, 1u);
    EXPECT_EQ(rs[2].col, 1u); /* the outer '[' */
    EXPECT_EQ(rs[3].type, YEPTRIS_EV_SEQUENCE_START);
    EXPECT_EQ(rs[3].line, 1u);
    EXPECT_EQ(rs[3].col, 2u); /* the inner '[' -- not one past it */
    yeptris_recorder_free(rec);
}

TEST(Parse, PushRouteLoneUtf8BomIsEmptyStream) {
    /* catch 121 (the nightly's run 39024454385): the engine front-end
     * exempted UTF-8 heads ("a UTF-8 U+FEFF may be content") because
     * parse.c/values.c pre-strip -- so the raw entries (push, the
     * libyaml differential) parsed a lone EF BB BF as a U+FEFF scalar
     * where libyaml's reader ends an empty stream (fuzz_diff:
     * +STR/=VAL/-STR vs +STR/-STR). The front-end now runs once per
     * engine and strips ANY head BOM; the pre-stripping callers mark
     * it done, and later chunked runs never re-sniff (a mid-stream
     * U+FEFF is content -- iterparse chunk heads). */
    const char bom[] = "\xef\xbb\xbf";
    int events = 0;
    YeptrisStatus st = yeptris_push_parse(bom, sizeof(bom) - 1, on_count_events, &events);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(events, 2); /* STREAM_START + STREAM_END, no document */

    /* the second BOM is content: the mark is consumed once */
    const char two[] = "\xef\xbb\xbf\xef\xbb\xbfk";
    events = 0;
    st = yeptris_push_parse(two, sizeof(two) - 1, on_count_events, &events);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(events, 5); /* stream, doc, scalar U+FEFFk, doc-end, stream */

    /* the parse route pre-strips and marks the engine: the second BOM
     * still rides content there, and the DOM route's lone-BOM stream
     * is empty the same way */
    YeptrisStatus st2 = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(two, sizeof(two) - 1, &st2);
    ASSERT_NE(doc, nullptr);
    yeptris_document_free(doc);
    st2 = YEPTRIS_OK;
    doc = yeptris_parse(bom, sizeof(bom) - 1, &st2);
    /* all mark, no bytes: the empty-input law (doc NULL, status OK) */
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(st2, YEPTRIS_OK);
}

TEST(Parse, PushRouteLoneUtf16BomIsEmptyStream) {
    /* catch 113 (the nightly's run 38997741246): the push event route
     * had no encoding front-end -- parse.c and the value drains sniff
     * + transcode, push_parse fed raw bytes to the engine, and a lone
     * UTF-16LE BOM parsed as a garbage scalar where libyaml's reader
     * yields an empty stream (fuzz_diff: +STR/=VAL/-STR vs +STR/-STR).
     * The front-end now rides push_parse too. */
    const char bom[] = "\xff\xfe";
    int events = 0;
    YeptrisStatus st = yeptris_push_parse(bom, sizeof(bom) - 1, on_count_events, &events);
    EXPECT_EQ(st, YEPTRIS_OK);
    /* STREAM_START + STREAM_END only: the mark is all encoding, no
     * document (libyaml reader parity) */
    EXPECT_EQ(events, 2);
}

TEST(Parse, EncodingTwinBomOnlyFirstLineReadsTheSame) {
    /* #867 (the r101 artifact crash-c409923b): a BOM-only first line
     * followed by <BOM><U+FEFF> lines must read identically in every
     * input encoding -- the encoding front-end strips exactly ONE
     * mark and the rest rides as content on every route (lazy tape /
     * fused runner, eager DOM / engine, push, drain). The 22-byte
     * UTF-16BE artifact and its UTF-8 twin carry the same logical
     * content: mark + L1=<BOM> + L2..L4=<BOM><U+FEFF> (L4 breakless),
     * so the value is 7 U+FEFF in fold groups [1][2][2][2] and the
     * serialized bytes of all four (2 encodings x 2 routes) match. */
    const unsigned char be[] = {0xFE, 0xFF, 0xFE, 0xFF, 0x00, 0x0A, 0xFE, 0xFF, 0xFE, 0xFF, 0x00,
                                0x0A, 0xFE, 0xFF, 0xFE, 0xFF, 0x00, 0x0A, 0xFE, 0xFF, 0xFE, 0xFF};
    /* the UTF-8 twin: mark + the same post-mark content units */
    const char u8[] = "\xef\xbb\xbf"
                      "\xef\xbb\xbf\x0a"
                      "\xef\xbb\xbf\xef\xbb\xbf\x0a"
                      "\xef\xbb\xbf\xef\xbb\xbf\x0a"
                      "\xef\xbb\xbf\xef\xbb\xbf";
    /* BOM SP <BOM><BOM> SP <BOM><BOM> SP <BOM><BOM> -- 7 U+FEFF folded */
    const char want[] = "\xef\xbb\xbf \xef\xbb\xbf\xef\xbb\xbf \xef\xbb\xbf\xef\xbb\xbf "
                        "\xef\xbb\xbf\xef\xbb\xbf";
    char* ser[4] = {NULL, NULL, NULL, NULL};
    size_t ser_len[4] = {0, 0, 0, 0};
    for (int i = 0; i < 4; i++) {
        const char* buf = (i % 2 == 0) ? (const char*)be : u8;
        size_t len = (i % 2 == 0) ? sizeof(be) : sizeof(u8) - 1;
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc =
            (i < 2) ? yeptris_parse(buf, len, &st) : yeptris_parse_eager_ex(buf, len, NULL, &st);
        ASSERT_NE(doc, nullptr) << "route " << i << " st " << (int)st;
        ASSERT_EQ(st, YEPTRIS_OK) << "route " << i;
        ASSERT_EQ(yeptris_document_count(doc), 1u) << "route " << i;
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        size_t vlen = 0;
        const char* v = yeptris_node_value(root, &vlen);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(vlen, sizeof(want) - 1) << "route " << i;
        EXPECT_EQ(memcmp(v, want, sizeof(want) - 1), 0) << "route " << i;
        ser[i] = yeptris_serialize(doc, &ser_len[i]);
        ASSERT_NE(ser[i], nullptr);
        yeptris_document_free(doc);
    }
    for (int i = 1; i < 4; i++) {
        ASSERT_NE(ser[i], (char*)NULL);
        EXPECT_EQ(ser_len[i], ser_len[0]) << "route " << i;
        EXPECT_EQ(memcmp(ser[i], ser[0], ser_len[0]), 0) << "route " << i;
        free(ser[i]);
    }
    free(ser[0]);
}

TEST(Parse, BomOnlyFirstLineBomIsContent) {
    /* #867's minimal shape: mark + <BOM> LF <BOM><BOM> LF. The head
     * EF BB BF is the mark (catch 121: ANY head BOM is a mark); the
     * BOM that follows it is L1's CONTENT, not a second mark -- the
     * value keeps all 3 content BOMs folded as <BOM> SP <BOM><BOM>. */
    const char in[] = "\xef\xbb\xbf\xef\xbb\xbf\x0a\xef\xbb\xbf\xef\xbb\xbf\x0a";
    const char want[] = "\xef\xbb\xbf \xef\xbb\xbf\xef\xbb\xbf";
    for (int eager = 0; eager < 2; eager++) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = eager ? yeptris_parse_eager_ex(in, sizeof(in) - 1, NULL, &st)
                                    : yeptris_parse(in, sizeof(in) - 1, &st);
        ASSERT_NE(doc, nullptr) << "eager " << eager;
        ASSERT_EQ(yeptris_document_count(doc), 1u);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        size_t vlen = 0;
        const char* v = yeptris_node_value(root, &vlen);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(vlen, sizeof(want) - 1) << "eager " << eager;
        EXPECT_EQ(memcmp(v, want, sizeof(want) - 1), 0) << "eager " << eager;
        yeptris_document_free(doc);
    }
}

TEST(Parse, FlowKeyColonAfterTabsDefers) {
    /* catch 114 (the nightly's run 39001396706): the fast path's key
     * deferral skipped only SPACES between the flow and the colon --
     * "[]\t\t: |-" committed the flow and then errored on the colon
     * it could not read as a key separator, while the sub-24-byte
     * chunk run took the general kernel and parsed the pair. The
     * deferral skips tabs too. */
    const char* y = "[]\t\t: |-\n---\t-\t\r}\n\t\t\t[] ";
    int events = 0;
    yeptris_push_parse(y, strlen(y), on_count_events, &events);
    /* both framings now reach the same verdict -- the pair parses or
     * errors identically; the corpus file pins the identity */
    EXPECT_GT(events, 0);
}

TEST(Parse, FlowKeyAfterEmptyValueClosesThePair) {
    /* the nightly's crash-c0169e98 (run 39432839624): a block value
     * with nothing inline ("a:") followed by a flow collection that is
     * itself a KEY ("{----}: 1"). The flow-at-the-parent-column arm
     * took the collection as the pending VALUE, then errored on its
     * key colon and emitted {"a": {----: null}, "1": null}. A flow
     * followed by a same-line ':' is a key of the PARENT map: the
     * pending value closes empty first, then the main loop owns the
     * line. */
    {
        const char* y = "a:\n{----}: 1\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(yeptris_node_map_count(root), 2u);
        YeptrisNode k0 = nullptr, v0 = nullptr;
        ASSERT_EQ(yeptris_node_map_at(root, 0, &k0, &v0), 0);
        EXPECT_EQ(val(k0), "a");
        EXPECT_EQ(val(v0), "");
        YeptrisNode k1 = nullptr, v1 = nullptr;
        ASSERT_EQ(yeptris_node_map_at(root, 1, &k1, &v1), 0);
        EXPECT_EQ(yeptris_node_kind(k1), YEPTRIS_NODE_MAPPING);
        EXPECT_EQ(map_str(k1, "----"), "");
        EXPECT_EQ(val(v1), "1");
        yeptris_document_free(doc);
    }
    /* the flow-at-the-parent-column VALUE form still rides ("k:\n[a]") */
    {
        const char* y = "a:\n[1]\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        YeptrisNode v0 = yeptris_node_map_get(root, "a", 1);
        ASSERT_NE(v0, nullptr);
        EXPECT_EQ(yeptris_node_kind(v0), YEPTRIS_NODE_SEQUENCE);
        EXPECT_EQ(val(yeptris_node_seq_at(v0, 0)), "1");
        yeptris_document_free(doc);
    }
    /* the anchored empty value keeps its anchor when the flow key
     * follows (libyaml's "&x" event on the empty scalar) */
    {
        const char* y = "k-:\n--: &x\n{----}:\n ";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(NULL, NULL);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(yeptris_node_map_count(root), 3u);
        YeptrisNode k1 = nullptr, v1 = nullptr;
        ASSERT_EQ(yeptris_node_map_at(root, 1, &k1, &v1), 0);
        EXPECT_EQ(val(k1), "--");
        EXPECT_EQ(val(v1), "");
        size_t al = 0;
        const char* a = yeptris_node_anchor(v1, &al);
        EXPECT_EQ(std::string(a ? a : "", al), "x");
        yeptris_document_free(doc);
    }
}

TEST(Emit, FlowAliasTrailingColonUnserializable) {
    /* catch 120 (the nightly's run 39021984786): "a: &n: 1\n? k: *n:\n: v"
     * parsed fine, but the emitter flow-rendered the explicit key and the
     * re-parse truncated the alias -- in flow a trailing ':' is the
     * key/value separator ("*n:}" names "n"), so the block definition
     * "n:" went unmatched ("alias references an undefined anchor").
     * Anchors have no quoting: the document has no safe flow spelling,
     * so serialize refuses (the established "&\""/bang/question anchor
     * vein). The block-only spelling still round-trips byte-stably. */
    const char* y = "a: &n: 1\n? k: *n:\n: v\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t l1 = 7;
    char* s1 = yeptris_serialize(doc, &l1);
    EXPECT_EQ(s1, nullptr);
    yeptris_document_free(doc);

    /* the block spelling: the alias name keeps its trailing colon at
     * EOL (2SXE) and round-trips */
    const char* y2 = "a: &n: 1\nb: *n:\n";
    doc = yeptris_parse(y2, strlen(y2), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    l1 = 0;
    s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    yeptris_document_free(doc);
    doc = yeptris_parse(s1, l1, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc, &l2);
    ASSERT_NE(s2, nullptr);
    EXPECT_EQ(l1, l2);
    EXPECT_EQ(memcmp(s1, s2, l1), 0);
    free(s1);
    free(s2);
    yeptris_document_free(doc);
}

TEST(Emit, BlockKeyWithBomContentRidesSimple) {
    /* catch 116 (the nightly's run 39005989761): a tagged single-line
     * block key whose content carries U+FEFF was promoted to the
     * explicit "? key" form, but sc_route demoted its render to
     * double-quoted (the BOM re-parses as an encoding mark) -- round
     * two parsed a QUOTED key and rode simple, one render behind.
     * The promotion consults sc_dq_forced: DQ-demoting content rides
     * simple from the start. */
    const char* y = ":\n! |-\n \xef\xbb\xbf";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    ASSERT_NE(s1, nullptr);
    yeptris_document_free(doc);
    doc = yeptris_parse(s1, l1, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t l2 = 0;
    char* s2 = yeptris_serialize(doc, &l2);
    ASSERT_NE(s2, nullptr);
    EXPECT_EQ(l1, l2);
    EXPECT_EQ(memcmp(s1, s2, l1), 0);
    free(s1);
    free(s2);
    yeptris_document_free(doc);
}

TEST(Parse, TabContinuationInLenientTapeDefersToEngine) {
    /* catch 118 (the nightly's round 120, run 39013934405): a giant
     * flow key pushed the doc past the tape walk's 256-byte classify
     * budget; the tab-led continuation line inside the flow was
     * separation to the walk but INDENTATION to the marshal drain's
     * engine -- parse accepted, marshal refused ("tab character used
     * as indentation"), breaking parseable-must-marshal. The lenient
     * walk now defers newline+col-0-tab spans to the engine, whose
     * Y79Y#4 law rejects them (the suite's conformance bar). */
    std::string y = "{}: {\"" + std::string(254, '-') + "\":\n\t\"\"}";
    const YeptrisParseOptions opts = {YEPTRIS_SCHEMA_11_COMPAT, 0, 0, 0, 0};
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_ex(y.data(), y.size(), &opts, &st);
    EXPECT_EQ(doc, nullptr) << st;

    char* out = NULL;
    size_t olen = 0;
    YeptrisStatus ms = yeptris_marshal(y.data(), y.size(), YEPTRIS_SCHEMA_11_COMPAT,
                                       YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
    yeptris_marshal_free(out);
    EXPECT_NE(ms, YEPTRIS_OK);
}

TEST(Parse, MalformedDirectiveNameErrors) {
    /* catch 115 (the nightly's run 39003631538): a directive line's
     * name was never validated -- "%]" rode as a legal directive line
     * whose DOCUMENT_START inclusion (the leading-directive-lines
     * mark) diverged across the step boundary: the whole parse marked
     * doc 2 at the directive's line, the chunked at the '---' (whole
     * 3:1 vs chunked 4:1). libyaml: the name is [0-9A-Za-z_-]+
     * followed by a blank or EOL; anything else errors. */
    const char* y = "-[\"\n...\n%\"]\n---\n";
    int events = 0;
    YeptrisStatus st = yeptris_push_parse(y, strlen(y), on_count_events, &events);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
}

TEST(Parse, StrayFlowCloseDefersNotErrors) {
    /* catch 111 (the nightly's run 38992357043): the pre-scan's ']'/'}'
     * handlers read stk[n-1] with no n==0 guard -- a stray flow close
     * after a balanced flow read out of bounds and aborted the pre-
     * scan before a single event emitted, while the chunked feed had
     * already committed the prefix runs (whole n=2 vs chunked n=4).
     * A stray close or kind mismatch defers to the general path. */
    const char* y = "{\"\":\"{\"}\n---\n\"]";
    size_t ylen = strlen(y);

    size_t whole_n = 0;
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        (void)yeptris_recorder_feed(rec, y, ylen, 1);
        (void)yeptris_recorder_records(rec, &whole_n);
        yeptris_recorder_free(rec);
    }

    size_t chunked_n = 0;
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    for (size_t i = 0; i < ylen; i++) {
        (void)yeptris_recorder_feed(rec, y + i, 1, i + 1 == ylen);
        size_t n = 0;
        (void)yeptris_recorder_records(rec, &n);
        chunked_n += n; /* records() resets at every feed entry */
    }
    yeptris_recorder_free(rec);
    EXPECT_EQ(chunked_n, whole_n);
}

TEST(Parse, FlowValueOpenerMatchesAcrossChunkings) {
    /* catch 110 (the nightly's run 38989832309): "k: {" -- the ':'
     * arrived with tok_start clear, so no token-state rule could open
     * the flow and the cut landed INSIDE the '---' marker ("k: {\n--"
     * | "- [\"\"]}"): the whole parse errored at 2:8, the chunked at
     * 2:1 -- one event apart. The scan cannot separate a flow opener
     * from a content brace locally, so every opener counts and the
     * directive law rides the hoisted '%' case instead of the block
     * branch. */
    const char* y = "k: {\n--- [\"\"}";
    size_t ylen = strlen(y);

    size_t whole_n = 0;
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        (void)yeptris_recorder_feed(rec, y, ylen, 1);
        (void)yeptris_recorder_records(rec, &whole_n);
        yeptris_recorder_free(rec);
    }

    size_t chunked_n = 0;
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    for (size_t i = 0; i < ylen; i++) {
        (void)yeptris_recorder_feed(rec, y + i, 1, i + 1 == ylen);
        size_t n = 0;
        (void)yeptris_recorder_records(rec, &n);
        chunked_n += n; /* records() resets at every feed entry */
    }
    yeptris_recorder_free(rec);
    EXPECT_EQ(chunked_n, whole_n);
}

TEST(Parse, MultibyteBreakCommentMatchesAcrossChunkings) {
    /* catch 119 (the nightly's run 39018460981): "[\u2029#]\n---\n" --
     * the engine normalizes LS/PS/NEL to \n before the parse, so the
     * '#' opens a comment that eats the ']'. The scan walked raw bytes
     * and (a) broke on none of the multibyte breaks -- its 0xC2/0xE2
     * compares were dead on a signed char -- and (b) even with the
     * break fixed, the '#' prev-byte test saw 0xA9, not a break, so
     * the ']' closed a flow the engine still had open and the cut
     * landed on the '---' inside that flow (whole: depth error 4:1998,
     * chunked: error 3:1). The scan now breaks on NEL/LS/PS with an
     * at_break flag carrying the line-start truth across the multibyte
     * gap. */
    const char* y3[] = {
        "[\xE2\x80\xA9#]\n---\n\"\"[{\"\"[{\"\"[{", /* PS */
        "[\xE2\x80\xA8#]\n---\n\"\"[{\"\"[{\"\"[{", /* LS */
        "[\xC2\x85#]\n---\n\"\"[{\"\"[{\"\"[{",     /* NEL */
    };
    for (int v = 0; v < 3; v++) {
        const char* y = y3[v];
        size_t ylen = strlen(y);

        size_t whole_n = 0;
        {
            YeptrisRecorder rec = yeptris_recorder_new();
            ASSERT_NE(rec, nullptr);
            (void)yeptris_recorder_feed(rec, y, ylen, 1);
            (void)yeptris_recorder_records(rec, &whole_n);
            yeptris_recorder_free(rec);
        }

        size_t chunked_n = 0;
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        for (size_t i = 0; i < ylen; i++) {
            (void)yeptris_recorder_feed(rec, y + i, 1, i + 1 == ylen);
            size_t n = 0;
            (void)yeptris_recorder_records(rec, &n);
            chunked_n += n; /* records() resets at every feed entry */
        }
        yeptris_recorder_free(rec);
        EXPECT_EQ(chunked_n, whole_n) << "break variant " << v;
    }
}

TEST(Parse, FlowOpenerAfterAnchorMatchesAcrossChunkings) {
    /* catch 109 (the nightly's run 38898618551): an anchor/tag/alias
     * name ends at a flow indicator -- "&b[" is a real flow open with
     * tok_start clear -- so the token-start gate left the scan in
     * block across the flow and the cut landed inside it (after the
     * lone-CR run, before the marker): the whole parse streamed 44
     * events before its error and the chunked 12 fewer. Every opener
     * counts again. */
    const char* y = "&b[^?\r\r\r---\n";
    size_t ylen = strlen(y);

    size_t whole_n = 0;
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        (void)yeptris_recorder_feed(rec, y, ylen, 1);
        (void)yeptris_recorder_records(rec, &whole_n);
        yeptris_recorder_free(rec);
    }

    size_t chunked_n = 0;
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    for (size_t i = 0; i < ylen; i++) {
        (void)yeptris_recorder_feed(rec, y + i, 1, i + 1 == ylen);
        size_t n = 0;
        (void)yeptris_recorder_records(rec, &n);
        chunked_n += n; /* records() resets at every feed entry */
    }
    yeptris_recorder_free(rec);
    EXPECT_EQ(chunked_n, whole_n);
}

TEST(Parse, FlowAcrossDocMarkerErrorBoundaryMatchesAcrossChunkings) {
    /* catch 108 (the nightly's run 38834514526): a '[' after a
     * block-plain word opened no flow in the cut scanner, so the cut
     * landed inside the flow (at the '---' marker) and the chunked
     * error boundary sat a line above the whole parse's ("unexpected
     * parser state" 2:1 vs 3:4). Every opener counts again -- a
     * missed cut degrades toward whole-parse semantics, the
     * invariant's safe direction. */
    const char* y = "[\n---\n\"\"{]";
    size_t ylen = strlen(y);

    size_t whole_n = 0;
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        (void)yeptris_recorder_feed(rec, y, ylen, 1);
        (void)yeptris_recorder_records(rec, &whole_n);
        yeptris_recorder_free(rec);
    }

    size_t chunked_n = 0;
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    for (size_t i = 0; i < ylen; i++) {
        (void)yeptris_recorder_feed(rec, y + i, 1, i + 1 == ylen);
        size_t n = 0;
        (void)yeptris_recorder_records(rec, &n);
        chunked_n += n; /* records() resets at every feed entry */
    }
    yeptris_recorder_free(rec);
    EXPECT_EQ(chunked_n, whole_n);
}

TEST(Parse, DirectiveAfterDocEndMatchesAcrossChunkings) {
    /* catch 107 (the nightly's run 38768645888): the cut scanner's
     * directive handling lived inside its block-context branch, so a
     * brace over-count ("U{" keeps the scan "in flow" forever) hid
     * the '%' marker: the cut landed between the directive and its
     * '---' and the intermediate run rejected a legal multi-document
     * stream while the whole parse accepted. The '%' case is hoisted
     * out of the block branch — a directive pairs with its '---'
     * regardless of the brace count. */
    const char* y = "U{\n...\n%TAG ! t/\n---\nv\n";
    size_t ylen = strlen(y);

    size_t whole_n = 0;
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        ASSERT_EQ(yeptris_recorder_feed(rec, y, ylen, 1), YEPTRIS_OK);
        (void)yeptris_recorder_records(rec, &whole_n);
        yeptris_recorder_free(rec);
    }
    ASSERT_GT(whole_n, 0u);

    /* byte-at-a-time feeds: every cut the scanner can pick */
    size_t chunked_n = 0;
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    for (size_t i = 0; i < ylen; i++) {
        ASSERT_EQ(yeptris_recorder_feed(rec, y + i, 1, i + 1 == ylen), YEPTRIS_OK) << i;
        size_t n = 0;
        (void)yeptris_recorder_records(rec, &n);
        chunked_n += n; /* records() resets at every feed entry */
    }
    yeptris_recorder_free(rec);
    EXPECT_EQ(chunked_n, whole_n);
}

TEST(Parse, UnterminatedFlowEventStreamsMatchAcrossChunkings) {
    /* catch 102 (the nightly's run 38678519554): an unterminated flow
     * at final input errored in the PRE-SCAN — before the flow's first
     * events — while the chunked feed had already streamed MAP_START +
     * the first entry (the deferral boundary landed between them), so
     * the whole and chunked event streams diverged at the error
     * boundary (fuzz_feed's identity invariant; the real artifact
     * rides in corpus/feed/ for the CI replay). The pre-scan now
     * defers in BOTH modes — the whole parse streams the flow open
     * too — and the flow plain fold ends at real document markers
     * ('%' lines stay content mid-flow: XLQ9/UT92). */
    const char* y = "Fatal:\n  Unknown variable \"bar\": {b\"\n--- ";
    int events = 0;
    yeptris_push_parse(y, strlen(y), on_count_events, &events);
    EXPECT_GT(events, 2) << "the flow's open events must precede the error";
}

TEST(Parse, FlowColonDirectlyBeforeQuotedValue) {
    /* catch 101 (the nightly's run 38673766448): the flow pre-scan's
     * separating-':' rule required a blank or flow-indicator follower,
     * so ':"["' — a colon directly before a quoted value, valid JSON
     * and YAML flow — read as mid-token: the value's quotes stopped
     * being scanned as strings and the value's CLOSE quote surfaced
     * as an unterminated opener ("unterminated quoted scalar"). The
     * lazy tape route (256-byte budget, then the lenient walk)
     * accepted while the marshal route's kernel rejected — a
     * parseable input failed yeptris_marshal. Quoted followers keep
     * the pre-scan in token-start state. */
    const char* y = ": {\"k\"\t:\"[\"}";
    const YeptrisParseOptions opts = {YEPTRIS_SCHEMA_11_COMPAT, 0, 0, 0, 0};
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_ex(y, strlen(y), &opts, &st);
    ASSERT_NE(doc, nullptr) << y;
    char* out = NULL;
    size_t olen = 0;
    st = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS, &out,
                         &olen);
    EXPECT_EQ(st, YEPTRIS_OK) << "parseable input must marshal";
    yeptris_marshal_free(out);
    yeptris_document_free(doc);
}

TEST(Parse, ExplicitKeySeparatorOnLaterLine) {
    /* catch 161 (the nightly's round 14, run 39545175099,
     * crash-8e502adb): "{?{a}\n:b}" — an explicit '?'-key entry whose
     * separator follows on a LATER line (s-separate spans breaks in
     * flow). The post-node colon law never sees a colon at the node
     * start, so ":b" parsed as a fresh plain entry and the pending
     * entry lost its value (libyaml: key {a: null}, value "b"). The
     * loop top now consumes the separator when an explicit-key entry
     * is pending. */
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    const char* y = "{?{a}\n:b}";
    ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    size_t alen = 0;
    const char* arena = yeptris_recorder_arena(rec, &alen);
    (void)alen;
    std::vector<std::pair<uint8_t, std::string>> evs;
    for (size_t i = 0; i < n; i++) {
        std::string v;
        if (rs[i].type == YEPTRIS_EV_SCALAR) {
            v.assign(arena + rs[i].value_off, rs[i].value_len);
        }
        if (rs[i].type != YEPTRIS_EV_SCALAR && rs[i].type != YEPTRIS_EV_MAPPING_START &&
            rs[i].type != YEPTRIS_EV_MAPPING_END) {
            continue; /* stream/document framing rides out */
        }
        evs.emplace_back(rs[i].type, v);
    }
    const uint8_t S = YEPTRIS_EV_SCALAR, MS = YEPTRIS_EV_MAPPING_START, ME = YEPTRIS_EV_MAPPING_END;
    ASSERT_EQ(evs.size(), 7u); /* stream/doc ends filtered out */
    EXPECT_EQ(evs[0].first, MS);
    EXPECT_EQ(evs[1].first, MS); /* the key collection */
    EXPECT_EQ(evs[2].first, S);
    EXPECT_EQ(evs[2].second, "a");
    EXPECT_EQ(evs[3].first, S); /* its null value */
    EXPECT_EQ(evs[3].second, "");
    EXPECT_EQ(evs[4].first, ME);
    EXPECT_EQ(evs[5].first, S);
    EXPECT_EQ(evs[5].second, "b"); /* the later-line separator's value */
    EXPECT_EQ(evs[6].first, ME);
    yeptris_recorder_free(rec);
}

TEST(Parse, ExplicitKeyJsonColonInSeqPair) {
    /* #671: "[? &a :b,]" — a flow sequence single-pair whose explicit
     * key is a props-only node. The entry separator ':' may sit flush
     * against the value (the JSON-style "{a:b}" law); the map frame's
     * pending-key law consumed it, but the seq pair-wrap read it as
     * plain content (":b"). The pair wrap now marks the explicit-key
     * pairs and consumes their separator; an IMPLICIT key's separator
     * is already spent at the value slot, so "[s: :v]" keeps its
     * leading-colon plain (the HM87 law; libyaml rejects it — a
     * documented split, not a carry). */
    auto scalar_values = [](YeptrisRecorder rec, size_t* n_out) {
        std::vector<std::string> vals;
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        size_t alen = 0;
        const char* arena = yeptris_recorder_arena(rec, &alen);
        (void)alen;
        for (size_t i = 0; i < n; i++) {
            if (rs[i].type != YEPTRIS_EV_SCALAR) {
                continue;
            }
            vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
        }
        *n_out = vals.size();
        return vals;
    };
    {
        const char* y = "[? &a :b,]";
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
        ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
        size_t n = 0;
        std::vector<std::string> vals = scalar_values(rec, &n);
        ASSERT_EQ(n, 2u) << y;
        EXPECT_EQ(vals[0], "") << y;  /* the anchored empty key */
        EXPECT_EQ(vals[1], "b") << y; /* the flush separator consumed */
        yeptris_recorder_free(rec);
    }
    {
        const char* y = "[s: :v]";
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
        ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
        size_t n = 0;
        std::vector<std::string> vals = scalar_values(rec, &n);
        ASSERT_EQ(n, 2u) << y;
        EXPECT_EQ(vals[0], "s") << y;
        EXPECT_EQ(vals[1], ":v") << y; /* the implicit-key law keeps it */
        yeptris_recorder_free(rec);
    }
    const char* equal[] = {"{a:b}\n", "{? &a :b}\n", "{? a :b}\n", "[? a :b]\n"};
    for (const char* y : equal) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_NE(doc, nullptr) << y;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
}

TEST(Parse, FlowSeqPairCollectionKeyEmptyValueKeepsNull) {
    /* catch 157 (the nightly's round 9, run 39513390372,
     * crash-ac4b705c): "[[a]: ]" — a seq single-pair whose key is a
     * flow collection and whose value position is empty. Wrapping the
     * buffered item as the pair key left the stale pair_value=1 the
     * collection's own open had recorded, so the boundary flush
     * believed the pair complete and dropped the implicit null;
     * libyaml emits it. */
    const char* y = "[[a]: ]";
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    const uint16_t want[] = {
        YEPTRIS_EV_STREAM_START,  YEPTRIS_EV_DOCUMENT_START, YEPTRIS_EV_SEQUENCE_START,
        YEPTRIS_EV_MAPPING_START, YEPTRIS_EV_SEQUENCE_START, YEPTRIS_EV_SCALAR,
        YEPTRIS_EV_SEQUENCE_END,  YEPTRIS_EV_SCALAR,         YEPTRIS_EV_MAPPING_END,
        YEPTRIS_EV_SEQUENCE_END,  YEPTRIS_EV_DOCUMENT_END,   YEPTRIS_EV_STREAM_END,
    };
    ASSERT_EQ(n, sizeof(want) / sizeof(want[0]));
    for (size_t i = 0; i < n; i++) {
        EXPECT_EQ(rs[i].type, want[i]) << i;
    }
    yeptris_recorder_free(rec);
    /* the comma-boundary twin and the ?-carrying artifact shape stay
     * equal to libyaml (whole route); the value-present twins keep
     * their pairs */
    const char* equal[] = {"[[a]: , [c]]\n", "[[ ?[a]]: , [c]]\n", "[[a]: v]\n", "[[a]: [b]]\n",
                           "{[a]: , x: 1}\n"};
    for (const char* e : equal) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(e, strlen(e), &st);
        EXPECT_NE(doc, nullptr) << e;
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse("[[a]: : v]\n", 11, &st);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    if (doc != NULL) {
        yeptris_document_free(doc);
    }
}

TEST(Parse, BlockKeyIndicatorValueShapeRoundTrips) {
    /* catch 100 (the nightly's run 38653909827): a ':' pair's value
     * position accepted a KEY indicator (": ?" same-line rode
     * AFTER_DASH via the main dispatch), and the stacked explicit-key
     * pairs left an unpaired (anchorable) child the DOM dropped — the
     * emit lost the anchor and the later alias dangled. The main
     * dispatch marks its colon's line, the q-branch flushes a
     * later-line same-depth pending (libyaml's same-indent KEY rule),
     * and the DOM pairs an odd child with a null instead of dropping
     * it. libyaml rejects ": ?" and the ":\n  ?" family; the stacked
     * shapes now roundtrip. */
    /* the same-line law */
    {
        const char* y = ": ?";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        EXPECT_EQ(doc, nullptr) << "a key indicator cannot be a pair value";
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
    }
    {
        /* the shrink is load-bearing (the full artifact rides the same
         * paths); the raw bytes ride in corpus/ for the fuzz replay */
        const char* y = "?\n  a:\n  : &base\n: *base";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr);
        ASSERT_NE(strstr(s1, "&base"), (char*)nullptr) << s1;
        yeptris_document_free(doc);
        st = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st);
        EXPECT_NE(doc2, nullptr) << s1;
        if (doc2 != NULL) {
            yeptris_document_free(doc2);
        }
        free(s1);
    }
}

TEST(Parse, FlowExplicitKeyWithoutColonKeepsItsKey) {
    /* catch 99 (the nightly's run 38645996340): the flow explicit-key
     * path with no ':' line dropped the parsed KEY event and emitted
     * a fresh empty scalar in its slot — "[? x]" became {"": ~} (the
     * key's content lost) and "? &a" lost its anchor, so a later
     * backward alias failed the placed-anchor check (catch 94's
     * rejection was this bug in disguise). The parsed key now rides
     * the slot; a collection key completes its pair with a null
     * value ("? [a]" / "? {b: 1}" — the map-entry variant vanished
     * outright before). libyaml: "[? x]" -> {'x': None}.
     *
     * The COMPLETED value is the empty scalar, and since issue #1904 it
     * keeps that spelling inside a sequence item too: the expected bytes
     * moved from "[{x: ~}]" to "[{x: }]" because the old '~' was the
     * writer's leaked flow-SEQ-item flag (an empty scalar ITEM must ride
     * '~'; an empty VALUE inside that item must not inherit the fact).
     * The two spellings of one tree are now one: "[? x]" and "{? x}"
     * below render their completed value identically, and each row
     * re-parses to its own tree — the '~' rows did not. */
    struct {
        const char* in;
        const char* want;
    } cases[] = {
        {"[? x]", "[{x: }]"},
        {"[? \"k\" , z]", "[{\"k\": }, z]"},
        {"{? x}", "{x: }"},
        {"[? &a , *a]", "[{? &a \"\" : }, *a]"},
        {"[? [a]]", "[{? [a] : }]"},
        {"{? [a]}", "{? [a] : }"},
        {"[? {b: 1}]", "[{? {b: 1} : }]"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(cases[i].in, strlen(cases[i].in), &st);
        ASSERT_NE(doc, nullptr) << cases[i].in;
        size_t l1 = 0;
        char* s1 = yeptris_serialize(doc, &l1);
        ASSERT_NE(s1, nullptr) << cases[i].in;
        yeptris_document_free(doc);
        EXPECT_EQ(std::string(s1), std::string(cases[i].want) + "\n") << cases[i].in;
        st = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(s1, l1, &st);
        EXPECT_NE(doc2, nullptr) << s1 << " (from " << cases[i].in << ")";
        if (doc2 != NULL) {
            yeptris_document_free(doc2);
        }
        free(s1);
    }
}

TEST(Parse, FlowPlainFoldCountsEveryBreak) {
    /* the nightly's run 39070140324 (issue #632): the flow-plain
     * continuation loop hardcoded one break per piece, so blank lines
     * folded like a single break -- "[0\r\r)]" parsed as "0 )" where
     * the plain law (and Psych) fold 1 break to a space and n>1
     * breaks to n-1 newlines ("0\n)"). The loop now counts every
     * break up to the next piece. */
    const struct {
        const char* in;
        const char* want;
    } cases[] = {
        {"[0\n)]", "0 )"},        {"[0\n\n)]", "0\n)"},   {"[0\r\r)]", "0\n)"},
        {"[0\r\n\r\n)]", "0\n)"}, {"[0\r\n\n)]", "0\n)"}, {"[0\n\n\n)]", "0\n\n)"},
        {"[0 \n )]", "0 )"},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.in, strlen(c.in), &st);
        ASSERT_NE(doc, nullptr) << c.in;
        YeptrisNode root = yeptris_document_root(doc, 0);
        EXPECT_EQ(val(yeptris_node_seq_at(root, 0)), c.want) << c.in;
        yeptris_document_free(doc);
    }

    /* the artifact rides every chunking with the same fold count */
    const char* y = "[0\r\r)]";
    size_t ylen = strlen(y);
    size_t whole_n = 0;
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        (void)yeptris_recorder_feed(rec, y, ylen, 1);
        (void)yeptris_recorder_records(rec, &whole_n);
        yeptris_recorder_free(rec);
    }
    size_t chunked_n = 0;
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    for (size_t i = 0; i < ylen; i++) {
        YeptrisStatus fst = yeptris_recorder_feed(rec, y + i, 1, i + 1 == ylen);
        size_t n = 0;
        (void)yeptris_recorder_records(rec, &n);
        chunked_n += n;
        if (fst != YEPTRIS_OK) {
            break;
        }
    }
    yeptris_recorder_free(rec);
    EXPECT_EQ(chunked_n, whole_n);
}

TEST(Parse, FlowCollectionBareKeyCarriesNullValue) {
    /* issue #631: a flow collection closing with no ':' is a bare
     * implicit key -- libyaml/Psych emit the implicit null value
     * ("{{}}" is { {}: null }, "{[a], z: 1}" is {[a]: null, z: 1}).
     * The kernel set just_closed but only the ':' path consumed it;
     * the ','/' }' boundaries dropped the pair's value entirely. A
     * key_coll frame flag now records key candidacy at open time (a
     * value-position open clears pending_key itself) and both
     * boundaries synthesize the null. */
    const char* ys[] = {"{{}}",     "{[a]}",       "[{{}}]",   "{[a], z: 1}", "{{}}: v",
                        "{k: [a]}", "{k: {b: c}}", "[a, [b]]", "[{[b]: 2}]"};
    /* expected scalar-event counts (the synthesized null included) */
    const size_t scalars[] = {1, 2, 1, 4, 2, 2, 3, 2, 2};
    for (size_t v = 0; v < sizeof(ys) / sizeof(ys[0]); v++) {
        size_t ylen = strlen(ys[v]);
        size_t whole_n = 0;
        {
            YeptrisRecorder rec = yeptris_recorder_new();
            ASSERT_NE(rec, nullptr);
            (void)yeptris_recorder_feed(rec, ys[v], ylen, 1);
            size_t n = 0;
            const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
            whole_n = n;
            size_t sc = 0;
            for (size_t i = 0; i < n; i++) {
                if (rs[i].type == YEPTRIS_EV_SCALAR) {
                    sc++;
                }
            }
            EXPECT_EQ(sc, scalars[v]) << ys[v];
            yeptris_recorder_free(rec);
        }

        /* the shape rides every chunking with the same event count */
        size_t chunked_n = 0;
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        for (size_t i = 0; i < ylen; i++) {
            YeptrisStatus fst = yeptris_recorder_feed(rec, ys[v] + i, 1, i + 1 == ylen);
            size_t n = 0;
            (void)yeptris_recorder_records(rec, &n);
            chunked_n += n;
            if (fst != YEPTRIS_OK) {
                break;
            }
        }
        yeptris_recorder_free(rec);
        EXPECT_EQ(chunked_n, whole_n) << ys[v];
    }

    /* the exact law on the artifact: {{}} emits the null between the
     * key's MAP_END and the frame's own MAP_END */
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        (void)yeptris_recorder_feed(rec, "{{}}", 4, 1);
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        ASSERT_GE(n, (size_t)7);
        EXPECT_EQ(rs[2].type, YEPTRIS_EV_MAPPING_START);
        EXPECT_EQ(rs[3].type, YEPTRIS_EV_MAPPING_START);
        EXPECT_EQ(rs[4].type, YEPTRIS_EV_MAPPING_END);
        EXPECT_EQ(rs[5].type, YEPTRIS_EV_SCALAR); /* the implicit null */
        EXPECT_EQ(rs[6].type, YEPTRIS_EV_MAPPING_END);
        yeptris_recorder_free(rec);
    }
}

TEST(Parse, BlockClipAtBreaklessEofKeepsTheBreak) {
    /* the nightly's run 39098952928 (crash-b4c03647, "--- >\n fo"):
     * libyaml reads a breakless-EOF clip WITHOUT the trailing break
     * ("fo"), but the suite pins the break's presence -- L24T#2
     * ("Trailing line of spaces", yaml ending "\u2229" = no final
     * break) expects "x\n \n". The suite is the conformance bar, so
     * yeptris keeps the synthesized break and the family rides
     * fuzz_diff as a documented libyaml-behind-suite divergence. */
    const struct {
        const char* in;
        const char* key; /* NULL = the root IS the value */
        const char* want;
    } cases[] = {
        {"--- >\n fo", NULL, "fo\n"},
        {"k: >\n fo", "k", "fo\n"},
        {"k: |\n fo", "k", "fo\n"},
        {"foo: |\n  x\n   ", "foo", "x\n \n"}, /* the L24T#2 shape, byte-exact */
        {"foo: |\n  x\n   \n", "foo", "x\n \n"},
        {"k: >\n fo\n", "k", "fo\n"},
        {"k: >\n fo\nz: 1", "k", "fo\n"},
        {"k: >+\n fo", "k", "fo"}, /* keep: a breakless fragment carries nothing */
        {"k: |-\n fo", "k", "fo"}, /* strip: nothing */
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.in, strlen(c.in), &st);
        ASSERT_NE(doc, nullptr) << c.in;
        YeptrisNode root = yeptris_document_root(doc, 0);
        if (c.key != NULL) {
            EXPECT_EQ(map_str(root, c.key), c.want) << c.in;
        } else {
            EXPECT_EQ(val(root), c.want) << c.in;
        }
        yeptris_document_free(doc);
    }
}

static const char KEY_WITH_FEFF[] = "\xEF\xBB\xBF"
                                    "o #t |-\n"
                                    "\xEF\xBB\xBF";

TEST(Parse, TaggedQuotedKeyWithSpaceHash) {
    /* the nightly's run 39223056891 (crash-7987a601): a tagged quoted
     * KEY whose interior ' #' is inside the quotes. The props-only
     * pre-walk ("Only PROPS-ONLY lines are new nodes") walked straight
     * through the opening quote -- '"' is not a flow indicator -- read
     * the quoted ' #' as a comment and rejected the keyed pair, so the
     * emitted form of the crasher's map failed yeptris's own re-parse.
     * libyaml accepts every case here (scan+parse; only the unknown
     * !t constructor fails downstream). */
    const struct {
        const char* in;
        const char* key;
        const char* want;
    } cases[] = {
        {"x:\n!t \"a #b\": y\n", "a #b", "y"},
        {"x:\n!t \"a #b\": y\nz: 1\n", "a #b", "y"},
        {"x:\n!t 'a #b': y\n", "a #b", "y"},
        {"x:\n!t \"a\\nb\": y\n", "a\nb", "y"},
        /* the crasher's own emitted form, byte-exact */
        {"\"\":\n!t \"\\uFEFFo #t |-\\n\\uFEFF\":\n", KEY_WITH_FEFF, ""},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.in, strlen(c.in), &st);
        ASSERT_NE(doc, nullptr) << c.in;
        EXPECT_EQ(map_str(yeptris_document_root(doc, 0), c.key), c.want) << c.in;
        yeptris_document_free(doc);
    }
    /* roundtrip: parse -> emit -> re-parse must stay green and stable */
    const char* src = ":\n!t |-\n \xEF\xBB\xBFo #t |-\n \xEF\xBB\xBF";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src, strlen(src), &st);
    ASSERT_NE(doc, nullptr);
    size_t l1 = 0;
    char* s1 = yeptris_serialize(doc, &l1);
    yeptris_document_free(doc);
    ASSERT_NE(s1, nullptr);
    YeptrisDocument d2 = yeptris_parse(s1, l1, &st);
    ASSERT_NE(d2, nullptr) << s1;
    size_t l2 = 0;
    char* s2 = yeptris_serialize(d2, &l2);
    yeptris_document_free(d2);
    ASSERT_NE(s2, nullptr);
    EXPECT_EQ(l1, l2);
    EXPECT_EQ(memcmp(s1, s2, l1), 0);
    free(s1);
    free(s2);
}

TEST(Parse, AnchoredExplicitKeyDashPlainSiblingKeepsPair) {
    /* catch 162 (the nightly's round 16, run 39561032621,
     * crash-8434d91e): "-\n  ? &e\n  ---v: 1". The pending-key guard
     * for dash-led plain keys probed the byte after the LINE START
     * instead of the byte after the DASH — at indent 0 the two
     * coincide, at indent 2 it read the second indent space and never
     * fired, so the sibling pair was swallowed as the pending key's
     * content and the props-pending anchored key never emitted
     * (libyaml: {&e null: null, "---v": 1}). */
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    const char* y = "-\n  ? &e\n  ---v: 1\n";
    ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    size_t alen = 0;
    const char* arena = yeptris_recorder_arena(rec, &alen);
    (void)alen;
    std::vector<std::pair<uint8_t, std::string>> evs;
    std::vector<std::string> anchors;
    for (size_t i = 0; i < n; i++) {
        std::string v;
        if (rs[i].type == YEPTRIS_EV_SCALAR) {
            v.assign(arena + rs[i].value_off, rs[i].value_len);
        }
        std::string a;
        if (rs[i].anchor_len > 0) {
            a.assign(arena + rs[i].anchor_off, rs[i].anchor_len);
        }
        if (rs[i].type != YEPTRIS_EV_SCALAR && rs[i].type != YEPTRIS_EV_MAPPING_START &&
            rs[i].type != YEPTRIS_EV_MAPPING_END && rs[i].type != YEPTRIS_EV_SEQUENCE_START &&
            rs[i].type != YEPTRIS_EV_SEQUENCE_END) {
            continue; /* stream/document framing rides out */
        }
        evs.emplace_back(rs[i].type, v);
        anchors.push_back(a);
    }
    const uint8_t S = YEPTRIS_EV_SCALAR, MS = YEPTRIS_EV_MAPPING_START, ME = YEPTRIS_EV_MAPPING_END,
                  SS = YEPTRIS_EV_SEQUENCE_START, SE = YEPTRIS_EV_SEQUENCE_END;
    ASSERT_EQ(evs.size(), 8u); /* stream/doc framing filtered out */
    EXPECT_EQ(evs[0].first, SS);
    EXPECT_EQ(evs[1].first, MS); /* the explicit-key map */
    EXPECT_EQ(evs[2].first, S);
    EXPECT_EQ(evs[2].second, ""); /* the anchored empty key */
    EXPECT_EQ(anchors[2], "e");
    EXPECT_EQ(evs[3].first, S);
    EXPECT_EQ(evs[3].second, ""); /* its null value */
    EXPECT_EQ(evs[4].first, S);
    EXPECT_EQ(evs[4].second, "---v");
    EXPECT_EQ(evs[5].first, S);
    EXPECT_EQ(evs[5].second, "1");
    EXPECT_EQ(evs[6].first, ME);
    EXPECT_EQ(evs[7].first, SE);
    yeptris_recorder_free(rec);
}

TEST(Parse, QuotedLsPsKeepsRawBytes) {
    /* issue #638: libyaml keeps U+2028/U+2029 raw inside quoted
     * scalars (the JSON suite's y_string_u+2028_line_sep /
     * y_string_u+2029_par_sep demand it as content); the pre-parse
     * normalizer folded them everywhere. The context walk folds NEL
     * everywhere but skips LS/PS inside quoted regions. */
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    const char* y = "k: \"a\xe2\x80\xa8"
                    "b\"\nj: 'c\xe2\x80\xa9"
                    "d'\n";
    ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    size_t alen = 0;
    const char* arena = yeptris_recorder_arena(rec, &alen);
    (void)alen;
    std::vector<std::string> vals;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type != YEPTRIS_EV_SCALAR) {
            continue;
        }
        vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
    }
    ASSERT_EQ(vals.size(), 4u);
    EXPECT_EQ(vals[0], "k");
    EXPECT_EQ(vals[1], "a\xe2\x80\xa8"
                       "b"); /* the LS rides raw */
    EXPECT_EQ(vals[2], "j");
    EXPECT_EQ(vals[3], "c\xe2\x80\xa9"
                       "d"); /* the PS rides raw */
    yeptris_recorder_free(rec);
}

TEST(Parse, QuotedNelStillFolds) {
    /* NEL folds INSIDE quotes too (libyaml's reader folds it
     * everywhere); the continuation is indented so the pre-existing
     * flow-scalar floor law accepts it. */
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    const char* y = "k: \"a\xc2\x85"
                    "  b\"\n";
    ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    size_t alen = 0;
    const char* arena = yeptris_recorder_arena(rec, &alen);
    (void)alen;
    std::vector<std::string> vals;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_SCALAR) {
            vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
        }
    }
    ASSERT_EQ(vals.size(), 2u);
    EXPECT_EQ(vals[1], "a b"); /* one folded break, leading blanks dropped */
    yeptris_recorder_free(rec);
}

TEST(Parse, QuotedLsPsChunkIdentity) {
    /* the issue's chunk constraint: per-feed normalization starts from
     * a clean state because step_scan only cuts at document markers
     * outside quotes — pin that a quoted scalar's raw LS survives cuts
     * on both sides of it */
    const char* y = "k: \"a\xe2\x80\xa8"
                    "b\"\n---\nj: 'c\xe2\x80\xa9"
                    "d'\n";
    size_t ylen = strlen(y);
    /* the recorder's store resets at every feed by contract — drain it
     * after each call and concatenate */
    auto collect = [](YeptrisRecorder rec, std::vector<std::string>& vals) {
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        size_t alen = 0;
        const char* arena = yeptris_recorder_arena(rec, &alen);
        (void)alen;
        for (size_t i = 0; i < n; i++) {
            if (rs[i].type == YEPTRIS_EV_SCALAR) {
                vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
            }
        }
    };
    auto run = [&collect](const char* buf, size_t len, size_t cut1, size_t cut2) {
        YeptrisRecorder rec = yeptris_recorder_new();
        std::vector<std::string> vals;
        YeptrisStatus st;
        st = yeptris_recorder_feed(rec, buf, cut1, 0);
        if (st == YEPTRIS_OK) {
            collect(rec, vals);
        }
        if (st == YEPTRIS_OK && cut2 > cut1) {
            st = yeptris_recorder_feed(rec, buf + cut1, cut2 - cut1, 0);
            if (st == YEPTRIS_OK) {
                collect(rec, vals);
            }
        }
        if (st == YEPTRIS_OK && len > cut2) {
            st = yeptris_recorder_feed(rec, buf + cut2, len - cut2, 0);
            if (st == YEPTRIS_OK) {
                collect(rec, vals);
            }
        }
        if (st == YEPTRIS_OK) {
            st = yeptris_recorder_feed(rec, "", 0, 1);
            if (st == YEPTRIS_OK) {
                collect(rec, vals);
            }
        }
        if (st != YEPTRIS_OK) {
            vals.emplace_back("<error>");
        }
        yeptris_recorder_free(rec);
        return vals;
    };
    std::vector<std::string> whole = run(y, ylen, ylen, ylen);
    ASSERT_EQ(whole.size(), 4u);
    EXPECT_EQ(whole[1], "a\xe2\x80\xa8"
                        "b");
    EXPECT_EQ(whole[3], "c\xe2\x80\xa9"
                        "d");
    /* cut just before the LS, just after it, and inside the second doc */
    const size_t cuts[][2] = {{6, 9}, {6, 13}, {3, 20}, {9, 21}};
    for (const auto& c : cuts) {
        std::vector<std::string> got = run(y, ylen, c[0], c[1]);
        EXPECT_EQ(got, whole) << "cuts " << c[0] << "," << c[1];
    }
}

TEST(Parse, BlockHeaderQuotePsChunkIdentity) {
    /* the nightly's round 25 (crash-27a77050): ">\n: '\n---\na<U+2029>"
     * diverged per chunking — step_scan cut at the --- while the scan
     * carried the value-position quote (line 2 is root block-scalar
     * content, but the marker arm never checked quote state), and the
     * reset made the tail's normalize fold the PS at a root context.
     * The cut now requires a clean state, so every chunking parses the
     * same pending buffer in one run; the PS folds at doc 2's plain
     * (libyaml-parity) and doc 1 keeps the col-0 content per the
     * catch-165 carry. */
    const char* y = ">\n: '\n---\na\xe2\x80\xa9";
    size_t ylen = strlen(y);
    auto collect = [](YeptrisRecorder rec, std::vector<std::string>& vals) {
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        size_t alen = 0;
        const char* arena = yeptris_recorder_arena(rec, &alen);
        (void)alen;
        for (size_t i = 0; i < n; i++) {
            if (rs[i].type == YEPTRIS_EV_SCALAR) {
                vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
            }
        }
    };
    auto run = [&collect](const char* buf, size_t len, size_t cut1, size_t cut2) {
        YeptrisRecorder rec = yeptris_recorder_new();
        std::vector<std::string> vals;
        YeptrisStatus st;
        st = yeptris_recorder_feed(rec, buf, cut1, 0);
        if (st == YEPTRIS_OK) {
            collect(rec, vals);
        }
        if (st == YEPTRIS_OK && cut2 > cut1) {
            st = yeptris_recorder_feed(rec, buf + cut1, cut2 - cut1, 0);
            if (st == YEPTRIS_OK) {
                collect(rec, vals);
            }
        }
        if (st == YEPTRIS_OK && len > cut2) {
            st = yeptris_recorder_feed(rec, buf + cut2, len - cut2, 0);
            if (st == YEPTRIS_OK) {
                collect(rec, vals);
            }
        }
        if (st == YEPTRIS_OK) {
            st = yeptris_recorder_feed(rec, "", 0, 1);
            if (st == YEPTRIS_OK) {
                collect(rec, vals);
            }
        }
        if (st != YEPTRIS_OK) {
            vals.emplace_back("<error>");
        }
        yeptris_recorder_free(rec);
        return vals;
    };
    std::vector<std::string> whole = run(y, ylen, ylen, ylen);
    ASSERT_EQ(whole.size(), 2u);
    EXPECT_EQ(whole[0], ": '\n");
    EXPECT_EQ(whole[1], "a");
    /* cuts straddling the marker, the quote-open, and the PS */
    const size_t cuts[][2] = {{4, 7}, {7, 7}, {7, 11}, {11, 11}};
    for (const auto& c : cuts) {
        std::vector<std::string> got = run(y, ylen, c[0], c[1]);
        EXPECT_EQ(got, whole) << "cuts " << c[0] << "," << c[1];
    }
}

TEST(Parse, RootBlockScalarColZeroContentIsContent) {
    /* catch 165 (the nightly's round 19, run 39591797890,
     * crash-e029a445): "|<CRLF>##" — a col-0 line after a ROOT-level
     * block header IS content (DK3J pins the suite law: zero-indented
     * block scalars are real; libyaml's min-1 clamp empties it — the
     * carried suite-over-libyaml divergence). yeptris keeps it. */
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    const char* y = "|\r\n##";
    ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    size_t alen = 0;
    const char* arena = yeptris_recorder_arena(rec, &alen);
    (void)alen;
    std::vector<std::string> vals;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_SCALAR) {
            vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
        }
    }
    ASSERT_EQ(vals.size(), 1u);
    EXPECT_EQ(vals[0], "##\n");
    yeptris_recorder_free(rec);
}

TEST(Parse, FlowExplicitKeyNullAfterSeqCollectionEntry) {
    /* the corpus sweep after #713's carries (crash-8106600e): a plain
     * collection entry in a flow sequence wrote pair_value=1 with NO
     * pair open; the LATER '?'-opened pair inherited the stale bit, so
     * its comma flush skipped the implicit null (libyaml: {20:50 =>
     * nil}). The write is gated on pair_open. */
    const char* cases[] = {
        "[120,[0, 1]\n \n,120,  ? 20:50 ,0]",
        "[? 20:50 , 0]",
    };
    for (const char* y : cases) {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
        ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        ASSERT_NE(rs, nullptr);
        int map_starts = 0, map_ends = 0, nulls = 0;
        for (size_t i = 0; i < n; i++) {
            if (rs[i].type == YEPTRIS_EV_MAPPING_START) {
                map_starts++;
            }
            if (rs[i].type == YEPTRIS_EV_MAPPING_END) {
                map_ends++;
            }
            if (rs[i].type == YEPTRIS_EV_SCALAR && rs[i].value_len == 0) {
                nulls++;
            }
        }
        ASSERT_EQ(map_starts, 1);
        ASSERT_EQ(map_ends, 1);
        EXPECT_EQ(nulls, 1); /* the pair's implicit null VALUE: with the
                              * stale bit it was skipped entirely */
        yeptris_recorder_free(rec);
    }
}

TEST(Parse, DocMarkerResetsTheNormalizeFlowState) {
    /* the nightly's round 35 (crash-ef534bdf, 22-byte core): the
     * normalize walk's in_flow survived the `---` marker — the parser
     * treats markers as unconditional document boundaries and its
     * post-cut reset wipes the flow state, so an unclosed `[` from an
     * EARLIER document made the walk re-lex the NEXT document's
     * spaces as token starts and open a phantom quote at the mid-plain
     * quote ("--- T \""), keeping the trailing LS raw. Whole kept the
     * plain's trailing space; every chunked window (fresh probe per
     * run) folded it. The walk resets in_flow at every marker. */
    const char* y = "1,\"\n--- 2[\"\n--- T \"\xe2\x80\xa8";
    size_t ylen = strlen(y);
    auto collect = [](YeptrisRecorder rec, std::vector<std::string>& vals) {
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        size_t alen = 0;
        const char* arena = yeptris_recorder_arena(rec, &alen);
        (void)alen;
        for (size_t i = 0; i < n; i++) {
            if (rs[i].type == YEPTRIS_EV_SCALAR) {
                vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
            }
        }
    };
    auto run = [&collect](const char* buf, size_t len, size_t cut1, size_t cut2) {
        YeptrisRecorder rec = yeptris_recorder_new();
        std::vector<std::string> vals;
        YeptrisStatus st;
        st = yeptris_recorder_feed(rec, buf, cut1, 0);
        if (st == YEPTRIS_OK) {
            collect(rec, vals);
        }
        if (st == YEPTRIS_OK && cut2 > cut1) {
            st = yeptris_recorder_feed(rec, buf + cut1, cut2 - cut1, 0);
            if (st == YEPTRIS_OK) {
                collect(rec, vals);
            }
        }
        if (st == YEPTRIS_OK && len > cut2) {
            st = yeptris_recorder_feed(rec, buf + cut2, len - cut2, 0);
            if (st == YEPTRIS_OK) {
                collect(rec, vals);
            }
        }
        if (st == YEPTRIS_OK) {
            st = yeptris_recorder_feed(rec, "", 0, 1);
            if (st == YEPTRIS_OK) {
                collect(rec, vals);
            }
        }
        if (st != YEPTRIS_OK) {
            vals.emplace_back("<error>");
        }
        yeptris_recorder_free(rec);
        return vals;
    };
    std::vector<std::string> whole = run(y, ylen, ylen, ylen);
    /* doc 3's plain is "T \"" — the trailing space strips at the fold */
    ASSERT_EQ(whole.size(), 3u);
    EXPECT_EQ(whole[2], "T \"");
    const size_t cuts[][2] = {{2, 6}, {2, 12}, {6, 15}, {12, 19}};
    for (const auto& c : cuts) {
        std::vector<std::string> got = run(y, ylen, c[0], c[1]);
        EXPECT_EQ(got, whole) << "cuts " << c[0] << "," << c[1];
    }
}

TEST(Parse, BlockKeepTabContentLastLineCountsItsOwnBreak) {
    /* the nightly's round 37 (the fCsK base64 artifact, 14 bytes): a
     * tab-carrying whitespace-only content line ("   \t ") that ENDS
     * the block had its own break consumed silently by the tab-content
     * arm -- keep spelled one break short (libyaml keeps it). The arm
     * now scans the break like the content-line arm. The round-32/33
     * emit compensation (the extra break) is reverted: written N reads
     * N. */
    const char* y = "|+\n\n >\t\n   \t \n";
    YeptrisRecorder rec = yeptris_recorder_new();
    ASSERT_NE(rec, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    size_t alen = 0;
    const char* arena = yeptris_recorder_arena(rec, &alen);
    (void)alen;
    std::vector<std::string> vals;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_SCALAR) {
            vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
        }
    }
    ASSERT_EQ(vals.size(), 1u);
    /* libyaml's exact value: the leading blank, the " >\t" line (its
     * leading space is content past the col-0 floor... folded at
     * indent 1), the "   \t " line, and the KEPT final break */
    EXPECT_EQ(vals[0], "\n>\t\n  \t \n");
    yeptris_recorder_free(rec);
}

/* yeptris#741: the '?' empty-key pair in a flow SEQUENCE. The entry
 * separator after the synthesized null key is libyaml's
 * ENTRY_MAPPING_KEY -> ENTRY_MAPPING_VALUE transition: the pair stays
 * OPEN and the following ':' completes THE SAME pair — closing at the
 * comma spilled the value indicator into a second entry
 * ("[? ,: x , a]" read as two maps). The CFD4 shapes stay suite-VALID
 * (the ledgered libyaml deviation): the bare-colon entry keeps its
 * empty-key pairing. */
static std::vector<std::string> flow741_scalars(const char* y, int* map_starts) {
    YeptrisRecorder rec = yeptris_recorder_new();
    *map_starts = 0;
    std::vector<std::string> vals;
    if (yeptris_recorder_feed(rec, y, strlen(y), 0) != YEPTRIS_OK) {
        yeptris_recorder_free(rec);
        *map_starts = -1;
        return vals;
    }
    if (yeptris_recorder_feed(rec, "", 0, 1) != YEPTRIS_OK) {
        yeptris_recorder_free(rec);
        *map_starts = -1;
        return vals;
    }
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    size_t alen = 0;
    const char* arena = yeptris_recorder_arena(rec, &alen);
    (void)alen;
    for (size_t i = 0; i < n; i++) {
        if (rs[i].type == YEPTRIS_EV_MAPPING_START) {
            (*map_starts)++;
        }
        if (rs[i].type == YEPTRIS_EV_SCALAR) {
            vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
        }
    }
    yeptris_recorder_free(rec);
    return vals;
}

/* #782 (the nightly's r74): a plain value rides a multibyte break
 * (NEL/LS/PS) INTO a following "---" line — the marker must end the
 * document, like libyaml: two documents, and no scalar containing
 * the marker. The anchor reading differs from libyaml's ("k:":(" vs
 * "k" — the r70 split the comparator reconciles); the STRUCTURE is
 * the pin here. */
TEST(Parse, PlainEndsAtDocumentMarkerAfterMultibyteBreak) {
    struct Row {
        const char* y;
        size_t len;
    };
    const unsigned char ps[] = "&k:\":(\xe2\x80\xa9---";
    const unsigned char ls[] = "&k:\":(\xe2\x80\xa8---";
    const unsigned char nel[] = "&k:\":(\xc2\x85---";
    const Row rows[] = {
        {(const char*)ps, sizeof(ps) - 1},
        {(const char*)ls, sizeof(ls) - 1},
        {(const char*)nel, sizeof(nel) - 1},
        {"x\n---\ny", 7},
    };
    for (const Row& r : rows) {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        ASSERT_EQ(yeptris_recorder_feed(rec, r.y, r.len, 1), YEPTRIS_OK) << r.y;
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        size_t alen = 0;
        const char* arena = yeptris_recorder_arena(rec, &alen);
        int docs = 0;
        std::vector<std::string> vals;
        for (size_t i = 0; i < n; i++) {
            if (rs[i].type == YEPTRIS_EV_DOCUMENT_START) {
                docs++;
            }
            if (rs[i].type == YEPTRIS_EV_SCALAR) {
                vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
            }
        }
        yeptris_recorder_free(rec);
        ASSERT_EQ(docs, 2) << r.y;
        for (const std::string& v : vals) {
            EXPECT_EQ(v.find("---"), std::string::npos)
                << r.y << ": the marker rode the plain: " << v;
        }
    }
}

/* #818 (the nightly's r87/r88): a value-position anchor whose props gap
 * crosses a raw NEL/LS/PS fed the break to the PLAIN reader — with a
 * colon-quote key ("kek:\":") the whole value plain-read ("&a ? ..."
 * as content) while the LF twin anchored the map. The following-lines
 * loop did not model a break byte at its head as a line end; it now
 * consumes it exactly like the BLANK branch consumes an LF-ended empty
 * line, and e_at_eol counts the raw breaks like libyaml's IS_BREAK.
 * The raw-break document must reproduce its LF twin EVENT FOR EVENT
 * (positions included); the comparator's charset split still reconciles
 * the anchor-NAME divergence (yeptris keeps ":" in names). */
static std::vector<std::string> v818_events(const std::string& y) {
    std::vector<std::string> out;
    YeptrisRecorder rec = yeptris_recorder_new();
    if (rec == nullptr) {
        return out;
    }
    if (yeptris_recorder_feed(rec, y.data(), y.size(), 1) != YEPTRIS_OK) {
        out.emplace_back("<feed-error>");
        yeptris_recorder_free(rec);
        return out;
    }
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    size_t alen = 0;
    const char* arena = yeptris_recorder_arena(rec, &alen);
    (void)alen;
    for (size_t i = 0; i < n; i++) {
        const YeptrisEventRecord* r = &rs[i];
        std::string s = std::to_string((int)r->type) + "/" + std::to_string(r->style) + "/" +
                        std::to_string(r->flags) + "/&";
        s.append(arena + r->anchor_off, r->anchor_len);
        s += "/=";
        s.append(arena + r->value_off, r->value_len);
        s += "/" + std::to_string(r->line) + ":" + std::to_string(r->col) + "-" +
             std::to_string(r->end_line) + ":" + std::to_string(r->end_col);
        out.push_back(std::move(s));
    }
    yeptris_recorder_free(rec);
    return out;
}

TEST(Parse, ValuePropsGapCrossesARawMultibyteBreak) {
    const std::string ps = "\xe2\x80\xa9";
    const std::string nel = "\xc2\x85";
    const std::string lf = "\n";
    struct Row {
        std::string raw;
        std::string lf;
    };
    /* the r74 marker twins, the r87 staircase row and its artifact, the
     * r88 two-continuation minimal — each paired with its LF twin */
    const Row twins[] = {
        {"&k:\":(" + ps + "---", "&k:\":(" + lf + "---"},
        {"kek:\": &a" + ps + " ? &--02:in~", "kek:\": &a" + lf + " ? &--02:in~"},
        {"ke&&k:\": &---" + ps + " ? &--02:in~", "ke&&k:\": &---" + lf + " ? &--02:in~"},
        {"&k:\": " + ps + " U\\" + ps + " U", "&k:\": " + lf + " U\\" + lf + " U"},
    };
    for (const Row& r : twins) {
        std::vector<std::string> raw = v818_events(r.raw);
        std::vector<std::string> unix = v818_events(r.lf);
        ASSERT_FALSE(raw.empty()) << r.raw;
        ASSERT_EQ(raw.size(), unix.size()) << r.raw;
        for (size_t i = 0; i < raw.size(); i++) {
            EXPECT_EQ(raw[i], unix[i]) << r.raw << " event " << i;
        }
    }
    /* the staircase row's structure: the value-position anchor OPENS A
     * MAP (two mapping starts — the outer pair and the anchored value) */
    {
        std::vector<std::string> ev = v818_events("kek:\": &a" + ps + " ? &--02:in~");
        int maps = 0;
        bool anchored_map = false;
        for (const std::string& s : ev) {
            if (s.rfind(std::to_string((int)YEPTRIS_EV_MAPPING_START) + "/", 0) == 0) {
                maps++;
                if (s.find("/&a/") != std::string::npos) {
                    anchored_map = true;
                }
            }
        }
        EXPECT_EQ(maps, 2) << "the value anchor did not open a map";
        EXPECT_TRUE(anchored_map);
    }
    /* NEL takes the same route (the break front-end is shared) */
    {
        std::vector<std::string> raw = v818_events("&k:\":(" + nel + "---");
        std::vector<std::string> unix = v818_events("&k:\":(" + lf + "---");
        ASSERT_EQ(raw.size(), unix.size());
        for (size_t i = 0; i < raw.size(); i++) {
            EXPECT_EQ(raw[i], unix[i]) << "NEL event " << i;
        }
    }
}

TEST(Parse, FlowEmptyKeyPairCompletesAcrossTheEntrySeparator) {
    struct Row {
        const char* y;
        int maps;
        std::vector<std::string> vals;
    };
    const Row rows[] = {
        {"[? ,:]", 1, {"", ""}}, {"[? ,: x]", 1, {"", "x"}}, {"[? ,: x , a]", 1, {"", "x", "a"}},
        {"[? ,]", 1, {"", ""}},  {"[? x]", 1, {"x", ""}},    {"[? x : v]", 1, {"x", "v"}},
    };
    for (const Row& r : rows) {
        int maps = 0;
        std::vector<std::string> vals = flow741_scalars(r.y, &maps);
        ASSERT_EQ(maps, r.maps) << r.y;
        ASSERT_EQ(vals.size(), r.vals.size()) << r.y;
        for (size_t i = 0; i < r.vals.size(); i++) {
            EXPECT_EQ(vals[i], r.vals[i]) << r.y << " scalar " << i;
        }
    }
    /* the entry separator before a NODE is the libyaml
     * ENTRY_MAPPING_VALUE error ("[?, a]" — did not find expected ','
     * or ']') */
    {
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        EXPECT_EQ(yeptris_recorder_feed(rec, "[?, a]", 6, 0), YEPTRIS_OK);
        EXPECT_NE(yeptris_recorder_feed(rec, "", 0, 1), YEPTRIS_OK);
        yeptris_recorder_free(rec);
    }
    /* CFD4 (ledgered suite-VALID): the bare-colon entry's empty-key
     * pairing survives — the suite's tree parses it */
    {
        int maps = 0;
        std::vector<std::string> vals = flow741_scalars("[: another empty key]", &maps);
        ASSERT_EQ(maps, 1);
        ASSERT_EQ(vals.size(), 2u);
        EXPECT_EQ(vals[0], "");
        EXPECT_EQ(vals[1], "another empty key");
    }
}

/* issue #1870: a flow mapping's JSON-like KEY — a flow collection, with or
 * without leading properties (1.2.2 [160] c-flow-json-node) — takes its
 * ADJACENT value ([149]) whatever separation precedes the ':' ([148]: both
 * s-separate are optional, the quoted key's own law). The colon gate used to
 * sniff the closer's own byte, so only the GLUED form was recognized and
 * "{[] :a}" lexed the ':' into a plain ":a" plus a stray empty entry. One
 * line per node event, '|'-joined, so the pair structure reads at a glance:
 * "+MAP"/"-MAP"/"+SEQ"/"-SEQ", then a scalar's or an alias's anchor, tag,
 * quoting style and value; stream and document events are not the subject.
 * The parse runs here and the recorder is freed BEFORE the caller asserts. */
static std::string flow1870_trace(const char* y, int* status) {
    std::string out;
    YeptrisRecorder rec = yeptris_recorder_new();
    if (rec == nullptr) {
        *status = -1;
        return out;
    }
    *status = (int)yeptris_recorder_feed(rec, y, strlen(y), 1);
    if (*status == YEPTRIS_OK) {
        size_t n = 0;
        const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
        size_t alen = 0;
        const char* arena = yeptris_recorder_arena(rec, &alen);
        (void)alen;
        for (size_t i = 0; i < n; i++) {
            const YeptrisEventRecord* r = &rs[i];
            std::string s;
            switch ((YeptrisEventType)r->type) {
            case YEPTRIS_EV_MAPPING_START:
                s = "+MAP";
                break;
            case YEPTRIS_EV_MAPPING_END:
                s = "-MAP";
                break;
            case YEPTRIS_EV_SEQUENCE_START:
                s = "+SEQ";
                break;
            case YEPTRIS_EV_SEQUENCE_END:
                s = "-SEQ";
                break;
            case YEPTRIS_EV_SCALAR:
                s = "=VAL";
                break;
            case YEPTRIS_EV_ALIAS:
                s = "=ALI";
                break;
            default:
                continue;
            }
            if (r->anchor_len != 0) {
                s += " &" + std::string(arena + r->anchor_off, r->anchor_len);
            }
            if (r->tag_len != 0) {
                s += " <" + std::string(arena + r->tag_off, r->tag_len) + ">";
            }
            if (r->type == YEPTRIS_EV_SCALAR || r->type == YEPTRIS_EV_ALIAS) {
                if (r->style == YEPTRIS_STYLE_DOUBLE_QUOTED) {
                    s += " dq";
                } else if (r->style == YEPTRIS_STYLE_SINGLE_QUOTED) {
                    s += " sq";
                }
                s += " \"" + std::string(arena + r->value_off, r->value_len) + "\"";
            }
            if (!out.empty()) {
                out += "|";
            }
            out += s;
        }
    }
    yeptris_recorder_free(rec);
    return out;
}

/* the rows: separation on neither / either / both sides of the ':'; a
 * flow-sequence key and a flow-mapping key; leading anchor, tag, both on
 * the key; properties on the value; the empty adjacent value; a tab, a
 * line break and a comment line as the separation (s-separate spans breaks
 * in flow — the quoted key's own cross-line law); the sequence's
 * single-pair form ([139] ns-flow-seq-entry -> [150] ns-flow-pair) and the
 * explicit '?' entry ([143] carries the same implicit entry); the floor and
 * the crash unit the nightly's seed 429 produced. Every expected trace is
 * libyaml's reading, measured on the standalone differential. */
TEST(Parse, FlowJsonKeyTakesItsAdjacentValueWhateverSeparationPrecedesTheColon) {
    struct Row {
        const char* y;
        const char* trace;
    };
    const char* seq_null = "+MAP|+SEQ|-SEQ|=VAL \"\"|-MAP";
    const char* seq_a = "+MAP|+SEQ|-SEQ|=VAL \"a\"|-MAP";
    const Row rows[] = {
        {"{[]:a}", seq_a},
        {"{[] :a}", seq_a},
        {"{[]: a}", seq_a},
        {"{[] : a}", seq_a},
        {"{[]  :  a}", seq_a},
        {"{[]\t:a}", seq_a},
        {"{[]\t:\ta}", seq_a},
        {"{[x] :y}", "+MAP|+SEQ|=VAL \"x\"|-SEQ|=VAL \"y\"|-MAP"},
        {"{{} :a}", "+MAP|+MAP|-MAP|=VAL \"a\"|-MAP"},
        {"{{x: y} :z}", "+MAP|+MAP|=VAL \"x\"|=VAL \"y\"|-MAP|=VAL \"z\"|-MAP"},
        {"{&k [] :a}", "+MAP|+SEQ &k|-SEQ|=VAL \"a\"|-MAP"},
        {"{!!seq [] :a}", "+MAP|+SEQ <tag:yaml.org,2002:seq>|-SEQ|=VAL \"a\"|-MAP"},
        {"{&k !!seq [] :a}", "+MAP|+SEQ &k <tag:yaml.org,2002:seq>|-SEQ|=VAL \"a\"|-MAP"},
        /* properties on the VALUE ride [149]'s ns-flow-node */
        {"{[] :&v a}", "+MAP|+SEQ|-SEQ|=VAL &v \"a\"|-MAP"},
        {"{[x] :!!str y}", "+MAP|+SEQ|=VAL \"x\"|-SEQ|=VAL <tag:yaml.org,2002:str> \"y\"|-MAP"},
        {"{[] :&v !!str a}", "+MAP|+SEQ|-SEQ|=VAL &v <tag:yaml.org,2002:str> \"a\"|-MAP"},
        /* the empty adjacent value ([149]'s e-node) and a collection one */
        {"{[] :}", seq_null},
        {"{[] : }", seq_null},
        {"{[]:}", seq_null},
        {"{[] :[]}", "+MAP|+SEQ|-SEQ|+SEQ|-SEQ|-MAP"},
        /* the separation may be a line break or a comment line */
        {"{[]\n:a}", seq_a},
        {"{[] #c\n:a}", seq_a},
        {"{[\na] :b}", "+MAP|+SEQ|=VAL \"a\"|-SEQ|=VAL \"b\"|-MAP"},
        /* two entries, the second one glued: one law, one reading */
        {"{[a] :b, [c] :d}",
         "+MAP|+SEQ|=VAL \"a\"|-SEQ|=VAL \"b\"|+SEQ|=VAL \"c\"|-SEQ|=VAL \"d\"|-MAP"},
        {"{[a] :b,[c]:d}",
         "+MAP|+SEQ|=VAL \"a\"|-SEQ|=VAL \"b\"|+SEQ|=VAL \"c\"|-SEQ|=VAL \"d\"|-MAP"},
        {"[[a] :b]", "+SEQ|+MAP|+SEQ|=VAL \"a\"|-SEQ|=VAL \"b\"|-MAP|-SEQ"},
        {"[?[] :b]", "+SEQ|+MAP|+SEQ|-SEQ|=VAL \"b\"|-MAP|-SEQ"},
        /* the nightly's floor (13 B) and its crash unit (37 B) */
        {"{[] :a,a: []}", "+MAP|+SEQ|-SEQ|=VAL \"a\"|=VAL \"a\"|+SEQ|-SEQ|-MAP"},
        {"{ &a [a, &b b] :*b, *a : [c, *b, d]}",
         "+MAP|+SEQ &a|=VAL \"a\"|=VAL &b \"b\"|-SEQ|=ALI \"b\"|=ALI \"a\"|+SEQ|=VAL "
         "\"c\"|=ALI \"b\"|=VAL \"d\"|-SEQ|-MAP"},
    };
    for (const Row& r : rows) {
        int status = 0;
        std::string got = flow1870_trace(r.y, &status);
        ASSERT_EQ(status, YEPTRIS_OK) << r.y;
        EXPECT_EQ(got, r.trace) << r.y;
    }
}

/* THE CONTROLS. A PLAIN key rides [145] -> [147], whose lookahead forbids
 * the adjacent ":b": "{a :b}" is ONE plain key with an empty value on both
 * engines, and must not move with the JSON-key law. The quoted JSON key
 * was already right (the node colon law this fix carries to the collection
 * key); its rows are what they were, byte for byte. */
TEST(Parse, FlowPlainKeySeparationStaysOnePlainAndTheQuotedKeyIsUnchanged) {
    struct Row {
        const char* y;
        const char* trace;
    };
    const Row rows[] = {
        {"{a :b}", "+MAP|=VAL \"a :b\"|=VAL \"\"|-MAP"},
        {"{a: b}", "+MAP|=VAL \"a\"|=VAL \"b\"|-MAP"},
        {"{a :b, c: d}", "+MAP|=VAL \"a :b\"|=VAL \"\"|=VAL \"c\"|=VAL \"d\"|-MAP"},
        {"{\"a\" :b}", "+MAP|=VAL dq \"a\"|=VAL \"b\"|-MAP"},
        {"{'a' :b}", "+MAP|=VAL sq \"a\"|=VAL \"b\"|-MAP"},
        {"{\"a\":b}", "+MAP|=VAL dq \"a\"|=VAL \"b\"|-MAP"},
        {"{\"a\" : b}", "+MAP|=VAL dq \"a\"|=VAL \"b\"|-MAP"},
        {"{\"a\" :}", "+MAP|=VAL dq \"a\"|=VAL \"\"|-MAP"},
        {"{\"a\" :1, \"c\": 2}", "+MAP|=VAL dq \"a\"|=VAL \"1\"|=VAL dq \"c\"|=VAL \"2\"|-MAP"},
        /* a bare collection key (no ':' at all) keeps its implicit null
         * value on both engines */
        {"{[]}", "+MAP|+SEQ|-SEQ|=VAL \"\"|-MAP"},
        {"{[a], b}", "+MAP|+SEQ|=VAL \"a\"|-SEQ|=VAL \"\"|=VAL \"b\"|=VAL \"\"|-MAP"},
    };
    for (const Row& r : rows) {
        int status = 0;
        std::string got = flow1870_trace(r.y, &status);
        ASSERT_EQ(status, YEPTRIS_OK) << r.y;
        EXPECT_EQ(got, r.trace) << r.y;
    }
}

TEST(TagResolve, SecondarySurvivesPrimaryRedefinition) {
    /* the nightly's round 52 (crash-763bb852): after "%TAG ! !p/"
     * redefines the PRIMARY handle, a '!!'-led tag resolved through
     * it ("<!p/!i>") — the secondary handle is fixed shorthand
     * (spec 6.8.2.2): it resolves through its OWN entry or the
     * tag:yaml.org,2002: default, never the redefined primary
     * (libyaml: tag:yaml.org,2002:i). */
    const struct {
        const char* y;
        const char* tag; /* the resolved DOM tag; NULL = unchanged */
    } cases[] = {
        {"%TAG ! !p/\n---\n!!i", "tag:yaml.org,2002:i"},
        {"%TAG ! !p/\n---\n!x", "!p/x"},   /* the primary rides */
        {"%TAG !! e2/\n---\n!!i", "e2/i"}, /* its own override */
        {"%TAG !! e2/\n---\n!x", "!x"},    /* primary untouched */
        {"!!i", "tag:yaml.org,2002:i"},    /* no directives */
    };
    for (const auto& c : cases) {
        YeptrisParseOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.schema = YEPTRIS_SCHEMA_11_COMPAT;
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_ex(c.y, strlen(c.y), &opts, &st);
        ASSERT_EQ(st, YEPTRIS_OK) << c.y;
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr) << c.y;
        size_t tl = 0;
        const char* t = yeptris_node_tag(root, &tl);
        ASSERT_NE(t, nullptr) << c.y;
        std::string got(t, tl);
        EXPECT_EQ(got, c.tag) << c.y;
        yeptris_document_free(doc);
    }
}

TEST(Parse, ColonBeforeRawMultibyteBreakTerminatesThePlain) {
    /* #833: ':' before a raw NEL/LS/PS takes the same separator arm as
     * ':' before its LF spelling (libyaml's IS_BLANKZ): the PS twin
     * and the LF twin produce identical SEMANTIC event streams (the
     * value's plain ends at the colon and the following line nests —
     * before the fix the PS spelling kept the colon in the plain).
     * Positions are layout and differ between break spellings at EOF,
     * so the comparison strips them. */
    const std::string ps = "\xe2\x80\xa9";
    const std::string nel = "\xc2\x85";
    const std::string lf = "\n";
    struct Row {
        std::string raw;
        std::string lf;
    };
    const Row twins[] = {
        {"&a" + lf + " U\\:\":" + ps, "&a" + lf + " U\\:\":" + lf},
        {"a:" + lf + " U\\:\":" + ps, "a:" + lf + " U\\:\":" + lf},
        {"k: v" + ps + "n: x", "k: v" + lf + "n: x"},
    };
    for (const Row& r : twins) {
        std::vector<std::string> raw = v818_events(r.raw);
        std::vector<std::string> unix = v818_events(r.lf);
        ASSERT_FALSE(raw.empty()) << r.raw;
        ASSERT_EQ(raw.size(), unix.size()) << r.raw;
        for (size_t i = 0; i < raw.size(); i++) {
            /* strip the line:col-end_line:end_col tail (layout) */
            std::string a = raw[i], b = unix[i];
            size_t pa = a.rfind('/'), pb = b.rfind('/');
            ASSERT_NE(pa, std::string::npos) << a;
            ASSERT_NE(pb, std::string::npos) << b;
            a.resize(pa);
            b.resize(pb);
            EXPECT_EQ(a, b) << r.raw << " event " << i;
        }
    }
    /* the structure: the value's ':' + raw break ends the plain and
     * the pair's value is the NESTED map (two mapping starts), same
     * count as the LF twin */
    {
        std::vector<std::string> ev = v818_events("a:" + lf + " U\\:\":" + ps);
        int maps = 0;
        for (const std::string& s : ev) {
            if (s.rfind(std::to_string((int)YEPTRIS_EV_MAPPING_START) + "/", 0) == 0) {
                maps++;
            }
        }
        EXPECT_EQ(maps, 2) << "the ':' + raw break did not nest the pair's value";
    }
}

TEST(Feed, CommentCrEndsTheCommentForTheCutScan) {
    /* #839 (the r97 nightly): a comment whose line ends in a LONE CR
     * kept the step scan "in comment" — the scan's comment arm ended
     * only on \n/NEL/LS/PS — so the TAB-led `{ {?` flow opener on the
     * next line went untracked and the cut landed at the following
     * --- INSIDE the engine's open flow: the whole parse errored
     * inside the flow while the chunked replay errored at its own cut
     * edge, one event apart. The comment arm ends on a lone CR exactly
     * like the scan's main break arm; the whole/chunked streams agree
     * for EVERY split point, and the CRLF spelling twins it. */
    const std::string rows[] = {
        "a: # c\r\t{ {?\n--- x\n",
        "a: # c\r\n\t{ {?\n--- x\n",
    };
    for (const std::string& y : rows) {
        YeptrisRecorder whole = yeptris_recorder_new();
        ASSERT_NE(whole, nullptr);
        YeptrisStatus sw = yeptris_recorder_feed(whole, y.data(), y.size(), 1);
        size_t nw = 0;
        const YeptrisEventRecord* rw = yeptris_recorder_records(whole, &nw);
        std::vector<std::string> ew;
        for (size_t i = 0; i < nw; i++) {
            char buf[128];
            snprintf(buf, sizeof(buf), "%u/%u/%u/%u/%u:%u", rw[i].type, rw[i].style, rw[i].flags,
                     rw[i].tag_id, rw[i].line, rw[i].col);
            ew.emplace_back(buf);
        }
        for (size_t k = 1; k < y.size(); k++) {
            YeptrisRecorder ch = yeptris_recorder_new();
            ASSERT_NE(ch, nullptr);
            YeptrisStatus sc = yeptris_recorder_feed(ch, y.data(), k, 0);
            if (sc == YEPTRIS_OK) {
                sc = yeptris_recorder_feed(ch, y.data() + k, y.size() - k, 1);
            }
            ASSERT_EQ(sw, sc) << "split " << k << " of " << y;
            size_t nc = 0;
            const YeptrisEventRecord* rc = yeptris_recorder_records(ch, &nc);
            ASSERT_EQ(nw, nc) << "split " << k << " of " << y;
            for (size_t i = 0; i < nc; i++) {
                char buf[128];
                snprintf(buf, sizeof(buf), "%u/%u/%u/%u/%u:%u", rc[i].type, rc[i].style,
                         rc[i].flags, rc[i].tag_id, rc[i].line, rc[i].col);
                EXPECT_EQ(ew[i], buf) << "split " << k << " of " << y << " event " << i;
            }
            yeptris_recorder_free(ch);
        }
        yeptris_recorder_free(whole);
    }
}

TEST(Parse, NormWalkFlowSeparatorsDoNotArmBlockTokenStarts) {
    /* #836: the break normalizer's context walk armed tok_start after
     * a BLOCK plain's interior comma (and mid-word colon) — a following
     * "!<" opened a PHANTOM verbatim tag that swallowed the rest of
     * the input (breaks inside verbatim ride unnormalized), the raw
     * NEL bytes then defeated the line-facts kernel's \n/\r law, and
     * the plain fold's blank-line tally rendered one fold-SPACE per
     * break instead of the n-1 newline tally. The comma arms IN FLOW
     * ONLY; the colon arms only as a separator (before blank/EOL/EOF —
     * "k: 'x'" keeps opening the value quote, the NormLsPs pins). */
    const std::string ps = "\xe2\x80\xa9";
    const std::string nel = "\xc2\x85";
    const std::string lf = "\n";
    struct Row {
        std::string raw;
        std::string lf;
    };
    const Row twins[] = {
        {"b,!<" + nel + nel + nel + "N", "b,!<" + lf + lf + lf + "N"},
        {"b,,,!<" + nel + nel + nel + "NNN", "b,,,!<" + lf + lf + lf + "NNN"},
        {"x:!<!<" + nel + nel + nel + "N", "x:!<!<" + lf + lf + lf + "N"},
        {"k: v,!<!<" + nel + nel + nel + "N", "k: v,!<!<" + lf + lf + lf + "N"},
        /* the flow glue keeps working: the separators arm in flow */
        {"[a,!<" + nel + nel + nel + "b]", "[a,!<" + lf + lf + lf + "b]"},
    };
    for (const Row& r : twins) {
        std::vector<std::string> raw = v818_events(r.raw);
        std::vector<std::string> unix = v818_events(r.lf);
        ASSERT_FALSE(raw.empty()) << r.raw;
        ASSERT_EQ(raw.size(), unix.size()) << r.raw;
        for (size_t i = 0; i < raw.size(); i++) {
            std::string a = raw[i], b = unix[i];
            if (a == "<feed-error>" || b == "<feed-error>") {
                /* a BOTH-ERROR row: the two engines' verdicts are the
                 * pin ("k: v,!<!<" + breaks rejects on both sides —
                 * the "!<" verbatim tag never closes) */
                EXPECT_EQ(a, b) << r.raw;
                continue;
            }
            size_t pa = a.rfind('/'), pb = b.rfind('/');
            ASSERT_NE(pa, std::string::npos) << a;
            ASSERT_NE(pb, std::string::npos) << b;
            a.resize(pa);
            b.resize(pb);
            EXPECT_EQ(a, b) << r.raw << " event " << i;
        }
    }
    /* the structure: the normalized NELs take the n-1 newline tally —
     * the value's fold matches libyaml byte-strictly (2 newlines for
     * 3 breaks), never one fold-space per break */
    {
        std::vector<std::string> ev = v818_events("b,!<" + nel + nel + nel + "N");
        ASSERT_FALSE(ev.empty());
        bool value_ok = false;
        for (const std::string& s : ev) {
            if (s.find("=b,!<\n\nN") != std::string::npos) {
                value_ok = true;
            }
        }
        EXPECT_TRUE(value_ok) << "the NEL fold did not take the newline tally";
    }
}

TEST(Parse, RawNelBreakRunFoldsToNewlineTally) {
    /* yeptris#870, the r102 nightly (crash-1269e4d228d06): a plain
     * continuation whose line opens with RAW NEL bytes (they ride past
     * the break normalizer when a line-start "!<" opened a verbatim
     * region) stopped yep_scan_plain before any content, and the block
     * fold walk emitted one EMPTY fold piece per break -- one fold-space
     * per break, "nnn] !<  NNN", where libyaml's trailing-breaks law
     * folds N consecutive breaks to (N-1) literal newlines:
     * "nnn] !<\nNNN". The flow walk already rode that law (it never
     * slots an empty piece); the block walk now skips the empty piece
     * and lets the run tally. */
    const std::string nel = "\xc2\x85";
    const struct {
        const char* in;
        const char* want;
    } cases[] = {
        /* the artifact's exact bytes */
        {"nnn]\n!<\xc2\x85\xc2\x85NNN", "nnn] !<\nNNN"},
        /* the LF control: 3 breaks -> 2 newlines (libyaml-identical) */
        {"a\n\n\nb", "a\n\nb"},
        /* the NEL tally: 1 break folds to a space, n>1 to n-1 newlines */
        {"a\n!<\xc2\x85"
         "b",
         "a !< b"},
        {"a\n!<\xc2\x85\xc2\x85"
         "b",
         "a !<\nb"},
        {"a\n!<\xc2\x85\xc2\x85\xc2\x85"
         "b",
         "a !<\n\nb"},
        /* the mixed run: LF + NEL^2 -- one tally across the kinds */
        {"a\n!<\n\xc2\x85\xc2\x85"
         "b",
         "a !<\n\nb"},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.in, strlen(c.in), &st);
        ASSERT_NE(doc, nullptr) << c.in;
        EXPECT_EQ(val(yeptris_document_root(doc, 0)), c.want) << c.in;
        yeptris_document_free(doc);
    }
    /* the twin law: the raw-NEL fold equals the normalized (LF) fold
     * byte-strictly on the whole route */
    {
        const std::string raw = "nnn]\n!<" + nel + nel + "NNN";
        const std::string norm = "nnn]\n!<\n\nNNN";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d1 = yeptris_parse(raw.data(), raw.size(), &st);
        ASSERT_NE(d1, nullptr);
        YeptrisDocument d2 = yeptris_parse(norm.data(), norm.size(), &st);
        ASSERT_NE(d2, nullptr);
        std::string v1 = val(yeptris_document_root(d1, 0));
        std::string v2 = val(yeptris_document_root(d2, 0));
        yeptris_document_free(d1);
        yeptris_document_free(d2);
        EXPECT_EQ(v1, "nnn] !<\nNNN") << raw;
        EXPECT_EQ(v1, v2) << "the NEL twin diverges from its LF twin";
    }
    /* the recorder route (per-feed normalization, threaded context)
     * carries the same tally */
    {
        std::vector<std::string> ev = v818_events("nnn]\n!<" + nel + nel + "NNN");
        ASSERT_FALSE(ev.empty());
        bool value_ok = false;
        for (const std::string& s : ev) {
            if (s.find("=nnn] !<\nNNN/") != std::string::npos) {
                value_ok = true;
            }
        }
        EXPECT_TRUE(value_ok) << "the recorder route lost the newline tally";
    }
}

TEST(Parse, NormWalkFlowOpenersOpenAtTokenPositionsOnly) {
    /* the r98 nightly: the #836 phantom had a FLOW half. The
     * unconditioned '[' arm let a plain's interior '[' ("ya200%[")
     * open a PHANTOM flow whose ',' armed the next token slot and a
     * following "!<" opened a phantom verbatim — breaks inside
     * verbatim ride unnormalized, the raw NELs defeated the
     * line-facts kernel, and the fold rendered one fold-SPACE per
     * break instead of the n-1 newline tally. The opener now fires at
     * a token position or directly after the value ':' ("k:{a: 1}");
     * "k: {" rides tok_start already. */
    const std::string nel = "\xc2\x85";
    const std::string lf = "\n";
    struct Row {
        std::string raw;
        std::string lf;
    };
    const Row twins[] = {
        {";!k1<<btag:ya200%[,,,!<!" + nel + nel + nel + "NN$",
         ";!k1<<btag:ya200%[,,,!<!" + lf + lf + lf + "NN$"},
        /* the real flow still opens after the value ':', glued form */
        {"k:{a:!<!x>," + nel + nel + nel + "b}", "k:{a:!<!x>," + lf + lf + lf + "b}"},
        /* and the blank twin keeps riding tok_start */
        {"k: {a:!<!x>," + nel + nel + nel + "b}", "k: {a:!<!x>," + lf + lf + lf + "b}"},
        /* a verbatim INSIDE the real flow keeps raw breaks: closed
         * tag, NELs outside it fold with the flow plain law */
        {"[q,!<!x>," + nel + nel + nel + "b]", "[q,!<!x>," + lf + lf + lf + "b]"},
    };
    for (const Row& r : twins) {
        std::vector<std::string> raw = v818_events(r.raw);
        std::vector<std::string> unix = v818_events(r.lf);
        ASSERT_FALSE(raw.empty()) << r.raw;
        ASSERT_EQ(raw.size(), unix.size()) << r.raw;
        for (size_t i = 0; i < raw.size(); i++) {
            std::string a = raw[i], b = unix[i];
            if (a == "<feed-error>" || b == "<feed-error>") {
                EXPECT_EQ(a, b) << r.raw;
                continue;
            }
            size_t pa = a.rfind('/'), pb = b.rfind('/');
            ASSERT_NE(pa, std::string::npos) << a;
            ASSERT_NE(pb, std::string::npos) << b;
            a.resize(pa);
            b.resize(pb);
            EXPECT_EQ(a, b) << r.raw << " event " << i;
        }
    }
    /* the structure: the r98 artifact's fold takes the n-1 newline
     * tally byte-strictly (libyaml's rendering), never one fold-space
     * per break */
    {
        std::vector<std::string> ev =
            v818_events(";!k1<<btag:ya200%[,,,!<!" + nel + nel + nel + "NN$");
        ASSERT_FALSE(ev.empty());
        bool value_ok = false;
        for (const std::string& s : ev) {
            if (s.find("/=;!k1<<btag:ya200%[,,,!<!\n\nNN") != std::string::npos) {
                value_ok = true;
            }
        }
        EXPECT_TRUE(value_ok) << "the interior-[ fold did not take the newline tally";
    }
}

TEST(Parse, DeepIndentLineKeepsItsIndentPastUint16) {
    /* a 65536-space line wrapped the uint16 line-indent to 0 and the
     * STEP route read it as a dedent: the whole-doc parse kept the
     * line verbatim (libyaml parity, Psych-checked) while the chunked
     * feed errored at the truncated cut — whole-vs-chunked identity,
     * the #839 family. yep_line_info.indent is 32-bit now. */
    const std::string deep(65536, ' ');
    const std::string y = "a: |\n  text\n" + deep + "deep\n  tail\n";
    YeptrisRecorder whole = yeptris_recorder_new();
    ASSERT_NE(whole, nullptr);
    ASSERT_EQ(yeptris_recorder_feed(whole, y.data(), y.size(), 1), YEPTRIS_OK);
    size_t nw = 0;
    const YeptrisEventRecord* rw = yeptris_recorder_records(whole, &nw);
    ASSERT_EQ(nw, 8u) << "doc/map-start/key/scalar/map-end/doc-end + bookkeeping";
    /* the scalar is the longest arena record; its length pins the
     * verbatim deep line (libyaml: 65538 = 65534 spaces + "deep") */
    uint32_t scalar_len = 0;
    for (size_t i = 0; i < nw; i++) {
        if (rw[i].value_len > scalar_len) {
            scalar_len = rw[i].value_len;
        }
    }
    EXPECT_EQ(scalar_len, 65549u) << "the scalar must keep the deep line verbatim";
    /* every split point: the chunked stream must agree with the whole */
    for (size_t k : {size_t{4096}, size_t{65535}, size_t{65536}, size_t{65537}, size_t{66000}}) {
        if (k >= y.size())
            continue;
        YeptrisRecorder ch = yeptris_recorder_new();
        ASSERT_NE(ch, nullptr);
        ASSERT_EQ(yeptris_recorder_feed(ch, y.data(), k, 0), YEPTRIS_OK) << "split " << k;
        ASSERT_EQ(yeptris_recorder_feed(ch, y.data() + k, y.size() - k, 1), YEPTRIS_OK)
            << "split " << k;
        size_t nc = 0;
        yeptris_recorder_records(ch, &nc);
        EXPECT_EQ(nw, nc) << "split " << k;
        yeptris_recorder_free(ch);
    }
    yeptris_recorder_free(whole);
}

TEST(Parse, PlainHexScalarStaysScalar863) {
    /* yeptris#863: on the x86_64-linux and Windows builds a plain
     * scalar under `key:` materialized as a ONE-ELEMENT SEQUENCE
     * (fontist's formula round-trips re-serialized `sha256` values as
     * sequences). arm64-darwin parsed the same document as a scalar.
     * The kind contract is arch-independent: a plain scalar stays a
     * scalar. */
    const char* doc = "resources:\n"
                      "  andale32.exe:\n"
                      "    sha256: "
                      "0524fe42951adc3a7eb870e32f0920313c71f170c859b5f770d82b4ee111e970\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse(doc, strlen(doc), &st);
    ASSERT_NE(d, nullptr) << "status " << (int)st;
    YeptrisNode root = yeptris_document_root(d, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);

    YeptrisNode resources = yeptris_node_map_get(root, "resources", 9);
    ASSERT_NE(resources, nullptr);
    EXPECT_EQ(yeptris_node_kind(resources), YEPTRIS_NODE_MAPPING)
        << "resources must stay a mapping";

    YeptrisNode exe = yeptris_node_map_get(resources, "andale32.exe", 12);
    ASSERT_NE(exe, nullptr);
    EXPECT_EQ(yeptris_node_kind(exe), YEPTRIS_NODE_MAPPING) << "andale32.exe must stay a mapping";

    YeptrisNode sha = yeptris_node_map_get(exe, "sha256", 6);
    ASSERT_NE(sha, nullptr);
    EXPECT_EQ(yeptris_node_kind(sha), YEPTRIS_NODE_SCALAR)
        << "the plain sha256 value must materialize as a scalar, not a sequence";
    EXPECT_EQ(val(sha), "0524fe42951adc3a7eb870e32f0920313c71f170c859b5f770d82b4ee111e970");
    yeptris_document_free(d);
}

TEST(Parse, BlockHeaderCommentTailFoldEndsTheLine) {
    /* the r171 nightly (run 42249881864, main 7a78020,
     * crash-0500383c2a886aef6c49d3e3d15a383a18b0d7ce): 8 bytes
     * "> #<\xc2\x85 t" (no trailing break) -- a folded-block-scalar
     * header whose line ends at the comment's NEL. The normalizer's
     * header token swallowed the tail to '\n' only (no '\n' exists),
     * so the NEL rode unnormalized to the engine, whose comment skip
     * then ate " #<"+NEL+" t" whole: an EMPTY value where libyaml's
     * IS_BREAKZ comment law ends the line at the NEL and reads the
     * content line " t" as "t". The header line is OUTSIDE the
     * block-content area, so the #638 fold law governs its tail
     * (NEL/LS/PS fold, ending the line); the r160 CONTENT law
     * (content NELs stay content) is untouched -- the last case pins
     * it. yeptris's breakless-EOF clip keeps the synthesized break
     * (the suite law, r140), where libyaml stays bare "t" -- the
     * carried fuzz-diff arm classifies that residual. */
    const struct {
        const char* in;
        const char* want;
    } cases[] = {
        {"> #<\xc2\x85 t", "t\n"},     /* the artifact (NEL tail) */
        {"> #x\xc2\x85 t", "t\n"},     /* the '<' is not load-bearing */
        {"> #<\xe2\x80\xa9 t", "t\n"}, /* PS tail */
        {"> #<\xe2\x80\xa8 t", "t\n"}, /* LS tail */
        {"| #<\xc2\x85 t", "t\n"},     /* the literal twin */
        {"> #<\r t", "t\n"},           /* a lone-CR tail ends the line too */
        {"> #x\n t", "t\n"},           /* the ASCII control, unchanged */
        {"> #<\n t", "t\n"},           /* the LF twin, unchanged */
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.in, strlen(c.in), &st);
        ASSERT_NE(doc, nullptr) << "status " << (int)st << " for " << c.in;
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_SCALAR) << c.in;
        EXPECT_EQ(val(root), c.want) << c.in;
        yeptris_document_free(doc);
    }
    /* the r160 law is untouched: a NEL INSIDE the content line stays
     * content (the full C2 85 pair rides the value verbatim) */
    {
        const char* in = ">\n !<\xc2\x85 text9\n\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(in, strlen(in), &st);
        ASSERT_NE(doc, nullptr) << "status " << (int)st;
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(val(root), "!<\xc2\x85 text9\n");
        yeptris_document_free(doc);
    }
    /* chunk identity: the artifact parses to the same value at every
     * two-cut chunking (the streaming header arm ends the line at the
     * NEL too, so the ride-along opens on the content line) */
    {
        const char* y = "> #<\xc2\x85 t";
        size_t ylen = strlen(y);
        auto run = [](const char* buf, size_t len, size_t cut1, size_t cut2) {
            YeptrisRecorder rec = yeptris_recorder_new();
            std::vector<std::string> vals;
            YeptrisStatus st = YEPTRIS_OK;
            auto collect = [&vals](YeptrisRecorder r) {
                size_t n = 0;
                const YeptrisEventRecord* rs = yeptris_recorder_records(r, &n);
                size_t alen = 0;
                const char* arena = yeptris_recorder_arena(r, &alen);
                (void)alen;
                for (size_t i = 0; i < n; i++) {
                    if (rs[i].type == YEPTRIS_EV_SCALAR) {
                        vals.emplace_back(arena + rs[i].value_off, rs[i].value_len);
                    }
                }
            };
            st = yeptris_recorder_feed(rec, buf, cut1, 0);
            if (st == YEPTRIS_OK) {
                collect(rec);
            }
            if (st == YEPTRIS_OK && cut2 > cut1) {
                st = yeptris_recorder_feed(rec, buf + cut1, cut2 - cut1, 0);
                if (st == YEPTRIS_OK) {
                    collect(rec);
                }
            }
            if (st == YEPTRIS_OK && len > cut2) {
                st = yeptris_recorder_feed(rec, buf + cut2, len - cut2, 0);
                if (st == YEPTRIS_OK) {
                    collect(rec);
                }
            }
            if (st == YEPTRIS_OK) {
                st = yeptris_recorder_feed(rec, "", 0, 1);
                if (st == YEPTRIS_OK) {
                    collect(rec);
                }
            }
            if (st != YEPTRIS_OK) {
                vals.emplace_back("<error>");
            }
            yeptris_recorder_free(rec);
            return vals;
        };
        std::vector<std::string> whole = run(y, ylen, ylen, ylen);
        ASSERT_EQ(whole.size(), 1u);
        EXPECT_EQ(whole[0], "t\n");
        for (size_t cut1 = 1; cut1 < ylen; cut1++) {
            for (size_t cut2 = cut1; cut2 < ylen; cut2++) {
                std::vector<std::string> got = run(y, ylen, cut1, cut2);
                EXPECT_EQ(got, whole) << "cuts " << cut1 << "," << cut2;
            }
        }
    }
}

/* ---- an alias node carries no properties (issue #1905, r442) -------------
 *
 * YAML 1.2.2 §7.1 [104] c-ns-alias-node ::= c-alias ns-anchor-name, and its
 * prose: "an alias node must not specify any properties or content, as
 * these were already specified at the first occurrence of the node". The
 * grammar agrees: [159] ns-flow-yaml-node and [161] ns-flow-node offer
 * c-ns-properties only before CONTENT or an empty node ("A complete flow
 * node also has optional node properties, except for alias nodes"), and a
 * block node reaches an alias through [196]/[197]'s ns-flow-node. [200]
 * s-l+block-collection is the one props-first form: a props-only line's
 * properties belong to the COLLECTION that opens on the next line, so the
 * suite's 26DV ("top3: &node3 / *alias1 : scalar3" -> +MAP &node3 /
 * =ALI *alias1 / =VAL :scalar3) stays legal and its alias carries nothing.
 * Measured: libfyaml rejects every violating form in both dialects
 * ("unexpected alias", at the star); libyaml's parser reads the properties
 * as an anchored/tagged empty node and fails on the alias token. The
 * engine attached them to the alias and the event dump dropped them
 * silently ("[*a,&a:a\n*a]" -> "+SEQ =ALI *a -SEQ"), and on the 26DV path
 * the DOM's alias KEY held the mapping's anchor. */

namespace {

const char kR442Reason[] = "an alias node must not specify any properties";

struct R442Bad {
    const char* y;
    uint32_t line; /* the alias star, 1-based */
    uint32_t col;
};

/* every violating spelling: flow (same line, both property orders, a run
 * that spans a break), block (a key's value, a dash's entry, a document
 * root, a flow key, and a props-only line -- across blank lines and
 * comments -- whose node is the alias) */
const R442Bad kR442Bad[] = {
    {"[&a x, &b *a]\n", 1, 11},          {"[&a x, !t *a]\n", 1, 11},
    {"[&a x, !t &b *a]\n", 1, 14},       {"[&a x, &b !t *a]\n", 1, 14},
    {"[&a x, &b\n*a]\n", 2, 1},          {"x: &a 1\nk: &b *a\n", 2, 7},
    {"x: &a 1\nk: !t *a\n", 2, 7},       {"x: &a 1\nk: &b !t *a\n", 2, 10},
    {"x: &a 1\nk: &b\n  *a\n", 3, 3},    {"x: &a 1\nk: !t\n  *a\n", 3, 3},
    {"x: &a 1\nk: !t &b\n  *a\n", 3, 3}, {"x: &a 1\nk: !!str &b\n  *a\n", 3, 3},
    {"x: &a 1\nk: &b\n\n  *a\n", 4, 3},  {"x: &a 1\nk: &b # c\n  *a\n", 3, 3},
    {"- &a x\n- &b *a\n", 2, 6},         {"- &a x\n- !t *a\n", 2, 6},
    {"- &a x\n- &b\n  *a\n", 3, 3},      {"x: &a 1\n--- &b *a\n", 2, 8},
    {"x: &a 1\nk: {&b *a: 2}\n", 2, 8},  {"x: &a 1\nk: {&b\n*a: 2}\n", 3, 1},
    {"&a x\n--- &b\n*a\n", 3, 1},
};

/* the issue's exact 12 bytes */
const char kR442Issue[] = "[*a,&a:a\n*a]";

const YeptrisSchema kR442Schemas[] = {YEPTRIS_SCHEMA_12_CORE, YEPTRIS_SCHEMA_11_COMPAT,
                                      YEPTRIS_SCHEMA_12_JSON, YEPTRIS_SCHEMA_12_FULL};

} // namespace

TEST(ParseR442, PropertiesBeforeAnAliasAreRejectedOnEverySchema) {
    for (const R442Bad& c : kR442Bad) {
        SCOPED_TRACE(c.y);
        for (YeptrisSchema s : kR442Schemas) {
            YeptrisParseOptions o;
            memset(&o, 0, sizeof(o));
            o.schema = s;
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument doc = yeptris_parse_ex(c.y, strlen(c.y), &o, &st);
            EXPECT_EQ(doc, nullptr) << "schema " << s;
            EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << "schema " << s;
            yeptris_document_free(doc);
            uint32_t line = 0, col = 0;
            const char* msg = yeptris_last_error(&line, &col);
            EXPECT_STREQ(msg, kR442Reason) << "schema " << s;
            EXPECT_EQ(line, c.line) << "schema " << s;
            EXPECT_EQ(col, c.col) << "schema " << s;
        }
        /* the eager DOM route (the default route carries the record tape) */
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_eager_ex(c.y, strlen(c.y), nullptr, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        yeptris_document_free(doc);
        EXPECT_EQ(yep_error_tls()->code, YEP_ERR_UNEXPECTED);
        EXPECT_STREQ(yep_error_tls()->msg, kR442Reason);
        EXPECT_EQ(yep_error_tls()->line, c.line);
        EXPECT_EQ(yep_error_tls()->col, c.col);
        /* the marshal route (the tape walk) rejects too */
        char* out = NULL;
        size_t olen = 0;
        EXPECT_NE(yeptris_marshal(c.y, strlen(c.y), YEPTRIS_SCHEMA_11_COMPAT,
                                  YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen),
                  0);
        free(out);
    }
}

TEST(ParseR442, TheEventRoutesRejectTheIssueInput) {
    /* before the fix the pull/push routes emitted "+SEQ [] / =ALI *a" -- the
     * alias event carrying (and the dump dropping) the "&a:a" property.
     * libfyaml's stream for the same bytes is +SEQ [] / =ALI *a / error
     * "unexpected alias" at the second star: the same events, then the same
     * rejection. */
    const size_t n = sizeof(kR442Issue) - 1;
    {
        YeptrisPullParser pull = yeptris_pull_new(kR442Issue, n);
        ASSERT_NE(pull, nullptr);
        int aliases = 0;
        int others = 0;
        for (;;) {
            const YeptrisEvent* ev = yeptris_pull_next(pull);
            if (ev == nullptr) {
                break;
            }
            if (ev->type == YEPTRIS_EV_ALIAS) {
                aliases++;
                /* the alias event carries no property */
                EXPECT_EQ(ev->anchor, nullptr);
                EXPECT_EQ(ev->tag, nullptr);
            } else if (ev->type != YEPTRIS_EV_STREAM_START &&
                       ev->type != YEPTRIS_EV_DOCUMENT_START &&
                       ev->type != YEPTRIS_EV_SEQUENCE_START) {
                others++;
            }
        }
        uint32_t line = 0, col = 0;
        EXPECT_EQ(yeptris_pull_status(pull, &line, &col), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(line, 2u);
        EXPECT_EQ(col, 1u);
        EXPECT_EQ(aliases, 1); /* the first *a: the event routes never compose */
        EXPECT_EQ(others, 0);  /* no node of the second entry was built */
        yeptris_pull_free(pull);
    }
    {
        int events = 0;
        EXPECT_EQ(yeptris_push_parse(kR442Issue, n, push_count, &events), YEPTRIS_ERROR_PARSE);
        EXPECT_STREQ(yep_error_tls()->msg, kR442Reason);
        EXPECT_EQ(yep_error_tls()->line, 2u);
        EXPECT_EQ(yep_error_tls()->col, 1u);
    }
    {
        /* the record tape composes, so the issue's input answers its FIRST
         * defect (the dangling alias) -- and a resolved anchor reaches the
         * law on this route too */
        const char* y = "[&a x, &b *a]";
        YeptrisRecorder rec = yeptris_recorder_new();
        ASSERT_NE(rec, nullptr);
        EXPECT_EQ(yeptris_recorder_feed(rec, y, strlen(y), 1), YEPTRIS_ERROR_PARSE);
        uint32_t line = 0, col = 0;
        EXPECT_EQ(yeptris_recorder_status(rec, &line, &col), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(line, 1u);
        EXPECT_EQ(col, 11u);
        yeptris_recorder_free(rec);
    }
}

TEST(ParseR442, TheValidNeighboursStillParseAndRoundTrip) {
    const char* ok[] = {
        "[&a x, *a]\n",
        "[!t &a x, *a]\n",
        "[&a !t x, *a]\n",
        "[&a, !t]\n", /* properties with no node: an anchored / tagged empty */
        "x: &a 1\nk: *a\n",
        "x: &a 1\nk: *a # c\n",
        /* 26DV: a props-only line's property is the MAPPING's; the alias
         * KEY carries nothing */
        "a: &alias1 one\ntop3: &node3\n  *alias1 : scalar3\n",
        /* the same form with a value behind the alias key: spaced and glued
         * colons, a tag, a full tag */
        "x: &a 1\nk: &b\n  *a : 2\n",
        "x: &a 1\nk: &b\n  *a: 2\n",
        "x: &a 1\nk: !t\n  *a : 2\n",
        "x: &a 1\nk: !!str &b\n  *a : 2\n",
        /* the properties go to a collection; the alias is another node */
        "x: &a 1\nk: &b\n  [*a]\n",
        "x: &a 1\nk: &b\n  - *a\n",
        "x: &a 1\nk: &b\n  <<: *a\n  j: 2\n",
        /* an alias as a simple key, as an explicit key's value, in a run */
        "x: &a 1\n*a : 2\n",
        "x: &a 1\n? &b y\n: *a\n",
        "x: &a 1\n[*a, &b y, *b]\n",
    };
    for (const char* y : ok) {
        SCOPED_TRACE(y);
        for (YeptrisSchema s : kR442Schemas) {
            YeptrisParseOptions o;
            memset(&o, 0, sizeof(o));
            o.schema = s;
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument doc = yeptris_parse_ex(y, strlen(y), &o, &st);
            ASSERT_NE(doc, nullptr)
                << "schema " << s << ": " << yeptris_last_error(nullptr, nullptr);
            size_t l1 = 0;
            char* s1 = yeptris_serialize(doc, &l1);
            ASSERT_NE(s1, nullptr);
            YeptrisStatus st2 = YEPTRIS_OK;
            YeptrisDocument doc2 = yeptris_parse_ex(s1, l1, &o, &st2);
            ASSERT_NE(doc2, nullptr) << s1;
            size_t l2 = 0;
            char* s2 = yeptris_serialize(doc2, &l2);
            EXPECT_TRUE(s2 != NULL && l1 == l2 && memcmp(s1, s2, l1) == 0) << s1;
            free(s2);
            yeptris_document_free(doc2);
            free(s1);
            yeptris_document_free(doc);
        }
    }
}

TEST(ParseR442, ThePropsOnlyLinesPropertyBelongsToTheMappingNotTheAliasKey) {
    /* the suite's 26DV shape: before the fix the DOM's alias KEY carried
     * "node3" -- the mapping's own anchor, riding the alias event */
    const char* y = "a: &alias1 one\ntop3: &node3\n  *alias1 : scalar3\n";
    for (YeptrisDocument doc : {yeptris_parse(y, strlen(y), nullptr),
                                yeptris_parse_eager_ex(y, strlen(y), nullptr, nullptr)}) {
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        YeptrisNode top3 = yeptris_node_map_get(root, "top3", 4);
        ASSERT_NE(top3, nullptr);
        ASSERT_EQ(yeptris_node_kind(top3), YEPTRIS_NODE_MAPPING);
        YeptrisNode key = nullptr;
        YeptrisNode value = nullptr;
        ASSERT_EQ(yeptris_node_map_at(top3, 0, &key, &value), 0); /* 0: the pair was written */
        ASSERT_NE(key, nullptr);
        ASSERT_EQ(yeptris_node_kind(key), YEPTRIS_NODE_ALIAS);
        size_t al = 7;
        const char* a = yeptris_node_anchor(key, &al);
        EXPECT_TRUE(a == nullptr || al == 0) << "the alias key carries an anchor: " << (a ? a : "");
        size_t tl = 7;
        const char* t = yeptris_node_tag(key, &tl);
        EXPECT_TRUE(t == nullptr || tl == 0);
        size_t ml = 0;
        const char* ma = yeptris_node_anchor(top3, &ml);
        ASSERT_NE(ma, nullptr);
        EXPECT_EQ(std::string(ma, ml), "node3");
        EXPECT_EQ(val(value), "scalar3");
        yeptris_document_free(doc);
    }
}

TEST(ParseR442, ABareDanglingAliasStillReportsTheUndefinedAnchor) {
    /* the law is about PROPERTIES: a bare "*a" has none, so the dangling
     * check is unchanged; with a property the §7.1 [104] violation is
     * reported first (libfyaml's order) */
    const char* y = "[*a]\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    yeptris_document_free(doc);
    EXPECT_EQ(yep_error_tls()->code, YEP_ERR_UNDEFINED_ALIAS);
    EXPECT_STREQ(yep_error_tls()->msg, "alias references an undefined anchor");
    EXPECT_EQ(yep_error_tls()->line, 1u);
    EXPECT_EQ(yep_error_tls()->col, 2u);

    const char* z = "[&b *a]\n";
    st = YEPTRIS_OK;
    doc = yeptris_parse(z, strlen(z), &st);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    yeptris_document_free(doc);
    EXPECT_EQ(yep_error_tls()->code, YEP_ERR_UNEXPECTED);
    EXPECT_STREQ(yep_error_tls()->msg, kR442Reason);
    EXPECT_EQ(yep_error_tls()->line, 1u);
    EXPECT_EQ(yep_error_tls()->col, 5u);
}

TEST(ParseR442, TheFailingDocumentDoesNotTouchItsNeighbours) {
    /* the per-document channel: a stream keeps its good documents around a
     * rejected one, each with its own line/column */
    const char* y = "x: &a 1\nk: &b *a\n---\nok: 1\n---\n- &b *a\n---\nj: 2\n";
    yeptris_stream_iter* it = yeptris_stream_iter_new(y, strlen(y), nullptr);
    ASSERT_NE(it, nullptr);
    YeptrisDocument doc = nullptr;
    size_t index = 0;
    uint32_t line = 0, col = 0;
    EXPECT_EQ(yeptris_stream_iter_next(it, &doc, &index), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(index, 0u);
    EXPECT_EQ(yeptris_stream_iter_status(it, &line, &col), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(line, 2u);
    EXPECT_EQ(col, 7u);
    EXPECT_STREQ(yeptris_last_error(nullptr, nullptr), kR442Reason);
    ASSERT_EQ(yeptris_stream_iter_next(it, &doc, &index), YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(index, 1u);
    EXPECT_EQ(map_str(yeptris_document_root(doc, 0), "ok"), "1");
    yeptris_document_free(doc);
    EXPECT_EQ(yeptris_stream_iter_next(it, &doc, &index), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(doc, nullptr);
    EXPECT_EQ(index, 2u);
    EXPECT_EQ(yeptris_stream_iter_status(it, &line, &col), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(line, 2u); /* the document's own frame: "- &b *a" is its line 2 */
    EXPECT_EQ(col, 6u);
    EXPECT_STREQ(yeptris_last_error(nullptr, nullptr), kR442Reason);
    ASSERT_EQ(yeptris_stream_iter_next(it, &doc, &index), YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(index, 3u);
    EXPECT_EQ(map_str(yeptris_document_root(doc, 0), "j"), "2");
    yeptris_document_free(doc);
    EXPECT_EQ(yeptris_stream_iter_next(it, &doc, &index), YEPTRIS_OK);
    EXPECT_EQ(doc, nullptr);
    yeptris_stream_iter_free(it);
}

/* ---- r444 (issue #1913): the tab-led continuation line behind a lone
 * CR break ------------------------------------------------------------- */

/* issue #1913 (the nightly's 268-byte artifact, run 49265827631): the
 * round-120 law's defer-scan rode memchr('\n') alone, so a tab-led
 * continuation line whose break was a bare CR ("...\":\r\t\"\"}") inside
 * a flow span past the tape classify's 256-byte budget rode the lenient
 * walk's ws loops as separation — parse accepted, the marshal drain's
 * engine rejected ("tab character used as indentation"), splitting
 * parseable from marshalable. The suite's Y79Y#4 law owns the verdict
 * (the round-120 comment in tape.c): the walk now defers a CR break's
 * col-0 tab exactly like an LF one — the parse entry rejects and every
 * route agrees. The reduced seed is the corpus pin
 * test/fuzz/corpus/parse/flow-tabled-cr-continuation-r444*.bin. */
TEST(ParseR444, TabAfterCrContinuationDefersToEngine) {
    std::string y = "{}: {\"" + std::string(254, '-') + "\":\r\t\"\"}";
    const YeptrisParseOptions opts = {YEPTRIS_SCHEMA_11_COMPAT, 0, 0, 0, 0};
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_ex(y.data(), y.size(), &opts, &st);
    EXPECT_EQ(doc, nullptr) << st;

    char* out = NULL;
    size_t olen = 0;
    st = yeptris_marshal(y.data(), y.size(), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS,
                         &out, &olen);
    yeptris_marshal_free(out);
    EXPECT_NE(st, YEPTRIS_OK);
    EXPECT_STREQ(yeptris_last_error(nullptr, nullptr), "tab character used as indentation");
}

TEST(ParseR444, TabContinuationBreakShapesAgree) {
    /* every break shape the walk can carry defers the same way: the LF
     * form (round 120), the CRLF pair (its tab follows the LF), and the
     * lone CR this round closed. The 253-dash form sits inside the
     * classify budget: the strict walker refuses the tab and the general
     * kernel rules — one verdict below the budget and above it. */
    const YeptrisParseOptions opts = {YEPTRIS_SCHEMA_11_COMPAT, 0, 0, 0, 0};
    const char* breaks[] = {"\n\t", "\r\n\t", "\r\t"};
    for (const char* br : breaks) {
        std::string y = "{}: {\"" + std::string(254, '-') + "\":" + br + "\"\"}";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_ex(y.data(), y.size(), &opts, &st);
        EXPECT_EQ(doc, nullptr) << br << " st=" << st;
    }
    std::string under = "{}: {\"" + std::string(253, '-') + "\":\r\t\"\"}";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_ex(under.data(), under.size(), &opts, &st);
    EXPECT_EQ(doc, nullptr) << st;
}

TEST(ParseR444, InlineTabSeparationStillParses) {
    /* the other side of the law (6HB6): in-line tabs are separation —
     * s-white — and the CR arm must not touch them */
    const YeptrisParseOptions opts = {YEPTRIS_SCHEMA_11_COMPAT, 0, 0, 0, 0};
    const char* y = "{\"a\"\t:\t1\t}";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_ex(y, strlen(y), &opts, &st);
    ASSERT_NE(doc, nullptr) << st;
    yeptris_document_free(doc);
    char* out = NULL;
    size_t olen = 0;
    st = yeptris_marshal(y, strlen(y), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_MARSHAL_ALL_DOCS, &out,
                         &olen);
    yeptris_marshal_free(out);
    EXPECT_EQ(st, YEPTRIS_OK);
}

/* The corpus sweep rides dirent: POSIX only, exactly like YTape's
 * PsychPureCorpusMatches (the MSVC shim serves the C walkers; no C++
 * TU compiles it). */
#ifndef _WIN32
TEST(MarshalR444, ParseableCorpusMustMarshal) {
    /* the fuzz_roundtrip.c:42 contract, pinned over the whole fuzz parse
     * corpus: parse_ex (11_COMPAT) success implies marshal success (OK
     * or UNSUPPORTED) — the value drain's engine route may never reject
     * what the parse entry accepted */
    DIR* dp = opendir(TEST_FUZZ_PARSE_CORPUS_DIR);
    ASSERT_NE(dp, nullptr) << TEST_FUZZ_PARSE_CORPUS_DIR;
    struct dirent* de = nullptr;
    unsigned tried = 0, parsed = 0;
    while ((de = readdir(dp)) != nullptr) {
        size_t nl = strlen(de->d_name);
        if (nl < 5 || strcmp(de->d_name + nl - 4, ".bin") != 0) {
            continue;
        }
        std::string path = std::string(TEST_FUZZ_PARSE_CORPUS_DIR) + "/" + de->d_name;
        FILE* f = fopen(path.c_str(), "rb");
        ASSERT_NE(f, nullptr) << path;
        std::string body;
        char buf[4096];
        size_t got = 0;
        while ((got = fread(buf, 1, sizeof(buf), f)) > 0) {
            body.append(buf, got);
        }
        fclose(f);
        tried++;
        const YeptrisParseOptions opts = {YEPTRIS_SCHEMA_11_COMPAT, 0, 0, 0, 0};
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_ex(body.data(), body.size(), &opts, &st);
        if (doc == nullptr) {
            continue; /* unparseable: the contract is vacuous */
        }
        parsed++;
        SCOPED_TRACE(path);
        char* out = NULL;
        size_t olen = 0;
        YeptrisStatus ms = yeptris_marshal(body.data(), body.size(), YEPTRIS_SCHEMA_11_COMPAT,
                                           YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
        yeptris_marshal_free(out);
        EXPECT_TRUE(ms == YEPTRIS_OK || ms == YEPTRIS_ERROR_UNSUPPORTED)
            << de->d_name << " marshal st=" << ms << " err=" << yeptris_last_error(NULL, NULL);
        yeptris_document_free(doc);
    }
    closedir(dp);
    EXPECT_GT(tried, 100u) << "the corpus sweep ran";
    EXPECT_GT(parsed, 50u) << "the corpus sweep parsed";
}
#endif /* _WIN32 */

/* #1935's small-document row: the canonical small.yaml fixture opens
 * with a "---" line and every one of its keys LEADS with a
 * non-structural ':' (":config:", the Ruby symbol shape). The fused
 * block runner bailed on both — the sweep's stop sat on the key's own
 * first byte, and the marker line was the engine's alone — so the whole
 * ~160-byte document rode the engine route, whose create memset (205
 * KiB of tables) was half the parse. Both shapes ride the fused runner
 * now: this pins the ROUTE (the ledger's law: output parity cannot see
 * a route-identity break — the runner must own them), the tree parity
 * against the eager engine-built DOM, and the shapes that stay with the
 * engine (a same-line node, a marker comment, an empty key, the
 * mapping-values error, a second document, an explicit end marker, the
 * marker alone, a flow value). */
TEST(Parse, LeadingMarkerAndSymbolKeysRideTheFusedWalk) {
    const char* rides[] = {
        "---\n:config:\n  :database:\n    :host: localhost\n    :port: 5432\n",
        ":config:\n  :cache:\n    :enabled: true\n    :ttl: 3600\n",
        ":a:b: 1\n", /* an embedded non-structural colon stays in the key */
        ":a : 1\n",  /* the trailing spaces trim off the key */
        "k:\n  :a: 1\n",
        ":a:\n  :b:\n    :c: 3\n",
        "---\r\n:config:\r\n  :host: localhost\r\n",
        "---\t \n:config: 1\n",
        ":a: 1 # comment\n",
        ":a:\n  b: 1\n",
        "x: 1\n:a: 2\n",
        ":a:\n  - 1\n  - 2\n",
    };
    for (const char* y : rides) {
        /* route: the fused runner must own the whole document */
        yep_ytape t;
        ASSERT_EQ(ytap_init(&t, y, strlen(y), 0), 0) << y;
        int owned = ytap_fused_run(&t, NULL);
        ytap_free(&t);
        ASSERT_EQ(owned, 0) << y;
        /* tree parity: the lazy (fused-owned) route vs the eager engine DOM */
        YeptrisStatus se = YEPTRIS_OK, sl = YEPTRIS_OK;
        YeptrisDocument e = yeptris_parse_eager_ex(y, strlen(y), NULL, &se);
        YeptrisDocument l = yeptris_parse_ytape_ex(y, strlen(y), NULL, &sl);
        ASSERT_NE(e, nullptr) << y;
        ASSERT_NE(l, nullptr) << y;
        size_t elen = 0, llen = 0;
        char* es = yeptris_serialize_json(e, &elen);
        char* ls = yeptris_serialize_json(l, &llen);
        ASSERT_NE(es, nullptr);
        ASSERT_NE(ls, nullptr);
        EXPECT_EQ(std::string(es, elen), std::string(ls, llen)) << y;
        /* the key IS the symbol: the leading ':' never splits it */
        YeptrisNode re = yeptris_document_root(e, 0);
        YeptrisNode rl = yeptris_document_root(l, 0);
        YeptrisNode k0 = NULL, v0 = NULL;
        ASSERT_EQ(yeptris_node_map_at(rl, 0, &k0, &v0), 0) << y;
        YeptrisNode ek0 = NULL, ev0 = NULL;
        ASSERT_EQ(yeptris_node_map_at(re, 0, &ek0, &ev0), 0) << y;
        EXPECT_EQ(val(k0), val(ek0)) << y;
        free(es);
        free(ls);
        yeptris_document_free(e);
        yeptris_document_free(l);
    }
    /* the shapes that stay with the engine route */
    const char* engine_owns[] = {
        "---\n",                        /* the marker alone: an empty document */
        "--- a: 1\n",                   /* a same-line node after the marker */
        "--- # c\n:config: 1\n",        /* a comment on the marker line */
        ": 1\n",                        /* the empty key: the two-scalar form */
        ":a: b: c\n",                   /* mapping values are not allowed here */
        ":config: 1\n...\n",            /* the explicit document end */
        ":config: 1\n---\n:other: 2\n", /* a second document */
        ":a: [1, 2]\n",                 /* a flow value */
    };
    for (const char* y : engine_owns) {
        yep_ytape t;
        ASSERT_EQ(ytap_init(&t, y, strlen(y), 0), 0) << y;
        int owned = ytap_fused_run(&t, NULL);
        ytap_free(&t);
        EXPECT_NE(owned, 0) << y;
    }
}
