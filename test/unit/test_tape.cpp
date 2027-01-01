// test_tape.cpp — the compact JSON tape (TODO.restructure/85, v2
// records). Pins: record kinds and OPEN/CLOSE links, zero-copy spans,
// LAZY numbers (span records at parse; yeptris_tape_convert at
// materialize — int64 exact, beyond-int64 flagged), scalar roots,
// strict-JSON rejects, error parity with yeptris_parse_json, and the
// free/reuse contract.
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <string>

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/tape.h>

namespace {

struct TapeGuard {
    yeptris_json_tape t{};

    ~TapeGuard() {
        yeptris_tape_free(&t);
    }

    YeptrisStatus parse(const char* s) {
        return yeptris_parse_json_tape(s, strlen(s), &t);
    }

    // convert every record; arrays sized to count
    size_t convert_all(int64_t* iv, double* dv) {
        return yeptris_tape_convert(&t, 0, t.count, iv, dv);
    }
};

TEST(Tape, LongSimpleKeyVerdictRidesTheWalk) {
    /* the >1024 simple-key verdict settles DURING the lenient walk (one
     * compare per map key); the post-scan re-walk of the whole tape cost
     * 16% of the json-users parse lane (#739 profile, 2026-10-28). The
     * walk's verdict must equal the law on both sides of the boundary:
     * the budget counts the RAW content + two quotes, characters not
     * bytes (the round-108 law the scan still owns for candidates). */
    yeptris_json_tape t{};
    auto tape_ok = [](const std::string& json, yeptris_json_tape* tape) {
        int ok = yeptris_parse_json_tape_lenient(json.data(), json.size(), tape) == YEPTRIS_OK;
        yeptris_tape_free(tape); /* a FAILED walk still owns its carve */
        return ok;
    };
    auto tape_rejects = [](const std::string& json, yeptris_json_tape* tape) {
        int rc = yeptris_parse_json_tape_lenient(json.data(), json.size(), tape);
        yeptris_tape_free(tape);
        return rc;
    };
    YeptrisStatus st = YEPTRIS_OK;
    { /* under the limit: every route accepts */
        std::string k(100, 'a');
        std::string json = "{\"k\":\"" + k + "\"}";
        EXPECT_TRUE(tape_ok(json, &t));
        YeptrisDocument d = yeptris_parse_json(json.data(), json.size(), &st);
        EXPECT_NE(d, nullptr);
        yeptris_document_free(d);
    }
    { /* over the limit: the DOM route defers to the engine's clean
       * error — and the lenient tape entry keeps its round-108
       * marshal-parity reject (the walk verdict drives both) */
        std::string k(1100, 'a');
        std::string json = "{\"k\":\"v\",\"" + k + "\":1}";
        EXPECT_EQ(tape_rejects(json, &t), YEPTRIS_ERROR_PARSE);
        /* the DOM route's own fallback builder has always accepted the
         * long key (strict JSON has no limit) — the walk-set verdict
         * must not change that split */
        YeptrisDocument d = yeptris_parse_json(json.data(), json.size(), &st);
        EXPECT_NE(d, nullptr);
        yeptris_document_free(d);
    }
    { /* a long VALUE never trips the law: keys only */
        std::string v(1100, 'v');
        std::string json = "{\"k\":\"" + v + "\"}";
        EXPECT_TRUE(tape_ok(json, &t));
        YeptrisDocument d = yeptris_parse_json(json.data(), json.size(), &st);
        EXPECT_NE(d, nullptr);
        yeptris_document_free(d);
    }
    { /* nested maps: the law covers every depth's key slots */
        std::string k(1100, 'n');
        std::string json = "{\"outer\":{\"" + k + "\":1}}";
        EXPECT_EQ(tape_rejects(json, &t), YEPTRIS_ERROR_PARSE);
    }
}

TEST(JsonTape, SeqRecordsSpansAndLinks) {
    TapeGuard tp;
    ASSERT_EQ(tp.parse("[1, \"a\", true, null, 2.5]"), YEPTRIS_OK);
    ASSERT_EQ(tp.t.count, 8u); // DOC OPEN INT STR TRUE NULL FLOAT CLOSE
    EXPECT_EQ(tp.t.kinds[0], YEP_T_DOC);
    EXPECT_EQ(tp.t.kinds[1], YEP_T_SEQ_OPEN);
    EXPECT_EQ(tp.t.kinds[2], YEP_T_INT);
    EXPECT_EQ(tp.t.kinds[3], YEP_T_STR);
    EXPECT_EQ(tp.t.kinds[4], YEP_T_TRUE);
    EXPECT_EQ(tp.t.kinds[5], YEP_T_NULL);
    EXPECT_EQ(tp.t.kinds[6], YEP_T_FLOAT);
    EXPECT_EQ(tp.t.kinds[7], YEP_T_CLOSE);

    // the STR span borrows the input: offset of 'a' in the literal
    EXPECT_EQ(tp.t.offs[3], 5u);
    EXPECT_EQ(tp.t.lens[3], 1u);
    // lazy numbers: the spans point at the digit text
    EXPECT_EQ(tp.t.offs[2], 1u);
    EXPECT_EQ(tp.t.lens[2], 1u); // "1"
    EXPECT_EQ(tp.t.lens[6], 3u); // "2.5"

    EXPECT_EQ(tp.t.offs[1], 7u); // OPEN -> matching CLOSE
    EXPECT_EQ(tp.t.offs[7], 1u); // CLOSE -> matching OPEN
}

TEST(JsonTape, MapKeysAreStrRecordsInDocumentOrder) {
    TapeGuard tp;
    ASSERT_EQ(tp.parse("{\"id\": 7, \"ok\": false}"), YEPTRIS_OK);
    ASSERT_EQ(tp.t.count, 7u); // DOC OPEN STR INT STR FALSE CLOSE
    EXPECT_EQ(tp.t.kinds[1], YEP_T_MAP_OPEN);
    EXPECT_EQ(tp.t.kinds[2], YEP_T_STR); // "id"
    // the span starts after the opening quote
    EXPECT_EQ(tp.t.offs[2], 2u);
    EXPECT_EQ(tp.t.lens[2], 2u);
    EXPECT_EQ(tp.t.kinds[3], YEP_T_INT);
    EXPECT_EQ(tp.t.offs[3], 7u);
    EXPECT_EQ(tp.t.lens[3], 1u);         // "7"
    EXPECT_EQ(tp.t.kinds[4], YEP_T_STR); // "ok"
    EXPECT_EQ(tp.t.lens[4], 2u);
    EXPECT_EQ(tp.t.kinds[5], YEP_T_FALSE);
    EXPECT_EQ(tp.t.offs[1], 6u);
    EXPECT_EQ(tp.t.offs[6], 1u);
}

TEST(JsonTape, NestedContainersLinkTheirOwnCloses) {
    TapeGuard tp;
    ASSERT_EQ(tp.parse("{\"a\": [1, {\"b\": null}]}"), YEPTRIS_OK);
    // DOC MAP STR SEQ INT MAP STR NULL CLOSE CLOSE CLOSE
    ASSERT_EQ(tp.t.count, 11u);
    EXPECT_EQ(tp.t.offs[1], 10u); // outer map  1 <-> 10
    EXPECT_EQ(tp.t.offs[10], 1u);
    EXPECT_EQ(tp.t.offs[3], 9u); // seq        3 <-> 9
    EXPECT_EQ(tp.t.offs[9], 3u);
    EXPECT_EQ(tp.t.offs[5], 8u); // inner map  5 <-> 8
    EXPECT_EQ(tp.t.offs[8], 5u);
}

TEST(JsonTape, ScalarRootsRecordSpans) {
    struct {
        const char* src;
        uint8_t kind;
        const char* span;
    } cases[] = {
        {"42", YEP_T_INT, "42"},      {"  -7  ", YEP_T_INT, "-7"},  {"-3.5", YEP_T_FLOAT, "-3.5"},
        {"1e3", YEP_T_FLOAT, "1e3"},  {"true", YEP_T_TRUE, "true"}, {"false", YEP_T_FALSE, "false"},
        {"null", YEP_T_NULL, "null"},
    };
    for (const auto& c : cases) {
        TapeGuard tp;
        ASSERT_EQ(tp.parse(c.src), YEPTRIS_OK) << c.src;
        ASSERT_EQ(tp.t.count, 2u) << c.src; // DOC + the root record
        EXPECT_EQ(tp.t.kinds[1], c.kind) << c.src;
        EXPECT_EQ(tp.t.lens[1], strlen(c.span)) << c.src;
        EXPECT_EQ(memcmp((const char*)tp.t._src + tp.t.offs[1], c.span, strlen(c.span)), 0)
            << c.src;
    }

    TapeGuard str;
    ASSERT_EQ(str.parse("\"hi\""), YEPTRIS_OK);
    ASSERT_EQ(str.t.count, 2u);
    EXPECT_EQ(str.t.kinds[1], YEP_T_STR);
    EXPECT_EQ(str.t.offs[1], 1u); // inside the quotes
    EXPECT_EQ(str.t.lens[1], 2u);
}

TEST(JsonTape, ConvertMaterializesTheNumberContract) {
    TapeGuard tp;
    ASSERT_EQ(tp.parse("[9223372036854775807, -9223372036854775808, 2.5, -0.5e1]"), YEPTRIS_OK);
    int64_t iv[8] = {0x7E7E7E7E7E7E7E7E, 0x7E7E7E7E7E7E7E7E, 0x7E7E7E7E7E7E7E7E,
                     0x7E7E7E7E7E7E7E7E, 0x7E7E7E7E7E7E7E7E, 0x7E7E7E7E7E7E7E7E,
                     0x7E7E7E7E7E7E7E7E, 0x7E7E7E7E7E7E7E7E};
    double dv[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    ASSERT_EQ(tp.convert_all(iv, dv), 4u);
    EXPECT_EQ(iv[2], INT64_MAX);
    EXPECT_EQ(iv[3], INT64_MIN);
    EXPECT_DOUBLE_EQ(dv[4], 2.5);
    EXPECT_DOUBLE_EQ(dv[5], -5.0);
    EXPECT_EQ(tp.t.int_min, 0); // both ints fit exactly
    // non-number slots untouched
    EXPECT_EQ(iv[1], (int64_t)0x7E7E7E7E7E7E7E7E);
    EXPECT_EQ(tp.t.kinds[1], YEP_T_SEQ_OPEN);

    // beyond int64: the INT span converts to the approximate double
    TapeGuard over;
    ASSERT_EQ(over.parse("[9223372036854775808, -9223372036854775809]"), YEPTRIS_OK);
    EXPECT_EQ(over.t.kinds[2], YEP_T_INT); // integer TEXT stays INT
    EXPECT_EQ(over.t.kinds[3], YEP_T_INT);
    EXPECT_EQ(over.t.int_min, 0); // parse-time: not yet discovered
    int64_t oiv[4] = {};
    double odv[4] = {};
    ASSERT_EQ(over.convert_all(oiv, odv), 2u);
    EXPECT_EQ(over.t.int_min, 1); // flagged at materialize
    EXPECT_DOUBLE_EQ(odv[2], 9223372036854775808.0);
    EXPECT_DOUBLE_EQ(odv[3], -9223372036854775808.0);

    // NULL out arrays: count and int_min still work
    TapeGuard n;
    ASSERT_EQ(n.parse("[3, 4]"), YEPTRIS_OK);
    EXPECT_EQ(n.convert_all(NULL, NULL), 2u);

    // contract violations
    EXPECT_EQ(yeptris_tape_convert(NULL, 0, 1, NULL, NULL), SIZE_MAX);
    TapeGuard bad;
    ASSERT_EQ(bad.parse("[5]"), YEPTRIS_OK);
    EXPECT_EQ(yeptris_tape_convert(&bad.t, 2, 1, NULL, NULL), SIZE_MAX); // from > to
    EXPECT_EQ(yeptris_tape_convert(&bad.t, 0, bad.t.count + 1, NULL, NULL), SIZE_MAX);
}

TEST(JsonTape, EscapedStringsKeepTheRawSpan) {
    TapeGuard tp;
    ASSERT_EQ(tp.parse("[\"a\\\"b\\\\c\\n\"]"), YEPTRIS_OK);
    EXPECT_EQ(tp.t.kinds[2], YEP_T_STR);
    EXPECT_EQ(tp.t.lens[2], 9u); // a\"b\\c\n — escapes untouched
}

TEST(JsonTape, EmptyContainersAndWhitespace) {
    TapeGuard tp;
    ASSERT_EQ(tp.parse("  {  }  \n"), YEPTRIS_OK);
    ASSERT_EQ(tp.t.count, 3u); // DOC OPEN CLOSE
    EXPECT_EQ(tp.t.offs[1], 2u);
    EXPECT_EQ(tp.t.offs[2], 1u);
}

TEST(JsonTape, StrictRejectionsAreParseErrors) {
    const char* rejects[] = {
        "",
        " ",
        "{a: 1}",
        "{'a': 1}",
        "[1,]",
        "[1 2]",
        "[01]",
        "\"open",
        "[1] x",
        "{\"a\":1} trailing",
        "{\"a\":1}{",
        "[undefined]",
        "{\"a\" 1}",
        "[--1]",
        "[1.]",
        /* the pinned gap classes (tape-diff found both) */
        "{\"a\": \"a\" 123}",
        "{\"a\" \"b\"}",
        "[\"a\" \"b\"]",
        "[\"a\" 1]",
    };
    for (const char* s : rejects) {
        TapeGuard tp;
        EXPECT_EQ(tp.parse(s), YEPTRIS_ERROR_PARSE) << s;
        EXPECT_EQ(tp.t.count, 0u) << s; // freed to zero on error
        EXPECT_EQ(tp.t._block, nullptr) << s;
    }
}

TEST(JsonTape, RawControlByteInsideStringIsAReject) {
    TapeGuard tp;
    const char bad[] = {'"', '\x01', '"'};
    EXPECT_EQ(yeptris_parse_json_tape(bad, sizeof(bad), &tp.t), YEPTRIS_ERROR_PARSE);
}

TEST(JsonTape, IllFormedUtf8IsAnEncodingError) {
    TapeGuard tp;
    const char bad[] = {'"', (char)(unsigned char)0xFF, '"'}; // gate trips, grammar passes
    EXPECT_EQ(yeptris_parse_json_tape(bad, sizeof(bad), &tp.t), YEPTRIS_ERROR_ENCODING);
}

/* #1818: a byte >= 0x80 inside a string is CONTENT, never structure
 * (JSON's structural set is ASCII) — the fused walk validates it in
 * place instead of rejecting the whole document to the three-pass
 * strict sequence. The records are the strict sequence's (kind, content
 * offset, raw length); the offsets below are pinned by hand against the
 * byte layout of the document. */
TEST(JsonTape, NonAsciiContentStaysOnTheFusedWalk) {
    /* ["é", {"汉": "😀"}, "\n<raw é>"] — 31 bytes */
    const char* doc = "[\"\xc3\xa9\", {\"\xe6\xb1\x89\": \"\xf0\x9f\x98\x80\"}, \"\\n\xc3\xa9\"]";
    TapeGuard tp;
    ASSERT_EQ(tp.parse(doc), YEPTRIS_OK);
    ASSERT_EQ(tp.t.count, 9u);
    EXPECT_EQ(tp.t.kinds[2], YEP_T_STR); // "é": bytes 2-3
    EXPECT_EQ(tp.t.offs[2], 2u);
    EXPECT_EQ(tp.t.lens[2], 2u);
    EXPECT_EQ(tp.t.kinds[3], YEP_T_MAP_OPEN);
    EXPECT_EQ(tp.t.kinds[4], YEP_T_STR); // the key "汉": bytes 9-11
    EXPECT_EQ(tp.t.offs[4], 9u);
    EXPECT_EQ(tp.t.lens[4], 3u);
    EXPECT_EQ(tp.t.kinds[5], YEP_T_STR); // "😀": bytes 16-19
    EXPECT_EQ(tp.t.offs[5], 16u);
    EXPECT_EQ(tp.t.lens[5], 4u);
    EXPECT_EQ(tp.t.kinds[6], YEP_T_CLOSE);
    EXPECT_EQ(tp.t.offs[6], 3u);         // links the MAP_OPEN
    EXPECT_EQ(tp.t.kinds[7], YEP_T_STR); // "\n" + raw é: bytes 25-28, raw span kept
    EXPECT_EQ(tp.t.offs[7], 25u);
    EXPECT_EQ(tp.t.lens[7], 4u);
    EXPECT_EQ(tp.t.kinds[8], YEP_T_CLOSE);
    EXPECT_EQ(tp.t.offs[8], 1u); // links the SEQ_OPEN

    /* the long-string arm (quote_scan + the content sweep) and the
     * kernel arm (an escape inside the first SWAR word) carry the
     * same validation: 40 raw é (80 bytes) / an escape then raw é */
    std::string longdoc = "[\"";
    for (int i = 0; i < 40; i++) {
        longdoc += "\xc3\xa9";
    }
    longdoc += "\"]";
    TapeGuard lg;
    ASSERT_EQ(lg.parse(longdoc.c_str()), YEPTRIS_OK);
    ASSERT_EQ(lg.t.count, 4u);
    EXPECT_EQ(lg.t.offs[2], 2u);
    EXPECT_EQ(lg.t.lens[2], 80u);

    const char* esc = "[\"\\n\xc3\xa9\", \"a\\u00e9\xc3\xa9\", \"\xc3\xa9\\\\\"]";
    TapeGuard eg;
    ASSERT_EQ(eg.parse(esc), YEPTRIS_OK);
    ASSERT_EQ(eg.t.count, 6u);   // DOC, SEQ_OPEN, 3 STR, CLOSE
    EXPECT_EQ(eg.t.offs[2], 2u); // "\n" + é: 4 raw bytes
    EXPECT_EQ(eg.t.lens[2], 4u);
    EXPECT_EQ(eg.t.offs[3], 10u); // "aé" + é: 9 raw bytes
    EXPECT_EQ(eg.t.lens[3], 9u);
    EXPECT_EQ(eg.t.offs[4], 23u); // é + "\\": 4 raw bytes
    EXPECT_EQ(eg.t.lens[4], 4u);
}

/* The walk never reports: ill-formed content REJECTS to the strict
 * sequence, which owns the pinned verdict — ENCODING at the validator's
 * byte, exactly where the three-pass route reported it before #1818. */
TEST(JsonTape, IllFormedUtf8InsideStringsKeepsTheEncodingVerdict) {
    struct {
        std::string doc;
        YeptrisStatus st;
        size_t byte; // the ENCODING verdict's byte (unused when st is OK)
    } ill[] = {
        {"[\"\xff\"]", YEPTRIS_ERROR_ENCODING, 2},               // never a lead byte
        {"[\"\xc3\"]", YEPTRIS_ERROR_ENCODING, 3},               // truncated after the lead
        {"[\"\xe6\xb1\"]", YEPTRIS_ERROR_ENCODING, 4},           // truncated 3-byte sequence
        {"[\"\xc0\x80\"]", YEPTRIS_ERROR_ENCODING, 2},           // overlong
        {"[\"\xed\xa0\x80\"]", YEPTRIS_ERROR_ENCODING, 3},       // UTF-16 surrogate
        {"[\"\xf4\x90\x80\x80\"]", YEPTRIS_ERROR_ENCODING, 3},   // above U+10FFFF
        {"[\"\xc3\xa9\", \"\xff\"]", YEPTRIS_ERROR_ENCODING, 8}, // a later string
        {"{\"k\": \"\xff\"}", YEPTRIS_ERROR_ENCODING, 7},        // behind a value
        {"[\"" + std::string(40, 'a') + "\xff\"]", YEPTRIS_ERROR_ENCODING,
         42},                                         // the quote_scan arm
        {"[\"\\n\xff\"]", YEPTRIS_ERROR_ENCODING, 4}, // the kernel (escaped) arm
        /* the same two arms with WELL-FORMED content: accepted, raw span kept */
        {"[\"" + std::string(40, 'a') + "\xc3\xa9\"]", YEPTRIS_OK, 0},
        {"[\"\\n\xc3\xa9\"]", YEPTRIS_OK, 0},
    };
    for (const auto& c : ill) {
        TapeGuard tp;
        ASSERT_EQ(yeptris_parse_json_tape(c.doc.data(), c.doc.size(), &tp.t), c.st) << c.doc;
        if (c.st != YEPTRIS_OK) {
            uint32_t line = 0, col = 0;
            const char* msg = yeptris_last_error(&line, &col);
            ASSERT_NE(msg, nullptr);
            EXPECT_STREQ(msg, ("ill-formed UTF-8 at byte " + std::to_string(c.byte)).c_str())
                << c.doc;
            EXPECT_EQ(tp.t.count, 0u) << c.doc;
            EXPECT_EQ(tp.t._block, nullptr) << c.doc;
        } else {
            EXPECT_EQ(tp.t.count, 4u) << c.doc;
            EXPECT_EQ(tp.t.offs[2], 2u) << c.doc;
            EXPECT_EQ(tp.t.lens[2], c.doc.size() - 4u) << c.doc; // minus [ " " ]
        }
    }
    /* grammar keeps precedence over the encoding error (the strict
     * sequence validates grammar first): the ill-formed byte is not
     * reported when the document is not JSON anyway */
    TapeGuard tp;
    EXPECT_EQ(tp.parse("[\"\xff\", ]"), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(tp.parse("[\"\xff\""), YEPTRIS_ERROR_PARSE);
    /* a high byte OUTSIDE a string starts no token: a grammar reject
     * at that byte, as before */
    TapeGuard op;
    EXPECT_EQ(op.parse("[\xc3\xa9]"), YEPTRIS_ERROR_PARSE);
    uint32_t line = 0, col = 0;
    EXPECT_STREQ(yeptris_last_error(&line, &col), "not strict JSON at byte 1");
    /* tabs still take the strict sequence (the route's own law) */
    TapeGuard tg;
    EXPECT_EQ(tg.parse("[\t\"\xc3\xa9\"]"), YEPTRIS_OK);
    ASSERT_EQ(tg.t.count, 4u);
    EXPECT_EQ(tg.t.offs[2], 3u);
    EXPECT_EQ(tg.t.lens[2], 2u);
}

TEST(JsonTape, DepthCapMatchesTheWalkers) {
    std::string deep(300, '[');
    deep.append(300, ']');
    TapeGuard tp;
    EXPECT_EQ(tp.parse(deep.c_str()), YEPTRIS_ERROR_PARSE);

    std::string at_cap(255, '[');
    at_cap.append(255, ']');
    TapeGuard ok;
    ASSERT_EQ(ok.parse(at_cap.c_str()), YEPTRIS_OK);
    EXPECT_EQ(ok.t.count, 1u + 2u * 255u); // DOC + open/close pairs
    EXPECT_EQ(ok.t.offs[1], ok.t.count - 1u);
}

TEST(JsonTape, ErrorParityWithParseJson) {
    const char* inputs[] = {
        "[1, 2.5, \"x\", true, null]",
        "{\"a\": {\"b\": [1, 2]}}",
        "42",
        "\"s\"",
        "true",
        "{a: 1}",
        "[1,]",
        "[1] tail",
        "",
        "   ",
        "[\"\\u00e9\\u65e5\"]",
        "{\"k\": [0, -0, 1e-3, 1E+2, 3.14159]}",
        /* tabs are legal RFC 8259 ws — every route accepts them, both
         * engines must agree (the regression: the walkers' delimiter
         * sets and the number scanners omitted the tab) */
        "[\t1,\t2\t]",
        "{\"a\"\t:\t1\t}",
    };
    for (const char* s : inputs) {
        YeptrisStatus dom_st = YEPTRIS_OK;
        yeptris_document_free(yeptris_parse_json(s, strlen(s), &dom_st));
        TapeGuard tp;
        EXPECT_EQ(tp.parse(s), dom_st) << s;
    }
}

TEST(JsonTape, ArgContractAndFreeReuse) {
    yeptris_json_tape t;
    memset(&t, 0, sizeof(t));
    EXPECT_EQ(yeptris_parse_json_tape("[1]", 3, NULL), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_parse_json_tape(NULL, 3, &t), YEPTRIS_ERROR_ARG);

    yeptris_tape_free(NULL); // no-op
    ASSERT_EQ(yeptris_parse_json_tape("[1]", 3, &t), YEPTRIS_OK);
    EXPECT_EQ(t.count, 4u);
    yeptris_tape_free(&t);
    EXPECT_EQ(t.count, 0u);
    EXPECT_EQ(t._block, nullptr);
    yeptris_tape_free(&t); // double free is a no-op (zeroed)

    EXPECT_EQ(yeptris_parse_json_tape("[2]", 3, &t), YEPTRIS_OK); // reuse
    int64_t iv[4] = {};
    ASSERT_EQ(yeptris_tape_convert(&t, 0, t.count, iv, NULL), 1u);
    EXPECT_EQ(iv[2], 2);
    yeptris_tape_free(&t);
}

} // namespace

/* ---- the lenient route (simdjson's deferred contract) ---------------- */

namespace {

// structural equality modulo NUM vs INT/FLOAT on identical spans
bool tapes_equiv(const yeptris_json_tape& a, const yeptris_json_tape& b) {
    /* item 07: the lenient tape's columns are lazy — materialize both
     * sides before comparing (the strict route's are primary) */
    yeptris_tape_columns(const_cast<yeptris_json_tape*>(&a));
    yeptris_tape_columns(const_cast<yeptris_json_tape*>(&b));
    if (a.count != b.count) {
        return false;
    }
    for (size_t i = 0; i < a.count; i++) {
        uint8_t ka = a.kinds[i], kb = b.kinds[i];
        if (ka != kb && !((ka == YEP_T_INT || ka == YEP_T_FLOAT) && kb == YEP_T_NUM)) {
            return false;
        }
        if (a.offs[i] != b.offs[i] || a.lens[i] != b.lens[i]) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST(JsonTapeLenient, MatchesStrictOnValidDocuments) {
    const char* docs[] = {
        "[1, \"a\", true, null, 2.5]",
        "{\"id\": 7, \"name\": \"alpha\", \"vals\": [1, 2, 3], \"ok\": true}",
        "{\"a\": [1, {\"b\": null}]}",
        "[[[[1, 2]]], [[3, 4]]]",
        "[0, -0, 1e-3, 1E+2, 3.14159, -2.5e10]",
        "[]",
        "{}",
        "42",
        "\"hi\"",
        "-3.5",
    };
    for (const char* d : docs) {
        TapeGuard s, l;
        ASSERT_EQ(s.parse(d), YEPTRIS_OK) << d;
        yeptris_json_tape& lt = l.t;
        ASSERT_EQ(yeptris_parse_json_tape_lenient(d, strlen(d), &lt), YEPTRIS_OK) << d;
        EXPECT_TRUE(tapes_equiv(s.t, lt)) << d;
    }
}

TEST(JsonTapeLenient, NumberGrammarDefersToConvert) {
    TapeGuard l;
    yeptris_json_tape& lt = l.t;
    /* "1.2.3" is charset-clean but grammar-invalid: the run records
     * whole and convert rejects it at drain */
    EXPECT_EQ(yeptris_parse_json_tape_lenient("[1.2.3]", 7, &lt), YEPTRIS_OK);
    yeptris_tape_columns(&lt);
    ASSERT_EQ(lt.count, 4u); /* DOC OPEN NUM CLOSE */
    EXPECT_EQ(lt.kinds[2], YEP_T_NUM);
    EXPECT_EQ(lt.offs[2], 1u);
    EXPECT_EQ(lt.lens[2], 5u); /* "1.2.3" */
    int64_t iv[8];
    EXPECT_EQ(yeptris_tape_convert(&lt, 0, lt.count, iv, NULL), SIZE_MAX);

    /* the valid arm still converts */
    TapeGuard ok;
    yeptris_json_tape& ot = ok.t;
    ASSERT_EQ(yeptris_parse_json_tape_lenient("[42, 2.5]", 9, &ot), YEPTRIS_OK);
    yeptris_tape_columns(&ot);
    int64_t iv2[8];
    double dv2[8];
    EXPECT_EQ(yeptris_tape_convert(&ot, 0, ot.count, iv2, dv2), 2u);
    EXPECT_EQ(iv2[2], 42);
    EXPECT_DOUBLE_EQ(dv2[3], 2.5);
}

TEST(JsonTapeLenient, StructuralErrorsStayParseErrors) {
    const char* bad[] = {
        "[1, 2",    "[1 2]",     "{\"a\": 1,}", "[1,]", "{\"a\" 1}", "[\"a\",]",  "tru",
        "[1] tail", "{\"k\": }", "[,]",         "[",    "{",         "[12ab, 1]", /* charset-invalid
                                                                                     run: the
                                                                                     bare-scalar
                                                                                     reject */
    };
    for (const char* b : bad) {
        yeptris_json_tape t;
        EXPECT_EQ(yeptris_parse_json_tape_lenient(b, strlen(b), &t), YEPTRIS_ERROR_PARSE) << b;
        yeptris_tape_free(&t);
        yeptris_tape_columns(&t);
    }
}

TEST(JsonTape, TabWhitespaceIsLegalOnEveryRoute) {
    /* the regression suite (lutaml-jsonschema, tab-indented schemas):
     * a tab is RFC 8259 whitespace in every position — after open,
     * before values, after numbers and literals, around the colon,
     * at the tail — and the DOM and tape routes agree on all of it */
    const char* docs[] = {
        "[\t1]",
        "[1,\t2]",
        "[1\t,2]",
        "[1\t]",
        "{\"a\":\t1}",
        "{\"a\"\t:1}",
        "{\"a\"\t:\t1\t}",
        "[true\t]",
        "[1,\ttrue,\tnull]",
        "true\t",
        "{\n\t\"a\"\t:\t1\n}",
    };
    for (const char* s : docs) {
        TapeGuard tp;
        ASSERT_EQ(tp.parse(s), YEPTRIS_OK) << s;
        YeptrisStatus dom_st = YEPTRIS_OK;
        yeptris_document_free(yeptris_parse_json(s, strlen(s), &dom_st));
        EXPECT_EQ(dom_st, YEPTRIS_OK) << s;
    }
    /* whitespace is not a separator: these stay rejects, tab or space */
    const char* rejects[] = {"[1\t2]", "{\"a\"\t1}", "[1 2]", "{\"a\" 1}", "1\t2"};
    for (const char* s : rejects) {
        TapeGuard tp;
        EXPECT_EQ(tp.parse(s), YEPTRIS_ERROR_PARSE) << s;
        YeptrisStatus dom_st = YEPTRIS_OK;
        yeptris_document_free(yeptris_parse_json(s, strlen(s), &dom_st));
        EXPECT_EQ(dom_st, YEPTRIS_ERROR_PARSE) << s;
    }
}

TEST(JsonTape, TabWhitespaceEverywhere) {
    /* yeptris-ruby#229: RFC 8259 ws is space/TAB/LF/CR at every
     * boundary. The number-scan's delimiter sets rejected a tab
     * AFTER a number ("[\t1\t,\t2]" failed at the 1), which is the
     * whole cause of lutaml-jsonschema's 36 failures. */
    const char* ok[] = {
        "[\t1\t,\t2\t]", "{\"a\"\t:\t1\t}", "{\"a\":\t1}", "[\t{\"k\"\t:\t[\t1\t]\t}\t]",
        "[1\t,\t2]",     "\t[1]\t",         "[0\t]",       "[1e3\t]",
    };
    for (const char* s : ok) {
        SCOPED_TRACE(s);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(s, strlen(s), &st);
        EXPECT_NE(d, nullptr) << s;
        EXPECT_EQ(st, YEPTRIS_OK) << s;
        yeptris_document_free(d);
        /* the YAML entry agrees on the same bytes */
        YeptrisStatus ys = YEPTRIS_OK;
        YeptrisDocument y = yeptris_parse(s, strlen(s), &ys);
        EXPECT_NE(y, nullptr) << s;
        yeptris_document_free(y);
    }
    /* "1x" stays YAML-not-JSON */
    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_parse_json("[1x]", 4, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
}

TEST(JsonTapeLenient, TabWhitespaceIsLegal) {
    /* RFC 8259 ws includes tabs — strict and lenient both accept; the
     * lenient entry pins it independently of the strict-route routing */
    TapeGuard l;
    yeptris_json_tape& lt = l.t;
    ASSERT_EQ(yeptris_parse_json_tape_lenient("[\t1\t]", 5, &lt), YEPTRIS_OK);
    yeptris_tape_columns(&lt);
    ASSERT_EQ(lt.count, 4u);
    EXPECT_EQ(lt.kinds[2], YEP_T_NUM);
    EXPECT_EQ(lt.offs[2], 2u);
    EXPECT_EQ(lt.lens[2], 1u);
}

TEST(JsonTapeLenient, ScalarRootDefersLikeTheWalk) {
    TapeGuard l;
    yeptris_json_tape& lt = l.t;
    ASSERT_EQ(yeptris_parse_json_tape_lenient("12x", 3, &lt), YEPTRIS_OK);
    yeptris_tape_columns(&lt);
    EXPECT_EQ(lt.count, 2u);
    EXPECT_EQ(lt.kinds[1], YEP_T_NUM);
    int64_t iv[4];
    EXPECT_EQ(yeptris_tape_convert(&lt, 0, lt.count, iv, NULL), SIZE_MAX);
}

TEST(JsonTapeLenient, NonAsciiFallsBackToTheStrictRoute) {
    /* the encoding gate keeps strings' parse-time UTF-8 contract */
    const char* doc = "[\"\xc3\xa9\"]"; /* é */
    TapeGuard s, l;
    ASSERT_EQ(s.parse(doc), YEPTRIS_OK);
    yeptris_json_tape& lt = l.t;
    ASSERT_EQ(yeptris_parse_json_tape_lenient(doc, strlen(doc), &lt), YEPTRIS_OK);
    yeptris_tape_columns(&lt);
    EXPECT_TRUE(tapes_equiv(s.t, lt));

    const char* bad = "[\"\xff\"]"; /* ill-formed UTF-8 */
    yeptris_json_tape t;
    EXPECT_EQ(yeptris_parse_json_tape_lenient(bad, strlen(bad), &t), YEPTRIS_ERROR_ENCODING);
    yeptris_tape_columns(&t);
    yeptris_tape_free(&t);
}

/* #342 slice 1: the tape→DOM materializer — the built tree must be
 * structurally identical to the direct fused parse (kinds, styles,
 * tag ids, and VALUE BYTES, both borrowed and unescaped). */
#include "doc.h"
#include "dom/dom.h"

namespace {

const char* sv_bytes(const yep_dom* d, yep_sview sv, uint32_t* len) {
    *len = sv.len;
    if (sv.len == 0) {
        return "";
    }
    return (sv.off & YEP_SV_INPUT ? d->str : d->input_base) + (sv.off & YEP_SV_OFF);
}

::testing::AssertionResult doms_equal(const yep_dom* a, const yep_dom* b) {
    if (a->ncount != b->ncount) {
        return ::testing::AssertionFailure() << "ncount " << a->ncount << " vs " << b->ncount;
    }
    if (a->dcount != b->dcount) {
        return ::testing::AssertionFailure() << "dcount " << a->dcount << " vs " << b->dcount;
    }
    for (uint32_t i = 0; i < a->dcount; i++) {
        if (a->docs[i] != b->docs[i]) {
            return ::testing::AssertionFailure() << "doc[" << i << "]";
        }
    }
    for (uint32_t i = 0; i < a->ncount; i++) {
        const yep_dnode* x = &a->nodes[i];
        const yep_dnode* y = &b->nodes[i];
        if (x->kind != y->kind || x->style != y->style || x->tag_id != y->tag_id ||
            x->first_child != y->first_child || x->next_sibling != y->next_sibling ||
            x->count != y->count) {
            return ::testing::AssertionFailure() << "node[" << i << "] shape";
        }
        uint32_t la = 0, lb = 0;
        const char* pa = sv_bytes(a, x->value, &la);
        const char* pb = sv_bytes(b, y->value, &lb);
        if (la != lb || memcmp(pa, pb, la) != 0) {
            return ::testing::AssertionFailure()
                   << "node[" << i << "] value '" << std::string(pa, la).substr(0, 40) << "' vs '"
                   << std::string(pb, lb).substr(0, 40) << "'";
        }
    }
    return ::testing::AssertionSuccess();
}

} // namespace

TEST(TapeDom, MaterializedTreeMatchesDirectParse) {
    const char* docs[] = {
        "{\"users\":[{\"id\":1,\"name\":\"user 1\",\"active\":true,\"score\":1.5,"
        "\"tags\":[\"a\",\"b\"],\"profile\":{\"age\":21,\"theme\":\"dark\"}},"
        "{\"id\":2,\"name\":null,\"esc\":\"a\\\"q\\\\b\\ne\",\"n\":-0.25}]}",
        "[1, 2.5, -3, true, false, null, \"plain\", \"esc \\u00e9\\n x\"]",
        "42",
        "\"just a string\"",
        "null",
        "{}",
        "[]",
        "{\"k\":\"\\\"\\\\\\\\\\u00e9\\n\"}",
    };
    for (const char* doc : docs) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument direct = yeptris_parse_json(doc, strlen(doc), &st);
        ASSERT_NE(direct, nullptr) << doc;
        yeptris_json_tape t;
        ASSERT_EQ(yeptris_parse_json_tape(doc, strlen(doc), &t), YEPTRIS_OK) << doc;
        yeptris_tape_columns(&t);

        yep_dom* built = yep_dom_create(yep_system_allocator());
        ASSERT_NE(built, nullptr);
        ASSERT_EQ(dom_from_tape(built, &t), 0) << doc;

        const yep_dom* ref = yep_doc_dom((yeptris_document*)direct);
        EXPECT_TRUE(doms_equal(ref, built)) << doc;

        yep_dom_destroy(built);
        yeptris_tape_free(&t);
        yeptris_document_free(direct);
    }
}

TEST(TapeDom, LenientTapesOfStrictLegalDocsMatchDirect) {
    /* the lenient route records numbers as UNVALIDATED spans
     * (YEP_T_NUM) — materialization is the classification authority
     * (the deferred contract); for strict-legal docs the built tree
     * still matches the direct parse exactly */
    const char* docs[] = {
        "[1, 2.5, -3, 0.25]",
        "{\"n\": 42, \"f\": -0.5, \"s\": \"x\", \"ok\": true}",
        "1e3",
    };
    for (const char* doc : docs) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument direct = yeptris_parse_json(doc, strlen(doc), &st);
        ASSERT_NE(direct, nullptr) << doc;
        yeptris_json_tape t;
        ASSERT_EQ(yeptris_parse_json_tape_lenient(doc, strlen(doc), &t), YEPTRIS_OK) << doc;

        yep_dom* built = yep_dom_create(yep_system_allocator());
        ASSERT_NE(built, nullptr);
        ASSERT_EQ(dom_from_tape(built, &t), 0) << doc;
        EXPECT_TRUE(doms_equal(yep_doc_dom((yeptris_document*)direct), built)) << doc;

        yep_dom_destroy(built);
        yeptris_tape_free(&t);
        yeptris_document_free(direct);
    }
}

TEST(TapeDom, RejectsLenientTapes) {
    const char* doc = "[1.2.3]"; /* lenient-legal, strict-illegal */
    yeptris_json_tape lt;
    ASSERT_EQ(yeptris_parse_json_tape_lenient(doc, strlen(doc), &lt), YEPTRIS_OK);
    yep_dom* d = yep_dom_create(yep_system_allocator());
    ASSERT_EQ(dom_from_tape(d, &lt), -1); /* YEP_T_NUM: strict only */
    yep_dom_destroy(d);
    yeptris_tape_free(&lt);
}

// ---- #342 slice 2: parse_json carries the tape (the lazy route) ----
// Gate-clean container roots ride the fused lenient walk + the inline
// NUM sweep, and the tree materializes on first access.

TEST(LazyDom, ParseOnlyCarriesTheTape) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json("{\"a\": [1, 2.5, \"x\"], \"b\": null}",
                                           strlen("{\"a\": [1, 2.5, \"x\"], \"b\": null}"), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(d, nullptr);
    yeptris_document* doc = (yeptris_document*)d;
    EXPECT_EQ(doc->dom, nullptr);       /* no tree built at parse */
    EXPECT_NE(doc->lazy_tape, nullptr); /* the tape is the cargo */
    yeptris_document_free(d);           /* freed without materializing */
}

TEST(LazyDom, FirstTreeAccessMaterializes) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json("{\"a\": [1, 2.5], \"b\": \"s\"}",
                                           strlen("{\"a\": [1, 2.5], \"b\": \"s\"}"), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(d, nullptr);
    yeptris_document* doc = (yeptris_document*)d;
    ASSERT_EQ(yeptris_document_count(d), 1u);
    EXPECT_NE(doc->dom, nullptr); /* count touched the tree */
    EXPECT_EQ(doc->lazy_tape, nullptr);

    YeptrisNode root = yeptris_document_root(d, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(yeptris_node_map_count(root), 2u);
    YeptrisNode a = yeptris_node_map_get(root, "a", 1);
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(yeptris_node_kind(a), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(a), 2u);
    YeptrisNode one = yeptris_node_seq_at(a, 0);
    ASSERT_NE(one, nullptr);
    size_t vlen = 0;
    /* node_value is a (ptr,len) slice into the input — never
     * NUL-terminated; compare with the length */
    const char* vp = yeptris_node_value(one, &vlen);
    EXPECT_EQ(std::string(vp, vlen), "1");
    EXPECT_EQ(vlen, 1u);
    yeptris_document_free(d);
}

TEST(LazyDom, SerializeMaterializesAndMatches) {
    const char* in = "{\"users\":[{\"id\":1,\"name\":\"u1\"},{\"id\":2,\"name\":\"u2\"}]}";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json(in, strlen(in), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    size_t len = 0;
    char* out = yeptris_serialize_json_ex(d, &len, 1); /* compact leg */
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(std::string(out, len), std::string(in) + "\n"); /* + stream end */
    yeptris_free(out);
    yeptris_document_free(d);
}

TEST(LazyDom, MalformedNumbersRejectAtParse) {
    /* the deferred-grammar debt: the lenient walk records these runs
     * as NUM spans (its delimiter scan allows them), so the sweep —
     * not the walk — owns the strict reject */
    const char* bad[] = {
        "{\"a\": 12e}", "[1.2.3]", "[0x10]", "{\"k\": -}", "[1e+]",
    };
    for (const char* s : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(s, strlen(s), &st);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << s;
        EXPECT_EQ(d, nullptr) << s;
        yeptris_document_free(d);
    }
}

TEST(LazyDom, ScalarRootsStayEager) {
    /* scalar roots miss the opener check and take the validating
     * sequence — the dom is built at parse (the tape route's scalar
     * leg is its own shape, not this one) */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json("42", 2, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(d, nullptr);
    EXPECT_NE(((yeptris_document*)d)->dom, nullptr);
    EXPECT_EQ(((yeptris_document*)d)->lazy_tape, nullptr);
    yeptris_document_free(d);
}

/* #342: the digits_only flag in the strict number arms must clear only
 * on a CONSUMED byte — the run's terminator (',', '}', ']') used to
 * corrupt it, routing every comma-followed integer into the full
 * validator. Pins accepts AND rejects across the delimiter set. */
TEST(JsonTape, IntegerDelimitersKeepTheCheapSettle) {
    struct Case {
        const char* doc;
        bool ok;
    };
    const Case cases[] = {
        {"{\"a\": 123}", true}, {"{\"a\": 123, \"b\": 456}", true},
        {"[1, 2, 3, 4]", true}, {"{\"a\": -42}", true},
        {"[123]", true},        {"{\"a\": 0}", true},
        {"{\"a\": 01}", false}, {"{\"a\": -01}", false},
        {"[1-2]", false},       {"{\"a\": 1.2.3}", false},
        {"[+1]", false},        {"{\"a\": .5}", false},
        {"[1e3.5]", false},     {"{\"a\": 0x10}", false},
        {"[1., 2]", false},     {"[1e, 2]", false},
    };
    for (const Case& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(c.doc, strlen(c.doc), &st);
        if (c.ok) {
            ASSERT_NE(d, nullptr) << c.doc;
        } else {
            ASSERT_EQ(d, nullptr) << c.doc;
            ASSERT_EQ(st, YEPTRIS_ERROR_PARSE) << c.doc;
        }
        yeptris_document_free(d);
    }
}

/* #342: the SWAR digit run — every digit width around and across the
 * 8-byte word boundaries, sign interaction, terminator bytes at each
 * width, leading zeros past word width, and non-ASCII stopping the scan
 * into the byte classifier's reject. The compact member-cycle fast
 * paths (value ',' key with no whitespace) ride the same corpus. */
TEST(JsonTape, DigitRunSurvivesEveryWidth) {
    std::string doc;
    auto parse_ok = [](const std::string& s, bool want) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument d = yeptris_parse_json(s.data(), s.size(), &st);
        if (want) {
            ASSERT_NE(d, nullptr) << s;
        } else {
            ASSERT_EQ(d, nullptr) << s;
            ASSERT_EQ(st, YEPTRIS_ERROR_PARSE) << s;
        }
        yeptris_document_free(d);
    };
    for (int w = 1; w <= 24; w++) {
        /* w digits, value "," key after — the SWAR word boundary at 8
         * and 16 must not eat the comma */
        doc = "{\"a\": " + std::string(w, '7') + ", \"b\": 1}";
        parse_ok(doc, true);
        /* leading zero past word width still rejects */
        doc = "{\"a\": " + std::string(w, '0') + "}";
        parse_ok(doc, w == 1);
        /* signed */
        doc = "[" + std::string(w, '9') + "]";
        parse_ok(doc, true);
        doc = "[-" + std::string(w, '9') + "]";
        parse_ok(doc, true);
    }
    /* a full 8-digit word exactly at the buffer's tail */
    parse_ok("[12345678]", true);
    parse_ok("[-12345678]", true);
    /* non-ASCII stops the run into the classifier: reject, never absorb */
    std::string hi = "[1\xC3\xA9]";
    parse_ok(hi, false);
    /* float + exponent forms across the boundary ride the validator */
    parse_ok("{\"a\": 12345678.90123456, \"b\": 1e12345678}", true);
    parse_ok("[1.2e+345678901]", true);
    parse_ok("[1.2e34567890]", true);
}

/* issue #1819: the record's 24-bit len field. A span at or past 16 MiB
 * used to pack as `len << 8` anyway — the high bits spilled into off and
 * every reader saw len & 0xFFFFFF: a 16 MiB string serialized as "", a
 * 16 MiB + 5 one as 5 characters, a 16 MiB map KEY slipped past the
 * >1024 simple-key law as "" — all with status OK. The record walk now
 * REFUSES such a span and each caller's fallback carries the 32-bit
 * span: parse_json's eager DOM build, the lenient face's hand-off to the
 * strict face's columns walk. Pinned at the boundary — 16 MiB - 1 (the
 * last span a record carries), 16 MiB (the first it refuses), 16 MiB + 5
 * (the masked-length shape). Inputs are built in memory and every parse
 * is freed before its assertion (the no-parse-in-EXPECT law). */
#include "tape_in.h"

namespace {

/* the single STR record's (off, len) as a columns consumer sees them */
static bool tape_str_span(const yeptris_json_tape* t, uint32_t* off, uint32_t* len) {
    *off = 0;
    *len = 0;
    int found = 0;
    for (uint32_t i = 0; i < t->count; i++) {
        if (t->kinds[i] == YEP_T_STR) {
            *off = t->offs[i];
            *len = t->lens[i];
            found++;
        }
    }
    return found == 1;
}

} // namespace

TEST(JsonTape, SixteenMiBSpanNeverMasks) {
    const size_t MiB = 1u << 20;
    const size_t sizes[] = {16 * MiB - 1, 16 * MiB, 16 * MiB + 5};
    for (size_t sz : sizes) {
        SCOPED_TRACE(sz);
        std::string in;
        in.reserve(sz + 4);
        in += "[\"";
        in.append(sz, 'a');
        in += "\"]";

        /* the record walk itself: the last span that fits is packed whole;
         * the first that does not is refused with the cause reported —
         * never a record carrying a masked length */
        YeptrisStatus wrc = YEPTRIS_ERROR_INTERNAL;
        int overflow = -1;
        uint32_t packed_len = 0xFFFFFFFFu;
        {
            yeptris_json_tape t{};
            wrc =
                yep_tape_walk_lenient_fused(in.data(), in.size(), 0, &t, 1, 1, 0, &overflow,
                                            NULL, 0, NULL);
            if (wrc == YEPTRIS_OK) {
                packed_len = (uint32_t)((t.recs[2] >> 8) & 0xFFFFFFu); /* DOC, OPEN, STR */
            }
            yeptris_tape_free(&t);
        }
        if (sz < 16 * MiB) {
            EXPECT_EQ(wrc, YEPTRIS_OK);
            EXPECT_EQ(overflow, 0);
            EXPECT_EQ(packed_len, (uint32_t)sz);
        } else {
            EXPECT_EQ(wrc, YEPTRIS_ERROR_PARSE);
            EXPECT_EQ(overflow, 1);
        }

        /* both public faces carry the TRUE 32-bit span (the lenient face
         * hands off to the strict face's columns walk) */
        for (int lenient = 0; lenient <= 1; lenient++) {
            SCOPED_TRACE(lenient ? "lenient" : "strict");
            YeptrisStatus rc = YEPTRIS_ERROR_INTERNAL;
            uint32_t off = 0, len = 0;
            int found = 0;
            {
                yeptris_json_tape t{};
                rc = lenient ? yeptris_parse_json_tape_lenient(in.data(), in.size(), &t)
                             : yeptris_parse_json_tape(in.data(), in.size(), &t);
                if (rc == YEPTRIS_OK) {
                    yeptris_tape_columns(&t);
                    found = tape_str_span(&t, &off, &len) ? 1 : 0;
                }
                yeptris_tape_free(&t);
            }
            ASSERT_EQ(rc, YEPTRIS_OK);
            EXPECT_EQ(found, 1);
            EXPECT_EQ(off, 2u);
            EXPECT_EQ(len, (uint32_t)sz);
        }

        /* the DOM route: byte-identical through serialize (the eager build
         * the clean-walk refusal falls to) */
        YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
        YeptrisDocument d = yeptris_parse_json(in.data(), in.size(), &st);
        size_t n = 0;
        char* out = d ? yeptris_serialize_json_ex(d, &n, 1) : nullptr;
        int same = out != nullptr && memcmp(out, in.data(), in.size()) == 0 &&
                   (n == in.size() || (n == in.size() + 1 && out[in.size()] == '\n'));
        free(out);
        yeptris_document_free(d);
        ASSERT_EQ(st, YEPTRIS_OK);
        EXPECT_TRUE(same) << "serialized " << n << " bytes";
    }
}

TEST(JsonTape, SixteenMiBNumberNeverMasks) {
    /* a 16 MiB digit run is a valid integer's grammar — the number arms
     * pack spans too, and masked the same way */
    const size_t sz = 16u << 20;
    std::string in;
    in.reserve(sz + 2);
    in += '[';
    in.append(sz, '7');
    in += ']';
    YeptrisStatus rc = YEPTRIS_ERROR_INTERNAL;
    uint32_t len = 0;
    uint8_t kind = 0;
    {
        yeptris_json_tape t{};
        rc = yeptris_parse_json_tape_lenient(in.data(), in.size(), &t);
        if (rc == YEPTRIS_OK) {
            yeptris_tape_columns(&t);
            for (uint32_t i = 0; i < t.count; i++) {
                if (t.kinds[i] == YEP_T_INT || t.kinds[i] == YEP_T_FLOAT ||
                    t.kinds[i] == YEP_T_NUM) {
                    kind = t.kinds[i];
                    len = t.lens[i];
                }
            }
        }
        yeptris_tape_free(&t);
    }
    ASSERT_EQ(rc, YEPTRIS_OK);
    EXPECT_TRUE(kind == YEP_T_INT || kind == YEP_T_FLOAT) << (int)kind;
    EXPECT_EQ(len, (uint32_t)sz);

    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    YeptrisDocument d = yeptris_parse_json(in.data(), in.size(), &st);
    size_t n = 0;
    char* out = d ? yeptris_serialize_json_ex(d, &n, 1) : nullptr;
    int same = out != nullptr && memcmp(out, in.data(), in.size()) == 0 &&
               (n == in.size() || (n == in.size() + 1 && out[in.size()] == '\n'));
    free(out);
    yeptris_document_free(d);
    ASSERT_EQ(st, YEPTRIS_OK);
    EXPECT_TRUE(same) << "serialized " << n << " bytes";
}

TEST(JsonTape, SixteenMiBKeyMeetsTheSimpleKeyLaw) {
    /* the masked length also HID a 16 MiB key from the >1024 simple-key
     * verdict ({"": 1}, status OK). The refusal hands the document to the
     * eager route, where the law answers exactly as it does for a 2000-byte
     * key; the tape API keeps accepting both (it carries the span) */
    const size_t MiB = 1u << 20;
    const size_t sizes[] = {(size_t)2000, 16 * MiB};
    for (size_t sz : sizes) {
        SCOPED_TRACE(sz);
        std::string in;
        in.reserve(sz + 8);
        in += "{\"";
        in.append(sz, 'k');
        in += "\": 1}";
        YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
        YeptrisDocument d = yeptris_parse_json(in.data(), in.size(), &st);
        uint32_t line = 0, col = 0;
        const char* msg = d == nullptr ? yeptris_last_error(&line, &col) : "";
        std::string why = msg;
        int got_doc = d != nullptr;
        yeptris_document_free(d);
        ASSERT_EQ(got_doc, 0);
        ASSERT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_NE(why.find("simple key"), std::string::npos) << why;

        /* the strict face carries the whole span (the tape API has no key
         * law); the lenient face answers the law on BOTH sizes — a 16 MiB
         * key used to slip past it as "" */
        YeptrisStatus src = YEPTRIS_ERROR_INTERNAL;
        uint32_t slen = 0;
        {
            yeptris_json_tape t{};
            src = yeptris_parse_json_tape(in.data(), in.size(), &t);
            if (src == YEPTRIS_OK) {
                yeptris_tape_columns(&t);
                uint32_t off = 0;
                if (!tape_str_span(&t, &off, &slen)) {
                    slen = 0;
                }
            }
            yeptris_tape_free(&t);
        }
        ASSERT_EQ(src, YEPTRIS_OK);
        EXPECT_EQ(slen, (uint32_t)sz);

        YeptrisStatus lrc = YEPTRIS_ERROR_INTERNAL;
        uint32_t lline = 0, lcol = 0;
        std::string lwhy;
        {
            yeptris_json_tape t{};
            lrc = yeptris_parse_json_tape_lenient(in.data(), in.size(), &t);
            if (lrc != YEPTRIS_OK) {
                lwhy = yeptris_last_error(&lline, &lcol);
            }
            yeptris_tape_free(&t);
        }
        EXPECT_EQ(lrc, YEPTRIS_ERROR_PARSE);
        EXPECT_NE(lwhy.find("simple key"), std::string::npos) << lwhy;
    }
}

/* ---- the columns contract (tape.h): 0 when the lazy carve succeeds ---- */

namespace {

/* One document through both faces: the strict face builds the columns
 * natively (recs == NULL), the lenient face builds the records and leaves
 * the columns lazy (_rec_primary). The column region is the tape's LAZY
 * auxiliary block — carved on first touch by the materialization, so
 * the call can allocate there — and a successful carve answers 0 on both
 * faces; the verdict is idempotent and NULL-safe. The nonzero arm
 * (allocation failure, the column pointers left NULL) is what
 * dom_from_tape, yeptris_tape_plan_walk and yeptris_tape_convert branch
 * on as MEMORY before any column read. */
void columns_materialize(const char* doc, int lenient) {
    yeptris_json_tape t{};
    YeptrisStatus rc = lenient ? yeptris_parse_json_tape_lenient(doc, strlen(doc), &t)
                               : yeptris_parse_json_tape(doc, strlen(doc), &t);
    ASSERT_EQ(rc, YEPTRIS_OK);
    if (lenient) {
        EXPECT_EQ(t._rec_primary, 1);
        EXPECT_NE(t.recs, nullptr);
        EXPECT_EQ(t._cols_ready, 0); /* lazy until the first touch */
    } else {
        EXPECT_EQ(t._rec_primary, 0);
        EXPECT_EQ(t.recs, nullptr); /* the strict face's columns route */
        EXPECT_NE(t.kinds, nullptr);
    }
    EXPECT_EQ(yeptris_tape_columns(&t), 0);
    EXPECT_EQ(t._cols_ready, 1);
    ASSERT_NE(t.kinds, nullptr);
    ASSERT_NE(t.offs, nullptr);
    ASSERT_NE(t.lens, nullptr);
    ASSERT_GE(t.count, 2u);
    /* the columns ARE the records: the root opener's link is its CLOSE */
    EXPECT_EQ(t.kinds[0], (uint8_t)YEP_T_DOC);
    EXPECT_TRUE(t.kinds[1] == YEP_T_SEQ_OPEN || t.kinds[1] == YEP_T_MAP_OPEN);
    size_t close = t.offs[1];
    ASSERT_LT(close, t.count);
    EXPECT_EQ(t.kinds[close], (uint8_t)YEP_T_CLOSE);
    EXPECT_EQ(t.offs[close], 1u);
    if (lenient) {
        yeptris_tape_rec r1 = t.recs[1];
        EXPECT_EQ((uint8_t)(r1 & 0xFFu), t.kinds[1]);
        EXPECT_EQ((uint32_t)(r1 >> 32), t.offs[1]);
    }
    /* idempotent: the second touch changes nothing and still answers 0 */
    std::string kinds((const char*)t.kinds, t.count);
    EXPECT_EQ(yeptris_tape_columns(&t), 0);
    EXPECT_EQ(memcmp(kinds.data(), t.kinds, t.count), 0);
    yeptris_tape_free(&t);
}

} // namespace

TEST(Tape, ColumnsMaterializeOnEveryRoute) {
    columns_materialize("[{\"id\":1,\"n\":\"x\"},{\"id\":2,\"n\":\"y\"}]", 0);
    columns_materialize("[{\"id\":1,\"n\":\"x\"},{\"id\":2,\"n\":\"y\"}]", 1);
    columns_materialize("{\"a\":[1,2,3],\"b\":{\"c\":true}}", 0);
    columns_materialize("{\"a\":[1,2,3],\"b\":{\"c\":true}}", 1);
    /* the scalar roots: one record past DOC on each face */
    {
        yeptris_json_tape t{};
        ASSERT_EQ(yeptris_parse_json_tape("42", 2, &t), YEPTRIS_OK);
        EXPECT_EQ(yeptris_tape_columns(&t), 0);
        EXPECT_EQ(t.kinds[1], (uint8_t)YEP_T_INT);
        yeptris_tape_free(&t);
    }
    {
        yeptris_json_tape t{};
        ASSERT_EQ(yeptris_parse_json_tape_lenient("42", 2, &t), YEPTRIS_OK);
        EXPECT_EQ(yeptris_tape_columns(&t), 0);
        EXPECT_EQ(t.kinds[1], (uint8_t)YEP_T_NUM);
        yeptris_tape_free(&t);
    }
    /* NULL is a no-op, never a failure */
    EXPECT_EQ(yeptris_tape_columns(nullptr), 0);
    /* the convert entry rides the same contract: a lenient tape converts
     * without an explicit materialization first */
    {
        yeptris_json_tape t{};
        const char* doc = "[1, 2.5, 3]";
        ASSERT_EQ(yeptris_parse_json_tape_lenient(doc, strlen(doc), &t), YEPTRIS_OK);
        int64_t iv[8] = {0};
        double dv[8] = {0};
        size_t n = yeptris_tape_convert(&t, 0, t.count, iv, dv);
        EXPECT_EQ(n, 3u);
        EXPECT_EQ(iv[2], 1);
        EXPECT_DOUBLE_EQ(dv[3], 2.5);
        EXPECT_EQ(iv[4], 3);
        yeptris_tape_free(&t);
    }
}

TEST(JsonTape, OverCapLengthRefusedBeforeAnyRead) {
    /* #1953: the 4 GiB - 16 input cap (0xFFFFFFF0: the tape's spans are
     * uint32). The public tape faces and yeptris_parse_json answer ONE
     * verdict — YEPTRIS_ERROR_ARG with the same message — and refuse
     * BEFORE reading a byte: the buffer below is 3 bytes long, so any
     * read of the claimed length would fault (and ASan would say so). */
    const size_t over = (size_t)0xFFFFFFF0u + 1;
    char tiny[4] = "[1]";
    yeptris_json_tape t;
    memset(&t, 0, sizeof(t));

    EXPECT_EQ(yeptris_parse_json_tape(tiny, over, &t), YEPTRIS_ERROR_ARG);
    std::string msg_strict = yeptris_last_error(NULL, NULL);
    EXPECT_NE(msg_strict.find("4 GiB"), std::string::npos) << msg_strict;

    memset(&t, 0, sizeof(t));
    EXPECT_EQ(yeptris_parse_json_tape_lenient(tiny, over, &t), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_last_error(NULL, NULL), msg_strict);

    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_parse_json(tiny, over, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_last_error(NULL, NULL), msg_strict);

    /* below the cap nothing changes: an ordinary document still parses
     * on both faces */
    ASSERT_EQ(yeptris_parse_json_tape("[1]", 3, &t), YEPTRIS_OK);
    yeptris_tape_free(&t);
    YeptrisDocument d = yeptris_parse_json("[1]", 3, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(d, nullptr);
    yeptris_document_free(d);
}

/* ---- zero-copy decoded string views (#2022) --------------------------- */

TEST(JsonTapeStringView, UnescapedStringsBorrowTheSource) {
    const std::string doc = "[\"hello\",\"\",\"caf\xC3\xA9\"]";
    yeptris_json_tape t{};
    ASSERT_EQ(yeptris_parse_json_tape(doc.data(), doc.size(), &t), YEPTRIS_OK);
    ASSERT_EQ(t.count, 6u); /* DOC OPEN STR STR STR CLOSE */
    ASSERT_EQ(t.kinds[2], YEP_T_STR);
    ASSERT_EQ(t.kinds[3], YEP_T_STR);
    ASSERT_EQ(t.kinds[4], YEP_T_STR);

    YeptrisStringView v{};
    ASSERT_EQ(yeptris_tape_string_view(&t, 2, &v), YEPTRIS_OK);
    EXPECT_EQ(v.owned, 0);
    EXPECT_EQ(std::string(v.p, v.len), "hello");
    EXPECT_EQ(v.p, doc.data() + 2); /* zero-copy: INTO the caller's buffer */
    yeptris_string_view_free(&v);   /* a borrowed view: no-op, zeroed */
    EXPECT_EQ(v.p, nullptr);
    EXPECT_EQ(v.len, 0u);
    EXPECT_EQ(v.owned, 0);

    /* the empty string: p NULL, len 0, borrowed */
    ASSERT_EQ(yeptris_tape_string_view(&t, 3, &v), YEPTRIS_OK);
    EXPECT_EQ(v.p, nullptr);
    EXPECT_EQ(v.len, 0u);
    EXPECT_EQ(v.owned, 0);

    /* non-ASCII unescaped content stays a borrowed span */
    ASSERT_EQ(yeptris_tape_string_view(&t, 4, &v), YEPTRIS_OK);
    EXPECT_EQ(v.owned, 0);
    EXPECT_EQ(std::string(v.p, v.len), "caf\xC3\xA9");
    size_t at = doc.find("caf");
    ASSERT_NE(at, std::string::npos);
    EXPECT_EQ(v.p, doc.data() + at);
    yeptris_tape_free(&t);
}

TEST(JsonTapeStringView, EscapedStringsDecodeIntoAnOwnedView) {
    const std::string doc = R"(["a\"b\\c\n\u00e9\uD83D\uDE00"])";
    yeptris_json_tape t{};
    ASSERT_EQ(yeptris_parse_json_tape(doc.data(), doc.size(), &t), YEPTRIS_OK);
    ASSERT_EQ(t.count, 4u); /* DOC OPEN STR CLOSE */
    YeptrisStringView v{};
    ASSERT_EQ(yeptris_tape_string_view(&t, 2, &v), YEPTRIS_OK);
    EXPECT_EQ(v.owned, 1);
    const std::string want = "a\"b\\c\n\xC3\xA9\xF0\x9F\x98\x80";
    EXPECT_EQ(std::string(v.p, v.len), want);
    /* the decoded bytes live in the view's own buffer, not the source */
    const uintptr_t vp = (uintptr_t)(const void*)v.p;
    const uintptr_t lo = (uintptr_t)(const void*)doc.data();
    const uintptr_t hi = lo + doc.size();
    EXPECT_TRUE(vp < lo || vp >= hi);
    yeptris_string_view_free(&v);
    EXPECT_EQ(v.p, nullptr);
    EXPECT_EQ(v.owned, 0);
    yeptris_string_view_free(&v); /* idempotent */
    yeptris_tape_free(&t);
}

TEST(JsonTapeStringView, LenientRecordPrimaryTapeStaysLazy) {
    const std::string doc = "{\"k\":\"v\\t\"}";
    yeptris_json_tape t{};
    ASSERT_EQ(yeptris_parse_json_tape_lenient(doc.data(), doc.size(), &t), YEPTRIS_OK);
    ASSERT_NE(t.recs, nullptr);
    EXPECT_EQ(t.kinds, nullptr); /* columns are the lazy auxiliary */

    /* the accessor reads the interleaved records and never carves the
     * columns: "k" borrowed, "v\t" decoded */
    std::string seen;
    int strs = 0;
    for (size_t rec = 0; rec < t.count; rec++) {
        YeptrisStringView v{};
        YeptrisStatus st = yeptris_tape_string_view(&t, rec, &v);
        if (st == YEPTRIS_ERROR_ARG) {
            continue;
        }
        ASSERT_EQ(st, YEPTRIS_OK);
        strs++;
        if (v.owned) {
            seen += "owned:";
            seen.append(v.p, v.len);
            yeptris_string_view_free(&v);
        } else {
            seen += "borrow:";
            seen.append(v.p, v.len);
        }
    }
    EXPECT_EQ(t.kinds, nullptr); /* still lazy after the views */
    EXPECT_EQ(strs, 2);
    EXPECT_EQ(seen, "borrow:kowned:v\t");

    /* the column route answers the same bytes */
    ASSERT_EQ(yeptris_tape_columns(&t), 0);
    YeptrisStringView a{};
    ASSERT_EQ(yeptris_tape_string_view(&t, 2, &a), YEPTRIS_OK);
    EXPECT_EQ(a.owned, 0);
    EXPECT_EQ(std::string(a.p, a.len), "k");
    YeptrisStringView b{};
    ASSERT_EQ(yeptris_tape_string_view(&t, 3, &b), YEPTRIS_OK);
    EXPECT_EQ(b.owned, 1);
    EXPECT_EQ(std::string(b.p, b.len), "v\t");
    yeptris_string_view_free(&b);
    yeptris_tape_free(&t);
}

TEST(JsonTapeStringView, ArgContractAndScalarRoots) {
    const char* doc = "\"abc\"";
    yeptris_json_tape t{};
    ASSERT_EQ(yeptris_parse_json_tape(doc, strlen(doc), &t), YEPTRIS_OK);
    YeptrisStringView v{};
    ASSERT_EQ(yeptris_tape_string_view(&t, 1, &v), YEPTRIS_OK);
    EXPECT_EQ(v.owned, 0);
    EXPECT_EQ(std::string(v.p, v.len), "abc");
    EXPECT_EQ(v.p, doc + 1);

    /* a non-STR record, an out-of-range record, NULL handles */
    memset(&v, 0xAB, sizeof(v));
    EXPECT_EQ(yeptris_tape_string_view(&t, 0, &v), YEPTRIS_ERROR_ARG); /* DOC */
    EXPECT_EQ(v.p, nullptr);
    EXPECT_EQ(v.len, 0u);
    memset(&v, 0xAB, sizeof(v));
    EXPECT_EQ(yeptris_tape_string_view(&t, t.count, &v), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(v.p, nullptr);
    EXPECT_EQ(yeptris_tape_string_view(&t, 1, nullptr), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_tape_string_view(nullptr, 1, &v), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_tape_string_view(nullptr, 1, nullptr), YEPTRIS_ERROR_ARG);
    yeptris_string_view_free(nullptr);
    yeptris_tape_free(&t);

    yeptris_json_tape num{};
    ASSERT_EQ(yeptris_parse_json_tape("42", 2, &num), YEPTRIS_OK);
    EXPECT_EQ(yeptris_tape_string_view(&num, 1, &v), YEPTRIS_ERROR_ARG);
    yeptris_tape_free(&num);
}

TEST(JsonTapeStringView, BorrowedViewOutlivesTheTape) {
    /* the lifetime rule: a borrowed view points into the CALLER's
     * source buffer, so it stays valid after the tape itself is freed
     * (the caller keeps the source alive) */
    const std::string doc = "[\"stable\"]";
    yeptris_json_tape t{};
    ASSERT_EQ(yeptris_parse_json_tape(doc.data(), doc.size(), &t), YEPTRIS_OK);
    YeptrisStringView v{};
    ASSERT_EQ(yeptris_tape_string_view(&t, 2, &v), YEPTRIS_OK);
    EXPECT_EQ(v.owned, 0);
    yeptris_tape_free(&t);
    EXPECT_EQ(std::string(v.p, v.len), "stable");
    yeptris_string_view_free(&v);
}
