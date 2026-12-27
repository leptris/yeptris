/* test_json_events.cpp — the strict-JSON pull face contracts (#1960):
 * event shapes and marks, zero-copy spans, validity window, batch
 * equivalence, rejection = zero events, error line:col pins, and the
 * verdict parity with yeptris_parse_json (the route law: same
 * accept/reject status on every input). The corpus-wide event->DOM
 * reconstruction check is test/flow/json_events_suite.c. */

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include <yeptris.h>
#include <yeptris/events.h>
#include <yeptris/json.h>
#include <yeptris/json_events.h>

namespace {

struct Ev {
    int type = 0;
    int style = 0;
    int flow = 0;
    int explicit_marker = 0;
    int implicit = 0;
    std::string value;
    uint32_t line = 0, col = 0, end_line = 0, end_col = 0;

    bool operator==(const Ev& o) const {
        return type == o.type && style == o.style && flow == o.flow &&
               explicit_marker == o.explicit_marker && implicit == o.implicit && value == o.value &&
               line == o.line && col == o.col && end_line == o.end_line && end_col == o.end_col;
    }
};

std::string ev_show(const Ev& e) {
    char buf[160];
    snprintf(buf, sizeof(buf), "t=%d st=%d fl=%d impl=%d %u:%u-%u:%u [", e.type, e.style, e.flow,
             e.implicit, e.line, e.col, e.end_line, e.end_col);
    return std::string(buf) + e.value + "]";
}

Ev snap(const YeptrisEvent* e) {
    Ev o;
    o.type = (int)e->type;
    o.style = e->style;
    o.flow = e->flow;
    o.explicit_marker = e->explicit_marker;
    o.implicit = e->implicit;
    if (e->value != nullptr && e->value_len > 0) {
        o.value.assign(e->value, e->value_len);
    }
    o.line = e->line;
    o.col = e->col;
    o.end_line = e->end_line;
    o.end_col = e->end_col;
    return o;
}

std::vector<Ev> pull_all(const char* in, size_t len, YeptrisStatus* st = nullptr) {
    std::vector<Ev> out;
    YeptrisJsonPullParser p = yeptris_json_pull_new(in, len);
    if (p == nullptr) {
        if (st != nullptr) {
            *st = YEPTRIS_ERROR_ARG;
        }
        return out;
    }
    const YeptrisEvent* e;
    while ((e = yeptris_json_pull_next(p)) != nullptr) {
        out.push_back(snap(e));
    }
    YeptrisStatus got = yeptris_json_pull_status(p, nullptr, nullptr);
    if (st != nullptr) {
        *st = got;
    }
    yeptris_json_pull_free(p);
    return out;
}

std::vector<Ev> pull_batch(const char* in, size_t len, size_t chunk) {
    std::vector<Ev> out;
    YeptrisJsonPullParser p = yeptris_json_pull_new(in, len);
    EXPECT_NE(p, nullptr);
    YeptrisEvent evs[8];
    size_t lim = chunk < 8 ? chunk : 8;
    for (;;) {
        size_t n = yeptris_json_pull_next_batch(p, evs, lim);
        for (size_t i = 0; i < n; i++) {
            out.push_back(snap(&evs[i]));
        }
        if (n < lim) {
            break;
        }
    }
    yeptris_json_pull_free(p);
    return out;
}

std::vector<const char*> kBad = {
    "",
    "   ",
    "{",
    "}",
    "[",
    "[1,]",
    "[,1]",
    "{\"a\":}",
    "{\"a\": 1,}",
    "{\"a\": 1 \"b\": 2}",
    "{'a': 1}",
    "{a: 1}",
    "// c\n1",
    "/* c */ 1",
    "1 2",
    "[1] [2]",
    "NaN",
    "Infinity",
    "[Infinity]",
    "[01]",
    "[+1]",
    "[.5]",
    "[1.]",
    "[1e]",
    "[1e+]",
    "[\"\\x41\"]",
    "[\"\\u12\"]",
    "[\"\\ud800\"]",
    "[\"\\udc00\"]",
    "[\"\\ud800\\u0041\"]",
    "[\"raw\nnewline\"]",
    "[\"raw\ttab\"]",
    "[\"\x01\"]",
    "[\"\\\"",
    "\"unterminated",
    "nul",
    "tru",
    "falsey",
    "[\"\\u0000\"] trailing",
};

std::vector<const char*> kGood = {
    "null",
    "true",
    "false",
    "0",
    "-0",
    "1e400",
    "-1.5e-3",
    "123456789012345678901234567890",
    "\"x\"",
    "\"\"",
    "\"\\u00e9\"",
    "\"\\ud83d\\ude00\"",
    "[]",
    "{}",
    "[1,2,3]",
    "{\"a\": 1, \"b\": [true, false, null]}",
    "{\"a\":1,\"a\":2}",
    "{\"\": 1}",
    "  [1]\n",
    "\t{\"a\":\t1}\r\n",
    "[\"\x7f\"]",
    "[\"\xc2\xa0\"]",
    "\"\\u0000\"",
};

// The input's parse_json verdict as a status code (PARSE / ENCODING /
// OK / ARG), normalised the way the pull reports it.
YeptrisStatus parse_verdict(const char* s, size_t len) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json(s, len, &st);
    if (d != nullptr) {
        st = YEPTRIS_OK;
    }
    yeptris_document_free(d);
    return st;
}

} // namespace

TEST(JsonEvents, BasicShapeAndMarks) {
    const char* in = "{\"a\": [1, true, null, \"x\"]}";
    YeptrisJsonPullParser p = yeptris_json_pull_new(in, strlen(in));
    ASSERT_NE(p, nullptr);
    std::vector<Ev> got;
    const YeptrisEvent* e;
    while ((e = yeptris_json_pull_next(p)) != nullptr) {
        got.push_back(snap(e));
    }
    EXPECT_EQ(yeptris_json_pull_status(p, nullptr, nullptr), YEPTRIS_OK);
    yeptris_json_pull_free(p);

    std::vector<Ev> want = {
        {YEPTRIS_EV_STREAM_START, 0, 0, 0, 0, "", 1, 1, 1, 1},
        {YEPTRIS_EV_DOCUMENT_START, 0, 0, 0, 0, "", 1, 1, 1, 1},
        {YEPTRIS_EV_MAPPING_START, 0, 1, 0, 0, "", 1, 1, 1, 2},
        {YEPTRIS_EV_SCALAR, YEPTRIS_STYLE_DOUBLE_QUOTED, 0, 0, 0, "a", 1, 2, 1, 5},
        {YEPTRIS_EV_SEQUENCE_START, 0, 1, 0, 0, "", 1, 7, 1, 8},
        {YEPTRIS_EV_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 0, 1, "1", 1, 8, 1, 9},
        {YEPTRIS_EV_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 0, 1, "true", 1, 11, 1, 15},
        {YEPTRIS_EV_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 0, 1, "null", 1, 17, 1, 21},
        {YEPTRIS_EV_SCALAR, YEPTRIS_STYLE_DOUBLE_QUOTED, 0, 0, 0, "x", 1, 23, 1, 26},
        {YEPTRIS_EV_SEQUENCE_END, 0, 0, 0, 0, "", 1, 26, 1, 27},
        {YEPTRIS_EV_MAPPING_END, 0, 0, 0, 0, "", 1, 27, 1, 28},
        {YEPTRIS_EV_DOCUMENT_END, 0, 0, 0, 0, "", 1, 28, 1, 28},
        {YEPTRIS_EV_STREAM_END, 0, 0, 0, 0, "", 1, 28, 1, 28},
    };
    ASSERT_EQ(got.size(), want.size());
    for (size_t i = 0; i < got.size(); i++) {
        EXPECT_TRUE(got[i] == want[i])
            << "event " << i << ": got " << ev_show(got[i]) << " want " << ev_show(want[i]);
    }
}

TEST(JsonEvents, MultilineMarksWithCrlf) {
    const char* in = "  {\r\n  \"a\": [1, 2],\n  \"b\": \"x\"\n}\n";
    std::vector<Ev> got = pull_all(in, strlen(in));
    std::vector<Ev> want = {
        {YEPTRIS_EV_STREAM_START, 0, 0, 0, 0, "", 1, 1, 1, 1},
        {YEPTRIS_EV_DOCUMENT_START, 0, 0, 0, 0, "", 1, 3, 1, 3},
        {YEPTRIS_EV_MAPPING_START, 0, 1, 0, 0, "", 1, 3, 1, 4},
        {YEPTRIS_EV_SCALAR, YEPTRIS_STYLE_DOUBLE_QUOTED, 0, 0, 0, "a", 2, 3, 2, 6},
        {YEPTRIS_EV_SEQUENCE_START, 0, 1, 0, 0, "", 2, 8, 2, 9},
        {YEPTRIS_EV_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 0, 1, "1", 2, 9, 2, 10},
        {YEPTRIS_EV_SCALAR, YEPTRIS_STYLE_PLAIN, 0, 0, 1, "2", 2, 12, 2, 13},
        {YEPTRIS_EV_SEQUENCE_END, 0, 0, 0, 0, "", 2, 13, 2, 14},
        {YEPTRIS_EV_SCALAR, YEPTRIS_STYLE_DOUBLE_QUOTED, 0, 0, 0, "b", 3, 3, 3, 6},
        {YEPTRIS_EV_SCALAR, YEPTRIS_STYLE_DOUBLE_QUOTED, 0, 0, 0, "x", 3, 8, 3, 11},
        {YEPTRIS_EV_MAPPING_END, 0, 0, 0, 0, "", 4, 1, 4, 2},
        {YEPTRIS_EV_DOCUMENT_END, 0, 0, 0, 0, "", 5, 1, 5, 1},
        {YEPTRIS_EV_STREAM_END, 0, 0, 0, 0, "", 5, 1, 5, 1},
    };
    ASSERT_EQ(got.size(), want.size());
    for (size_t i = 0; i < got.size(); i++) {
        EXPECT_TRUE(got[i] == want[i])
            << "event " << i << ": got " << ev_show(got[i]) << " want " << ev_show(want[i]);
    }
}

TEST(JsonEvents, EmptyCollectionsAndRootScalars) {
    {
        std::vector<Ev> got = pull_all("{}", 2);
        ASSERT_EQ(got.size(), 6u);
        EXPECT_EQ(got[2].type, YEPTRIS_EV_MAPPING_START);
        EXPECT_EQ(got[2].flow, 1);
        EXPECT_EQ(got[3].type, YEPTRIS_EV_MAPPING_END);
        EXPECT_EQ(got[3].end_col, 3u);
    }
    {
        std::vector<Ev> got = pull_all("[]\n", 3);
        ASSERT_EQ(got.size(), 6u);
        EXPECT_EQ(got[2].type, YEPTRIS_EV_SEQUENCE_START);
        EXPECT_EQ(got[3].type, YEPTRIS_EV_SEQUENCE_END);
        EXPECT_EQ(got[5].line, 2u);
        EXPECT_EQ(got[5].col, 1u);
    }
    {
        std::vector<Ev> got = pull_all("\"hi\"", 4);
        ASSERT_EQ(got.size(), 5u);
        EXPECT_EQ(got[1].type, YEPTRIS_EV_DOCUMENT_START);
        EXPECT_EQ(got[1].col, 1u);
        EXPECT_EQ(got[2].type, YEPTRIS_EV_SCALAR);
        EXPECT_EQ(got[2].style, YEPTRIS_STYLE_DOUBLE_QUOTED);
        EXPECT_EQ(got[2].value, "hi");
        EXPECT_EQ(got[2].implicit, 0);
        EXPECT_EQ(got[3].type, YEPTRIS_EV_DOCUMENT_END);
        EXPECT_EQ(got[4].type, YEPTRIS_EV_STREAM_END);
    }
    {
        std::vector<Ev> got = pull_all("-0", 2);
        ASSERT_EQ(got.size(), 5u);
        EXPECT_EQ(got[2].type, YEPTRIS_EV_SCALAR);
        EXPECT_EQ(got[2].style, YEPTRIS_STYLE_PLAIN);
        EXPECT_EQ(got[2].implicit, 1);
        EXPECT_EQ(got[2].value, "-0");
        EXPECT_EQ(got[2].line, 1u);
        EXPECT_EQ(got[2].col, 1u);
        EXPECT_EQ(got[2].end_col, 3u);
    }
}

TEST(JsonEvents, SpansBorrowInputExceptEscapedStrings) {
    const char* in = "{\"p\": \"plain\", \"e\": \"a\\nb\"}";
    size_t len = strlen(in);
    const char* base = in;
    YeptrisJsonPullParser p = yeptris_json_pull_new(in, len);
    ASSERT_NE(p, nullptr);
    const YeptrisEvent* e;
    const char* plain_ptr = nullptr;
    std::string escaped;
    bool saw_plain = false, saw_esc = false;
    while ((e = yeptris_json_pull_next(p)) != nullptr) {
        if (e->type != YEPTRIS_EV_SCALAR) {
            continue;
        }
        if (e->value == nullptr || e->value_len != 5) {
            continue;
        }
        if (memcmp(e->value, "plain", 5) == 0) {
            saw_plain = true;
            plain_ptr = e->value;
        }
    }
    EXPECT_TRUE(saw_plain);
    /* zero-copy: the unescaped value points into the caller's buffer */
    EXPECT_GE(plain_ptr, base);
    EXPECT_LT(plain_ptr, base + len);

    yeptris_json_pull_free(p);

    /* the escaped string is decoded (and lives in the puller's scratch) */
    p = yeptris_json_pull_new(in, len);
    ASSERT_NE(p, nullptr);
    const char* esc_ptr = nullptr;
    while ((e = yeptris_json_pull_next(p)) != nullptr) {
        if (e->type == YEPTRIS_EV_SCALAR && e->value_len == 3 && e->value[0] == 'a' &&
            e->value[1] == '\n' && e->value[2] == 'b') {
            saw_esc = true;
            escaped.assign(e->value, e->value_len);
            esc_ptr = e->value;
        }
    }
    EXPECT_TRUE(saw_esc);
    EXPECT_EQ(escaped, "a\nb");
    /* decoded bytes do not live in the caller's buffer */
    EXPECT_TRUE(esc_ptr == nullptr || esc_ptr < base || esc_ptr >= base + len);
    yeptris_json_pull_free(p);

    /* unicode escapes decode to UTF-8, including surrogate pairs */
    const char* uni = "[\"\\u00e9\", \"\\ud83d\\ude00\", \"\\u0000\"]";
    std::vector<Ev> got = pull_all(uni, strlen(uni));
    std::vector<std::string> vals;
    for (const Ev& v : got) {
        if (v.type == YEPTRIS_EV_SCALAR) {
            vals.push_back(v.value);
        }
    }
    ASSERT_EQ(vals.size(), 3u);
    EXPECT_EQ(vals[0], "\xc3\xa9");
    EXPECT_EQ(vals[1], "\xf0\x9f\x98\x80");
    EXPECT_EQ(vals[2], std::string(1, '\0'));
    EXPECT_TRUE(got[3].value.empty() == false); /* decoded NUL keeps its length */
}

TEST(JsonEvents, BatchMatchesSingleStep) {
    const char* in =
        "{\"a\": [1, 2.5e-1, true, false, null, \"x\\ty\", \"\\u00e9\"], \"b\": {\"c\": []}}";
    size_t len = strlen(in);
    std::vector<Ev> single = pull_all(in, len);
    EXPECT_GT(single.size(), 10u);
    for (size_t chunk : {size_t{1}, size_t{2}, size_t{3}, size_t{7}, size_t{100}}) {
        std::vector<Ev> got = pull_batch(in, len, chunk);
        ASSERT_EQ(got.size(), single.size()) << "chunk " << chunk;
        for (size_t i = 0; i < got.size(); i++) {
            EXPECT_TRUE(got[i] == single[i]) << "chunk " << chunk << " event " << i << " got "
                                             << ev_show(got[i]) << " want " << ev_show(single[i]);
        }
    }
}

TEST(JsonEvents, BatchKeepsEveryEscapedStringUntilNextCall) {
    const char* in = "[\"a\\nb\", \"c\\td\", \"\\u00e9\"]";
    YeptrisJsonPullParser p = yeptris_json_pull_new(in, strlen(in));
    ASSERT_NE(p, nullptr);
    YeptrisEvent out[12];
    size_t n = yeptris_json_pull_next_batch(p, out, 12);
    ASSERT_EQ(n, 9u); /* +STR +DOC +SEQ S S S -SEQ -DOC -STR */
    /* all three decoded strings stay readable after the call returns */
    std::vector<std::string> vals;
    for (size_t i = 0; i < n; i++) {
        if (out[i].type == YEPTRIS_EV_SCALAR) {
            vals.push_back(std::string(out[i].value, out[i].value_len));
        }
    }
    ASSERT_EQ(vals.size(), 3u);
    EXPECT_EQ(vals[0], "a\nb");
    EXPECT_EQ(vals[1], "c\td");
    EXPECT_EQ(vals[2], "\xc3\xa9");
    EXPECT_EQ(yeptris_json_pull_next_batch(p, out, 12), 0u);
    yeptris_json_pull_free(p);
}

TEST(JsonEvents, RejectedInputYieldsNoEvents) {
    const char* bad = "{\"a\": }";
    YeptrisJsonPullParser p = yeptris_json_pull_new(bad, strlen(bad));
    ASSERT_NE(p, nullptr);
    uint32_t line = 0, col = 0;
    EXPECT_EQ(yeptris_json_pull_status(p, &line, &col), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(line, 1u);
    EXPECT_EQ(col, 7u);
    EXPECT_EQ(yeptris_json_pull_next(p), nullptr);
    YeptrisEvent out[4];
    EXPECT_EQ(yeptris_json_pull_next_batch(p, out, 4), 0u);
    EXPECT_EQ(yeptris_json_pull_status(p, &line, &col), YEPTRIS_ERROR_PARSE);
    yeptris_json_pull_free(p);
}

TEST(JsonEvents, ErrorLineColPins) {
    struct Case {
        const char* in;
        YeptrisStatus st;
        uint32_t line, col;
    } cases[] = {
        {"[1, 2", YEPTRIS_ERROR_PARSE, 1, 6},
        {"[1,\n2,\n]", YEPTRIS_ERROR_PARSE, 3, 1},
        {"{\"a\": 1 \"b\": 2}", YEPTRIS_ERROR_PARSE, 1, 9}, /* the stray key */
        {"[1, 2] [3]", YEPTRIS_ERROR_PARSE, 1, 8},
        {"[\"\xff\"]", YEPTRIS_ERROR_ENCODING, 1, 3},
        {"[\"\xff\"", YEPTRIS_ERROR_PARSE, 1, 5}, /* EOF (grammar) precedes encoding */
        {"{\n  \"a\": 1\n  \"b\": 2\n}", YEPTRIS_ERROR_PARSE, 3, 3}, /* the stray key */
        {"", YEPTRIS_ERROR_PARSE, 1, 1},
        {"   ", YEPTRIS_ERROR_PARSE, 1, 4},
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(c.in);
        YeptrisJsonPullParser p = yeptris_json_pull_new(c.in, strlen(c.in));
        ASSERT_NE(p, nullptr);
        uint32_t line = 0, col = 0;
        EXPECT_EQ(yeptris_json_pull_status(p, &line, &col), c.st);
        EXPECT_EQ(line, c.line);
        EXPECT_EQ(col, c.col);
        EXPECT_EQ(yeptris_json_pull_next(p), nullptr);
        yeptris_json_pull_free(p);
    }
}

TEST(JsonEvents, SimpleKeyBudgetMatchesParseJson) {
    auto doc = [](size_t keylen) {
        std::string s = "{\"";
        s.append(keylen, 'k');
        s += "\": 1}";
        return s;
    };
    {
        std::string s = doc(1022);
        YeptrisStatus st = YEPTRIS_ERROR_ARG;
        auto ev = pull_all(s.data(), s.size(), &st);
        EXPECT_EQ(st, YEPTRIS_OK) << "1022-char key is within the budget";
        EXPECT_FALSE(ev.empty());
        EXPECT_EQ(parse_verdict(s.data(), s.size()), YEPTRIS_OK);
    }
    {
        std::string s = doc(1023);
        YeptrisStatus st = YEPTRIS_OK;
        auto ev = pull_all(s.data(), s.size(), &st);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_TRUE(ev.empty());
        EXPECT_EQ(parse_verdict(s.data(), s.size()), YEPTRIS_ERROR_PARSE);
        YeptrisJsonPullParser p = yeptris_json_pull_new(s.data(), s.size());
        uint32_t line = 0, col = 0;
        EXPECT_EQ(yeptris_json_pull_status(p, &line, &col), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(line, 1u);
        EXPECT_EQ(col, 2u); /* the key's opening quote (parse_json's own mark) */
        yeptris_json_pull_free(p);
    }
    {
        /* escaped key: the budget counts the raw token's characters */
        std::string s = "{\"";
        for (int i = 0; i < 300; i++) {
            s += "\\u0061";
        }
        s += "\": 1}";
        YeptrisStatus st = YEPTRIS_OK;
        auto ev = pull_all(s.data(), s.size(), &st);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_TRUE(ev.empty());
        EXPECT_EQ(parse_verdict(s.data(), s.size()), YEPTRIS_ERROR_PARSE);
    }
    {
        /* 2-byte code points: the budget counts characters, not bytes */
        std::string s = "{\"";
        for (int i = 0; i < 513; i++) {
            s += "\xc3\xa9";
        }
        s += "\": 1}";
        YeptrisStatus st = YEPTRIS_ERROR_ARG;
        auto ev = pull_all(s.data(), s.size(), &st);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(parse_verdict(s.data(), s.size()), YEPTRIS_OK);
    }
}

TEST(JsonEvents, DepthCapMatchesTheStrictGrammar) {
    auto nest = [](size_t d) {
        std::string s(d, '[');
        s += '1';
        s += std::string(d, ']');
        return s;
    };
    {
        std::string s = nest(255);
        YeptrisStatus st = YEPTRIS_ERROR_ARG;
        auto ev = pull_all(s.data(), s.size(), &st);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(parse_verdict(s.data(), s.size()), YEPTRIS_OK);
        EXPECT_FALSE(ev.empty());
    }
    {
        std::string s = nest(256);
        YeptrisStatus st = YEPTRIS_OK;
        auto ev = pull_all(s.data(), s.size(), &st);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_TRUE(ev.empty());
        YeptrisJsonPullParser p = yeptris_json_pull_new(s.data(), s.size());
        uint32_t line = 0, col = 0;
        EXPECT_EQ(yeptris_json_pull_status(p, &line, &col), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(line, 1u);
        EXPECT_EQ(col, 256u); /* the 256th opener, the strict grammar's reject */
        yeptris_json_pull_free(p);
    }
    {
        std::string s = nest(257);
        YeptrisStatus st = YEPTRIS_ERROR_ARG;
        pull_all(s.data(), s.size(), &st);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(parse_verdict(s.data(), s.size()), YEPTRIS_ERROR_PARSE);
    }
}

TEST(JsonEvents, VerdictParityWithParseJson) {
    for (const char* s : kBad) {
        SCOPED_TRACE(std::string("bad: ") + s);
        size_t len = strlen(s);
        YeptrisStatus pst = parse_verdict(s, len);
        YeptrisStatus got = YEPTRIS_ERROR_ARG;
        auto ev = pull_all(s, len, &got);
        EXPECT_NE(pst, YEPTRIS_OK) << "parse_json must reject";
        EXPECT_EQ(got, pst) << "status must equal parse_json's";
        EXPECT_TRUE(ev.empty());
    }
    for (const char* s : kGood) {
        SCOPED_TRACE(std::string("good: ") + s);
        size_t len = strlen(s);
        YeptrisStatus pst = parse_verdict(s, len);
        YeptrisStatus got = YEPTRIS_ERROR_ARG;
        auto ev = pull_all(s, len, &got);
        EXPECT_EQ(pst, YEPTRIS_OK) << "parse_json must accept";
        EXPECT_EQ(got, YEPTRIS_OK) << "pull must accept";
        EXPECT_EQ(ev.back().type, YEPTRIS_EV_STREAM_END);
    }
}

TEST(JsonEvents, NullAndArgumentContracts) {
    EXPECT_EQ(yeptris_json_pull_new(nullptr, 5), nullptr);
    EXPECT_EQ(yeptris_json_pull_next(nullptr), nullptr);
    YeptrisEvent out[2];
    EXPECT_EQ(yeptris_json_pull_next_batch(nullptr, out, 2), 0u);
    uint32_t line = 0, col = 0;
    EXPECT_EQ(yeptris_json_pull_status(nullptr, &line, &col), YEPTRIS_ERROR_ARG);
    yeptris_json_pull_free(nullptr);

    /* NULL + 0 is the empty input: parse_json rejects it, the pull too */
    YeptrisJsonPullParser p = yeptris_json_pull_new(nullptr, 0);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(yeptris_json_pull_status(p, nullptr, nullptr), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(yeptris_json_pull_next(p), nullptr);
    yeptris_json_pull_free(p);

    p = yeptris_json_pull_new("[1]", 3);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(yeptris_json_pull_next_batch(p, nullptr, 4), 0u);
    EXPECT_EQ(yeptris_json_pull_status(p, &line, &col), YEPTRIS_OK);
    EXPECT_EQ(line, 0u);
    EXPECT_EQ(col, 0u);
    yeptris_json_pull_free(p);
}

TEST(JsonEvents, KeyAndValueContextIsTheYamlModel) {
    /* object member keys are SCALAR events: after MAPPING_START and
     * after each complete value, the next SCALAR is a key; the value
     * events follow. No distinct KEY kind exists (events.h parity). */
    const char* in = "{\"k1\": 1, \"k2\": {\"k3\": [\"v\"]}}";
    std::vector<Ev> got = pull_all(in, strlen(in));
    ASSERT_GT(got.size(), 10u);
    std::vector<int> types;
    for (const Ev& e : got) {
        types.push_back(e.type);
    }
    std::vector<int> want = {
        YEPTRIS_EV_STREAM_START,  YEPTRIS_EV_DOCUMENT_START, YEPTRIS_EV_MAPPING_START,
        YEPTRIS_EV_SCALAR,        YEPTRIS_EV_SCALAR,         YEPTRIS_EV_SCALAR,
        YEPTRIS_EV_MAPPING_START, YEPTRIS_EV_SCALAR,         YEPTRIS_EV_SEQUENCE_START,
        YEPTRIS_EV_SCALAR,        YEPTRIS_EV_SEQUENCE_END,   YEPTRIS_EV_MAPPING_END,
        YEPTRIS_EV_MAPPING_END,   YEPTRIS_EV_DOCUMENT_END,   YEPTRIS_EV_STREAM_END,
    };
    EXPECT_EQ(types, want);
    EXPECT_EQ(got[3].value, "k1");
    EXPECT_EQ(got[4].value, "1");
    EXPECT_EQ(got[5].value, "k2");
    EXPECT_EQ(got[7].value, "k3");
    EXPECT_EQ(got[9].value, "v");
    EXPECT_EQ(got[9].style, YEPTRIS_STYLE_DOUBLE_QUOTED);
}
