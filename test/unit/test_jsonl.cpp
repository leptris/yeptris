/* test_jsonl.cpp — the JSON Lines (NDJSON) reader face (#2032): line
 * framing and spans, blank-line rule, CRLF/terminator edges, fail-stop
 * errors, absolute structured detail (duplicate-key spans, non-finite, BOM,
 * depth, limits), per-record strict-JSON options pass-through, options ABI
 * (size-versioned/validation) and verdict parity with yeptris_parse_json_ex
 * on the same record bytes. */

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/jsonl.h>

namespace {

YeptrisJsonParseOptions json_opts(uint32_t flags) {
    YeptrisJsonParseOptions o;
    memset(&o, 0, sizeof(o));
    o.size = (uint32_t)sizeof(o);
    o.flags = flags;
    return o;
}

YeptrisJsonlOptions jsonl_opts(uint32_t flags) {
    YeptrisJsonlOptions o;
    memset(&o, 0, sizeof(o));
    o.size = (uint32_t)sizeof(o);
    o.flags = flags;
    return o;
}

std::string node_str(YeptrisNode n) {
    size_t len = 0;
    const char* p = yeptris_node_value(n, &len);
    return p == nullptr ? std::string() : std::string(p, len);
}

std::string raw_str(YeptrisNode n) {
    size_t len = 0;
    const char* p = yeptris_node_raw(n, &len);
    return p == nullptr ? std::string() : std::string(p, len);
}

std::string err_text() {
    return std::string(yeptris_last_error(nullptr, nullptr));
}

/* Memset a span to a recognizable pattern so "untouched" is checkable. */
void scribble_span(YeptrisJsonlSpan* sp) {
    memset(sp, 0xAB, sizeof(*sp));
}

bool span_is_scribbled(const YeptrisJsonlSpan* sp) {
    YeptrisJsonlSpan want;
    memset(&want, 0xAB, sizeof(want));
    return memcmp(sp, &want, sizeof(want)) == 0;
}

void free_doc(YeptrisDocument d) {
    if (d != nullptr) {
        yeptris_document_free(d);
    }
}

} // namespace

/* ---------------- records, order, spans ---------------- */

TEST(Jsonl, BasicRecordsAndOrder) {
    const std::string in = "{\"a\":1}\n"
                           "[1,2,3]\n"
                           "1\n"
                           "\"s\"\n"
                           "true\n"
                           "null\n";
    ASSERT_EQ(in.size(), 32u);
    yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
    ASSERT_NE(r, nullptr);

    /* record 0: object */
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        scribble_span(&sp);
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        YeptrisNode root = yeptris_document_root(d, 0);
        int64_t iv = 0;
        YeptrisStatus irst = yeptris_node_int(yeptris_node_map_get(root, "a", 1), &iv);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(irst, YEPTRIS_OK);
        EXPECT_EQ(iv, 1);
        EXPECT_EQ(sp.index, 0u);
        EXPECT_EQ(sp.line, 1u);
        EXPECT_EQ(sp.line_off, 0u);
        EXPECT_EQ(sp.line_len, 7u);
        EXPECT_EQ(sp.rec_off, 0u);
        EXPECT_EQ(sp.rec_len, 7u);
    }
    /* record 1: array */
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        scribble_span(&sp);
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        YeptrisNode root = yeptris_document_root(d, 0);
        size_t n = yeptris_node_seq_count(root);
        int64_t last = 0;
        YeptrisStatus irst = yeptris_node_int(yeptris_node_seq_at(root, 2), &last);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(n, 3u);
        EXPECT_EQ(irst, YEPTRIS_OK);
        EXPECT_EQ(last, 3);
        EXPECT_EQ(sp.index, 1u);
        EXPECT_EQ(sp.line, 2u);
        EXPECT_EQ(sp.line_off, 8u);
        EXPECT_EQ(sp.line_len, 7u);
        EXPECT_EQ(sp.rec_off, 8u);
        EXPECT_EQ(sp.rec_len, 7u);
    }
    /* record 2: number scalar root */
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        int64_t iv = 0;
        YeptrisStatus irst = yeptris_node_int(yeptris_document_root(d, 0), &iv);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(irst, YEPTRIS_OK);
        EXPECT_EQ(iv, 1);
        EXPECT_EQ(sp.index, 2u);
        EXPECT_EQ(sp.line, 3u);
        EXPECT_EQ(sp.line_off, 16u);
        EXPECT_EQ(sp.line_len, 1u);
        EXPECT_EQ(sp.rec_off, 16u);
        EXPECT_EQ(sp.rec_len, 1u);
    }
    /* record 3: string scalar root */
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        std::string s = node_str(yeptris_document_root(d, 0));
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(s, "s");
        EXPECT_EQ(sp.index, 3u);
        EXPECT_EQ(sp.line, 4u);
        EXPECT_EQ(sp.line_off, 18u);
        EXPECT_EQ(sp.line_len, 3u);
        EXPECT_EQ(sp.rec_off, 18u);
        EXPECT_EQ(sp.rec_len, 3u);
    }
    /* record 4: true */
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        int bv = -1;
        YeptrisStatus bst = yeptris_node_bool(yeptris_document_root(d, 0), &bv);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(bst, YEPTRIS_OK);
        EXPECT_EQ(bv, 1);
        EXPECT_EQ(sp.index, 4u);
        EXPECT_EQ(sp.line, 5u);
        EXPECT_EQ(sp.line_off, 22u);
        EXPECT_EQ(sp.line_len, 4u);
        EXPECT_EQ(sp.rec_off, 22u);
        EXPECT_EQ(sp.rec_len, 4u);
    }
    /* record 5: null */
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        int tag = yeptris_node_tag_id(yeptris_document_root(d, 0));
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(tag, YEPTRIS_TAG_NULL);
        EXPECT_EQ(sp.index, 5u);
        EXPECT_EQ(sp.line, 6u);
        EXPECT_EQ(sp.line_off, 27u);
        EXPECT_EQ(sp.line_len, 4u);
        EXPECT_EQ(sp.rec_off, 27u);
        EXPECT_EQ(sp.rec_len, 4u);
    }
    /* end of input: OK + NULL, status OK 0/0 */
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_EQ(d, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        uint32_t l = 9, c = 9;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_OK);
        EXPECT_EQ(l, 0u);
        EXPECT_EQ(c, 0u);
    }
    yeptris_jsonl_free(r);
}

TEST(Jsonl, SpansExactWithWhitespaceAndCrlf) {
    const std::string in = "  {\"a\": 1}  \r\n[1, 2]\n  true   \n";
    ASSERT_EQ(in.size(), 31u);
    yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
    ASSERT_NE(r, nullptr);
    struct Want {
        size_t index;
        uint32_t line;
        size_t line_off, line_len, rec_off, rec_len;
    } want[3] = {
        {0, 1, 0, 12, 2, 8},
        {1, 2, 14, 6, 14, 6},
        {2, 3, 21, 9, 23, 4},
    };
    for (int i = 0; i < 3; i++) {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        scribble_span(&sp);
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr) << i;
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK) << i;
        EXPECT_EQ(sp.index, want[i].index) << i;
        EXPECT_EQ(sp.line, want[i].line) << i;
        EXPECT_EQ(sp.line_off, want[i].line_off) << i;
        EXPECT_EQ(sp.line_len, want[i].line_len) << i;
        EXPECT_EQ(sp.rec_off, want[i].rec_off) << i;
        EXPECT_EQ(sp.rec_len, want[i].rec_len) << i;
        /* the record slice is exactly the trimmed value */
        EXPECT_EQ(in.substr(sp.rec_off, sp.rec_len), sp.rec_len == 8 && i == 0 ? "{\"a\": 1}"
                                                     : sp.rec_len == 6         ? "[1, 2]"
                                                                               : "true");
    }
    YeptrisDocument d = nullptr;
    EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
    EXPECT_EQ(d, nullptr);
    yeptris_jsonl_free(r);
}

TEST(Jsonl, TerminatorsAndFinalLine) {
    {
        /* final line without a terminator */
        const std::string in = "1\n2";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        for (size_t i = 0; i < 2; i++) {
            YeptrisDocument d = nullptr;
            YeptrisJsonlSpan sp;
            YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
            ASSERT_NE(d, nullptr) << i;
            int64_t iv = 0;
            yeptris_node_int(yeptris_document_root(d, 0), &iv);
            free_doc(d);
            EXPECT_EQ(st, YEPTRIS_OK);
            EXPECT_EQ(iv, (int64_t)(i + 1));
            EXPECT_EQ(sp.index, i);
            EXPECT_EQ(sp.line, (uint32_t)(i + 1));
            EXPECT_EQ(sp.line_off, i * 2u);
            EXPECT_EQ(sp.line_len, 1u);
            EXPECT_EQ(sp.rec_off, i * 2u);
            EXPECT_EQ(sp.rec_len, 1u);
        }
        YeptrisDocument d = nullptr;
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* a trailing '\n' at EOF does not create an extra blank line */
        const std::string in = "1\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(sp.line_len, 1u);
        EXPECT_EQ(sp.rec_len, 1u);
        d = nullptr;
        st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* single record, no terminator */
        const std::string in = "1";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(sp.line_off, 0u);
        EXPECT_EQ(sp.line_len, 1u);
        EXPECT_EQ(sp.rec_off, 0u);
        EXPECT_EQ(sp.rec_len, 1u);
        yeptris_jsonl_free(r);
    }
    {
        /* CRLF terminator: the CR is not part of the line content */
        const std::string in = "1\r\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(sp.line_off, 0u);
        EXPECT_EQ(sp.line_len, 1u);
        EXPECT_EQ(sp.rec_off, 0u);
        EXPECT_EQ(sp.rec_len, 1u);
        d = nullptr;
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* a lone trailing CR on an unterminated final line: it is line
         * content (line_len 2) but record trailing whitespace (rec_len 1) */
        const std::string in = "1\r";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        int64_t iv = 0;
        YeptrisStatus irst = yeptris_node_int(yeptris_document_root(d, 0), &iv);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(irst, YEPTRIS_OK);
        EXPECT_EQ(iv, 1);
        EXPECT_EQ(sp.line_off, 0u);
        EXPECT_EQ(sp.line_len, 2u);
        EXPECT_EQ(sp.rec_off, 0u);
        EXPECT_EQ(sp.rec_len, 1u);
        yeptris_jsonl_free(r);
    }
    {
        /* consecutive '\n's are blank lines: default rejects the second */
        const std::string in = "1\n\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        d = nullptr;
        st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, 2u);
        EXPECT_EQ(c, 1u);
        yeptris_jsonl_free(r);
    }
    {
        /* the same input with SKIP_BLANK: the trailing blank is skipped */
        const std::string in = "1\n\n";
        YeptrisJsonlOptions o = jsonl_opts(YEPTRIS_JSONL_SKIP_BLANK);
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        d = nullptr;
        st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
}

/* ---------------- empty / whitespace-only ---------------- */

TEST(Jsonl, EmptyInputAndEndOfStream) {
    {
        const std::string in;
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), 0, nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = reinterpret_cast<YeptrisDocument>(static_cast<uintptr_t>(0x1234));
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 7, c = 9;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_OK);
        EXPECT_EQ(l, 0u);
        EXPECT_EQ(c, 0u);
        /* again: still end of input */
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* NULL buffer with len 0 is the empty input */
        yeptris_jsonl_reader* r = yeptris_jsonl_new(nullptr, 0, nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* NULL buffer with a nonzero length -> NULL + last-error */
        EXPECT_EQ(yeptris_jsonl_new(nullptr, 3, nullptr), nullptr);
        EXPECT_NE(err_text().find("invalid"), std::string::npos);
    }
}

TEST(Jsonl, WhitespaceOnlyIsBlank) {
    const std::string in = "   \t  \n";
    {
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, 1u);
        EXPECT_EQ(c, 1u);
        uint32_t el = 0, ec = 0;
        std::string msg = yeptris_last_error(&el, &ec);
        EXPECT_EQ(el, 1u);
        EXPECT_EQ(ec, 1u);
        EXPECT_NE(msg.find("blank line"), std::string::npos);
        yeptris_jsonl_free(r);
    }
    {
        YeptrisJsonlOptions o = jsonl_opts(YEPTRIS_JSONL_SKIP_BLANK);
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* blank without a terminator */
        const std::string w = "   \t ";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(w.data(), w.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* whitespace-only with CRLF: the CR is the terminator's CR */
        const std::string crlf = "  \r\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(crlf.data(), crlf.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
}

/* ---------------- blank lines ---------------- */

TEST(Jsonl, BlankLineDefaultError) {
    const std::string in = "1\n\n2\n";
    ASSERT_EQ(in.size(), 5u);
    yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
    ASSERT_NE(r, nullptr);
    YeptrisDocument d = nullptr;
    YeptrisJsonlSpan sp;
    YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
    ASSERT_NE(d, nullptr);
    free_doc(d);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(sp.index, 0u);
    EXPECT_EQ(sp.line, 1u);

    /* line 2 is blank -> PARSE at line 2, col 1 */
    d = nullptr;
    scribble_span(&sp);
    st = yeptris_jsonl_next(r, &d, &sp);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(d, nullptr);
    EXPECT_TRUE(span_is_scribbled(&sp));
    uint32_t l = 0, c = 0;
    EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(l, 2u);
    EXPECT_EQ(c, 1u);
    uint32_t el = 0, ec = 0;
    std::string msg = yeptris_last_error(&el, &ec);
    EXPECT_EQ(el, 2u);
    EXPECT_EQ(ec, 1u);
    EXPECT_NE(msg.find("blank line"), std::string::npos);
    YeptrisJsonError det;
    memset(&det, 0x5A, sizeof(det));
    EXPECT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_ERROR_NOT_FOUND);
    EXPECT_EQ(det.code, 0x5A5A5A5Au); /* out untouched */
    /* legacy detail channel: no strict-face call recorded one here */
    YeptrisJsonError sdet;
    memset(&sdet, 0x5A, sizeof(sdet));
    EXPECT_EQ(yeptris_json_last_error(&sdet), YEPTRIS_ERROR_NOT_FOUND);

    /* fail-stop: later calls are OK + NULL, the failure state is kept */
    d = reinterpret_cast<YeptrisDocument>(static_cast<uintptr_t>(0x1234));
    st = yeptris_jsonl_next(r, &d, &sp);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(d, nullptr);
    EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(l, 2u);
    EXPECT_EQ(c, 1u);
    yeptris_jsonl_free(r);
}

TEST(Jsonl, SkipBlankLines) {
    {
        const std::string in = "1\n\n2\n";
        YeptrisJsonlOptions o = jsonl_opts(YEPTRIS_JSONL_SKIP_BLANK);
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        int64_t iv = 0;
        yeptris_node_int(yeptris_document_root(d, 0), &iv);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(iv, 1);
        EXPECT_EQ(sp.index, 0u);
        EXPECT_EQ(sp.line, 1u);
        EXPECT_EQ(sp.line_off, 0u);
        EXPECT_EQ(sp.line_len, 1u);
        EXPECT_EQ(sp.rec_off, 0u);
        EXPECT_EQ(sp.rec_len, 1u);

        d = nullptr;
        st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        iv = 0;
        YeptrisStatus irst = yeptris_node_int(yeptris_document_root(d, 0), &iv);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(irst, YEPTRIS_OK);
        EXPECT_EQ(iv, 2);
        EXPECT_EQ(sp.index, 1u); /* the blank line consumed no index */
        EXPECT_EQ(sp.line, 3u);
        EXPECT_EQ(sp.line_off, 3u);
        EXPECT_EQ(sp.line_len, 1u);
        EXPECT_EQ(sp.rec_off, 3u);
        EXPECT_EQ(sp.rec_len, 1u);

        d = nullptr;
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* leading blank lines of spaces/tabs, then a spaces-padded record */
        const std::string in = "  \t \n 1 \n";
        ASSERT_EQ(in.size(), 9u);
        YeptrisJsonlOptions o = jsonl_opts(YEPTRIS_JSONL_SKIP_BLANK);
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        std::string v = node_str(yeptris_document_root(d, 0));
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(v, "1");
        EXPECT_EQ(sp.index, 0u);
        EXPECT_EQ(sp.line, 2u);
        EXPECT_EQ(sp.line_off, 5u);
        EXPECT_EQ(sp.line_len, 3u);
        EXPECT_EQ(sp.rec_off, 6u);
        EXPECT_EQ(sp.rec_len, 1u);
        yeptris_jsonl_free(r);
    }
    {
        /* CRLF blank lines and a blank line at the very start */
        const std::string in = "\r\n\n1\r\n";
        ASSERT_EQ(in.size(), 6u);
        YeptrisJsonlOptions o = jsonl_opts(YEPTRIS_JSONL_SKIP_BLANK);
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(sp.index, 0u);
        EXPECT_EQ(sp.line, 3u);
        EXPECT_EQ(sp.line_off, 3u);
        EXPECT_EQ(sp.line_len, 1u);
        EXPECT_EQ(sp.rec_off, 3u);
        EXPECT_EQ(sp.rec_len, 1u);
        yeptris_jsonl_free(r);
    }
    {
        /* all-blank input with SKIP_BLANK ends immediately */
        const std::string in = "\n\n";
        YeptrisJsonlOptions o = jsonl_opts(YEPTRIS_JSONL_SKIP_BLANK);
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* a spaces-only line before a record, default flags: PARSE line 1 */
        const std::string in = "   \n1\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, 1u);
        EXPECT_EQ(c, 1u);
        yeptris_jsonl_free(r);
    }
}

/* ---------------- compound / split-line rejections ---------------- */

TEST(Jsonl, CompoundAndSplitLinesReject) {
    struct Case {
        const char* in;
        uint32_t line, col;
        size_t abs_off;
    } cases[] = {
        {"1 2\n", 1, 3, 2},     {"{\"a\":1}{\"b\":2}\n", 1, 8, 7}, {"{\"a\":\n1}\n", 1, 6, 5},
        {"[1,\n2]\n", 1, 4, 3}, {"{\n  \"a\": 1\n}\n", 1, 2, 1},   {"  {} {}\n", 1, 6, 5},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(c.in);
        std::string in(c.in, strlen(c.in));
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        scribble_span(&sp);
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        EXPECT_TRUE(span_is_scribbled(&sp));
        uint32_t l = 0, col = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &col), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, c.line);
        EXPECT_EQ(col, c.col);
        uint32_t el = 0, ecol = 0;
        std::string msg = yeptris_last_error(&el, &ecol);
        EXPECT_EQ(el, c.line);
        EXPECT_EQ(ecol, c.col);
        EXPECT_NE(msg.find("not strict JSON"), std::string::npos);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_SYNTAX);
        EXPECT_EQ(det.offset, c.abs_off);
        EXPECT_EQ(det.line, c.line);
        EXPECT_EQ(det.col, c.col);
        /* fail-stop: the next call answers OK + NULL and keeps the state */
        d = reinterpret_cast<YeptrisDocument>(static_cast<uintptr_t>(0x1234));
        st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &col), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, c.line);
        EXPECT_EQ(col, c.col);
        YeptrisJsonError keep;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &keep), YEPTRIS_OK);
        EXPECT_EQ(keep.offset, c.abs_off);
        yeptris_jsonl_free(r);
    }
}

/* ---------------- duplicate keys ---------------- */

TEST(Jsonl, DuplicateKeyDetailAbsolute) {
    {
        /* second record is the duplicate: offsets shift by rec_off */
        const std::string in = "1\n{\"a\":1,\"a\":2}\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);

        d = nullptr;
        st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, 2u);
        EXPECT_EQ(c, 8u);
        uint32_t el = 0, ec = 0;
        std::string msg = yeptris_last_error(&el, &ec);
        EXPECT_EQ(el, 2u);
        EXPECT_EQ(ec, 8u);
        EXPECT_EQ(msg, "duplicate object key at byte 9");

        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
        EXPECT_EQ(det.offset, 9u);
        EXPECT_EQ(det.line, 2u);
        EXPECT_EQ(det.col, 8u);
        EXPECT_EQ(det.first_off, 3u);
        EXPECT_EQ(det.first_len, 3u);
        EXPECT_EQ(det.dup_off, 9u);
        EXPECT_EQ(det.dup_len, 3u);
        EXPECT_STREQ(det.path, "");
        EXPECT_EQ(in.substr(det.first_off, det.first_len), "\"a\"");
        EXPECT_EQ(in.substr(det.dup_off, det.dup_len), "\"a\"");

        /* the strict channel keeps the record-relative detail */
        YeptrisJsonError rel;
        ASSERT_EQ(yeptris_json_last_error(&rel), YEPTRIS_OK);
        EXPECT_EQ(rel.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
        EXPECT_EQ(rel.offset, 7u);
        EXPECT_EQ(rel.first_off, 1u);
        EXPECT_EQ(rel.dup_off, 7u);
        EXPECT_EQ(rel.line, 1u);
        EXPECT_EQ(rel.col, 8u);
        EXPECT_STREQ(rel.path, "");
        yeptris_jsonl_free(r);
    }
    {
        /* leading whitespace: col shifts by rec_off - line_off */
        const std::string in = "1\n  {\"a\":1,\"a\":2}\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        d = nullptr;
        st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, 2u);
        EXPECT_EQ(c, 10u);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
        EXPECT_EQ(det.offset, 11u);
        EXPECT_EQ(det.first_off, 5u);
        EXPECT_EQ(det.dup_off, 11u);
        EXPECT_EQ(det.line, 2u);
        EXPECT_EQ(det.col, 10u);
        EXPECT_EQ(in.substr(det.first_off, det.first_len), "\"a\"");
        EXPECT_EQ(in.substr(det.dup_off, det.dup_len), "\"a\"");
        yeptris_jsonl_free(r);
    }
    {
        /* nested key: the JSON Pointer path survives the translation */
        const std::string in = "null\n{\"x\":{\"k\":1,\"k\":2}}\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        d = nullptr;
        st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
        EXPECT_EQ(det.offset, 17u);
        EXPECT_EQ(det.first_off, 11u);
        EXPECT_EQ(det.dup_off, 17u);
        EXPECT_EQ(det.line, 2u);
        EXPECT_EQ(det.col, 13u);
        EXPECT_STREQ(det.path, "/x");
        EXPECT_EQ(in.substr(det.first_off, det.first_len), "\"k\"");
        EXPECT_EQ(in.substr(det.dup_off, det.dup_len), "\"k\"");
        yeptris_jsonl_free(r);
    }
}

TEST(Jsonl, AllowDuplicateKeysKeepsPairs) {
    const std::string in = "{\"a\":1,\"b\":2,\"a\":3}\n{\"a\":1,\"a\":2}\n";
    YeptrisJsonParseOptions jo = json_opts(YEPTRIS_JSON_F_ALLOW_DUPLICATE_KEYS);
    YeptrisJsonlOptions o = jsonl_opts(0);
    o.json = &jo;
    yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
    ASSERT_NE(r, nullptr);
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        YeptrisNode root = yeptris_document_root(d, 0);
        size_t n = yeptris_node_map_count(root);
        int64_t v0 = 0, v2 = 0, first = 0;
        YeptrisNode k0 = nullptr, val0 = nullptr, k2 = nullptr, val2 = nullptr;
        int a0 = yeptris_node_map_at(root, 0, &k0, &val0);
        int a2 = yeptris_node_map_at(root, 2, &k2, &val2);
        std::string s0 = node_str(k0), s2 = node_str(k2);
        yeptris_node_int(val0, &v0);
        yeptris_node_int(val2, &v2);
        yeptris_node_int(yeptris_node_map_get(root, "a", 1), &first);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(n, 3u);
        EXPECT_EQ(a0, 0);
        EXPECT_EQ(a2, 0);
        EXPECT_EQ(s0, "a");
        EXPECT_EQ(s2, "a");
        EXPECT_EQ(v0, 1);
        EXPECT_EQ(v2, 3);
        EXPECT_EQ(first, 1); /* map_get: first wins */
        EXPECT_EQ(sp.index, 0u);
    }
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        YeptrisNode root = yeptris_document_root(d, 0);
        size_t n = yeptris_node_map_count(root);
        int64_t first = 0;
        YeptrisStatus irst = yeptris_node_int(yeptris_node_map_get(root, "a", 1), &first);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(n, 2u);
        EXPECT_EQ(irst, YEPTRIS_OK);
        EXPECT_EQ(first, 1);
        EXPECT_EQ(sp.index, 1u);
        EXPECT_EQ(sp.line, 2u);
    }
    yeptris_jsonl_free(r);
}

/* ---------------- nested strict-JSON options pass-through ---------------- */

TEST(Jsonl, NonFiniteOption) {
    const std::string in = "NaN\n[Infinity, -Infinity]\n";
    {
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_NONFINITE);
        EXPECT_EQ(det.offset, 0u);
        EXPECT_EQ(det.line, 1u);
        EXPECT_EQ(det.col, 1u);
        yeptris_jsonl_free(r);
    }
    {
        YeptrisJsonParseOptions jo =
            json_opts(YEPTRIS_JSON_F_ALLOW_NONFINITE | YEPTRIS_JSON_F_RAW_TOKENS);
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.json = &jo;
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        YeptrisNode root = yeptris_document_root(d, 0);
        std::string val = node_str(root);
        std::string raw = raw_str(root);
        int tag = yeptris_node_tag_id(root);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(val, ".nan");
        EXPECT_EQ(raw, "NaN");
        EXPECT_EQ(tag, YEPTRIS_TAG_FLOAT);
        EXPECT_EQ(sp.line, 1u);

        d = nullptr;
        st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        root = yeptris_document_root(d, 0);
        size_t n = yeptris_node_seq_count(root);
        std::string i0 = node_str(yeptris_node_seq_at(root, 0));
        std::string i1 = node_str(yeptris_node_seq_at(root, 1));
        std::string r0 = raw_str(yeptris_node_seq_at(root, 0));
        std::string r1 = raw_str(yeptris_node_seq_at(root, 1));
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(n, 2u);
        EXPECT_EQ(i0, ".inf");
        EXPECT_EQ(i1, "-.inf");
        EXPECT_EQ(r0, "Infinity");
        EXPECT_EQ(r1, "-Infinity");
        EXPECT_EQ(sp.line, 2u);
        EXPECT_EQ(sp.rec_off, 4u);
        yeptris_jsonl_free(r);
    }
}

TEST(Jsonl, DepthOption) {
    const std::string in = "1\n[2]\n[[3]]\n";
    YeptrisJsonParseOptions jo = json_opts(0);
    jo.max_depth = 1;
    YeptrisJsonlOptions o = jsonl_opts(0);
    o.json = &jo;
    yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
    ASSERT_NE(r, nullptr);
    for (int i = 0; i < 2; i++) {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr) << i;
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK) << i;
        EXPECT_EQ(sp.line, (uint32_t)(i + 1));
    }
    YeptrisDocument d = nullptr;
    YeptrisJsonlSpan sp;
    YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
    EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
    EXPECT_EQ(d, nullptr);
    uint32_t l = 0, c = 0;
    EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_DEPTH);
    EXPECT_EQ(l, 3u);
    EXPECT_EQ(c, 2u);
    YeptrisJsonError det;
    ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
    EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_DEPTH);
    EXPECT_EQ(det.offset, 7u); /* record at 6, depth trip at record offset 1 */
    EXPECT_EQ(det.line, 3u);
    EXPECT_EQ(det.col, 2u);
    yeptris_jsonl_free(r);
}

TEST(Jsonl, RawTokensOption) {
    const std::string in = "{\"n\": 1.50}\n[true]\n";
    YeptrisJsonParseOptions jo = json_opts(YEPTRIS_JSON_F_RAW_TOKENS);
    YeptrisJsonlOptions o = jsonl_opts(0);
    o.json = &jo;
    yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
    ASSERT_NE(r, nullptr);
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        YeptrisNode v = yeptris_node_map_get(yeptris_document_root(d, 0), "n", 1);
        std::string raw = raw_str(v);
        size_t rl = 0;
        const char* rp = yeptris_node_raw(v, &rl);
        bool in_buf = rp != nullptr && rp >= in.data() && rp + rl <= in.data() + in.size();
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(raw, "1.50");
        EXPECT_TRUE(in_buf);
        EXPECT_EQ(sp.line, 1u);
    }
    {
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        YeptrisNode v = yeptris_node_seq_at(yeptris_document_root(d, 0), 0);
        std::string raw = raw_str(v);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(raw, "true");
        EXPECT_EQ(sp.line, 2u);
        EXPECT_EQ(sp.rec_off, 12u);
    }
    yeptris_jsonl_free(r);
}

TEST(Jsonl, NestedMaxBytesLimitDetail) {
    const std::string in = "1\n{\"a\":1}\n";
    YeptrisJsonParseOptions jo = json_opts(0);
    jo.max_bytes = 3;
    YeptrisJsonlOptions o = jsonl_opts(0);
    o.json = &jo;
    yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
    ASSERT_NE(r, nullptr);
    YeptrisDocument d = nullptr;
    YeptrisJsonlSpan sp;
    YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
    ASSERT_NE(d, nullptr);
    free_doc(d);
    EXPECT_EQ(st, YEPTRIS_OK);
    d = nullptr;
    st = yeptris_jsonl_next(r, &d, &sp);
    EXPECT_EQ(st, YEPTRIS_ERROR_LIMIT);
    EXPECT_EQ(d, nullptr);
    uint32_t l = 0, c = 0;
    EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_LIMIT);
    EXPECT_EQ(l, 2u);
    EXPECT_EQ(c, 1u);
    uint32_t el = 0, ec = 0;
    std::string msg = yeptris_last_error(&el, &ec);
    EXPECT_EQ(el, 2u);
    EXPECT_EQ(ec, 1u);
    EXPECT_NE(msg.find("byte limit"), std::string::npos);
    YeptrisJsonError det;
    ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
    EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_LIMIT);
    EXPECT_EQ(det.offset, 2u); /* the record's first byte, absolute */
    EXPECT_EQ(det.line, 2u);
    EXPECT_EQ(det.col, 1u);
    yeptris_jsonl_free(r);
}

/* ---------------- reader limits ---------------- */

TEST(Jsonl, MaxLineBytes) {
    {
        const std::string in = "{\"a\":1}\n12345678\n";
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.max_line_bytes = 7; /* line 1 exact, line 2 over */
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        d = nullptr;
        st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(l, 2u);
        EXPECT_EQ(c, 1u);
        uint32_t el = 0, ec = 0;
        std::string msg = yeptris_last_error(&el, &ec);
        EXPECT_EQ(el, 2u);
        EXPECT_EQ(ec, 1u);
        EXPECT_NE(msg.find("max_line_bytes"), std::string::npos);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_LIMIT);
        EXPECT_EQ(det.offset, 8u); /* line_off of line 2 */
        EXPECT_EQ(det.line, 2u);
        EXPECT_EQ(det.col, 1u);
        /* fail-stop */
        d = reinterpret_cast<YeptrisDocument>(static_cast<uintptr_t>(0x1234));
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* the exact bound is allowed */
        const std::string in = "{\"a\":1}\n12345678\n";
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.max_line_bytes = 8;
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        for (int i = 0; i < 2; i++) {
            YeptrisDocument d = nullptr;
            YeptrisJsonlSpan sp;
            YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
            ASSERT_NE(d, nullptr) << i;
            free_doc(d);
            EXPECT_EQ(st, YEPTRIS_OK) << i;
        }
        YeptrisDocument d = nullptr;
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* the limit measures line content (terminator excluded, whitespace
         * included) */
        const std::string in = " 1 \n";
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.max_line_bytes = 2;
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(l, 1u);
        EXPECT_EQ(c, 1u);
        yeptris_jsonl_free(r);
    }
    {
        /* a blank line over the limit is a LIMIT, not a blank-line error */
        const std::string in = "    \n";
        YeptrisJsonlOptions o = jsonl_opts(YEPTRIS_JSONL_SKIP_BLANK);
        o.max_line_bytes = 2;
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
}

TEST(Jsonl, MaxDocuments) {
    {
        const std::string in = "1\n2\n3\n";
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.max_documents = 2;
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        for (int i = 0; i < 2; i++) {
            YeptrisDocument d = nullptr;
            YeptrisJsonlSpan sp;
            YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
            ASSERT_NE(d, nullptr) << i;
            int64_t iv = 0;
            yeptris_node_int(yeptris_document_root(d, 0), &iv);
            free_doc(d);
            EXPECT_EQ(st, YEPTRIS_OK) << i;
            EXPECT_EQ(iv, i + 1);
            EXPECT_EQ(sp.index, (size_t)i);
            EXPECT_EQ(sp.line, (uint32_t)(i + 1));
        }
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(l, 3u);
        EXPECT_EQ(c, 1u);
        uint32_t el = 0, ec = 0;
        std::string msg = yeptris_last_error(&el, &ec);
        EXPECT_EQ(el, 3u);
        EXPECT_EQ(ec, 1u);
        EXPECT_NE(msg.find("max_documents"), std::string::npos);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_LIMIT);
        EXPECT_EQ(det.offset, 4u);
        EXPECT_EQ(det.line, 3u);
        EXPECT_EQ(det.col, 1u);
        /* fail-stop */
        d = reinterpret_cast<YeptrisDocument>(static_cast<uintptr_t>(0x1234));
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* exactly max_documents records and EOF is not a limit error */
        const std::string in = "1\n2\n";
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.max_documents = 2;
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        for (int i = 0; i < 2; i++) {
            YeptrisDocument d = nullptr;
            YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
            ASSERT_NE(d, nullptr) << i;
            free_doc(d);
            EXPECT_EQ(st, YEPTRIS_OK);
        }
        YeptrisDocument d = nullptr;
        EXPECT_EQ(yeptris_jsonl_next(r, &d, nullptr), YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 9, c = 9;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_OK);
        EXPECT_EQ(l, 0u);
        EXPECT_EQ(c, 0u);
        yeptris_jsonl_free(r);
    }
    {
        /* the over-limit column is the record's first byte (whitespace
         * before it counted) */
        const std::string in = "1\n2\n  3\n";
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.max_documents = 2;
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        for (int i = 0; i < 2; i++) {
            YeptrisDocument d = nullptr;
            YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
            ASSERT_NE(d, nullptr) << i;
            free_doc(d);
            EXPECT_EQ(st, YEPTRIS_OK);
        }
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(l, 3u);
        EXPECT_EQ(c, 3u);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.offset, 6u);
        EXPECT_EQ(det.line, 3u);
        EXPECT_EQ(det.col, 3u);
        yeptris_jsonl_free(r);
    }
    {
        /* skipped blank lines consume no record index and do not trip the
         * limit */
        const std::string in = "1\n\n2\n3\n";
        YeptrisJsonlOptions o = jsonl_opts(YEPTRIS_JSONL_SKIP_BLANK);
        o.max_documents = 2;
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        {
            YeptrisDocument d = nullptr;
            YeptrisJsonlSpan sp;
            YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
            ASSERT_NE(d, nullptr);
            free_doc(d);
            EXPECT_EQ(st, YEPTRIS_OK);
            EXPECT_EQ(sp.line, 1u);
        }
        {
            YeptrisDocument d = nullptr;
            YeptrisJsonlSpan sp;
            YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
            ASSERT_NE(d, nullptr);
            free_doc(d);
            EXPECT_EQ(st, YEPTRIS_OK);
            EXPECT_EQ(sp.line, 3u);
            EXPECT_EQ(sp.index, 1u);
        }
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_LIMIT);
        EXPECT_EQ(l, 4u);
        EXPECT_EQ(c, 1u);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.offset, 5u);
        yeptris_jsonl_free(r);
    }
}

/* ---------------- options ABI ---------------- */

TEST(Jsonl, OptionsValidationAndVersioning) {
    const std::string dup = "{\"a\":1,\"a\":2}\n";
    const std::string ok = "{\"a\":1}\n";
    {
        /* unknown flag bits -> ERROR_ARG at new */
        YeptrisJsonlOptions o = jsonl_opts(1u << 5);
        EXPECT_EQ(yeptris_jsonl_new(ok.data(), ok.size(), &o), nullptr);
        EXPECT_NE(err_text().find("invalid"), std::string::npos);
    }
    {
        /* invalid nested strict-JSON options fail at new */
        YeptrisJsonParseOptions jo = json_opts(1u << 9);
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.json = &jo;
        EXPECT_EQ(yeptris_jsonl_new(ok.data(), ok.size(), &o), nullptr);
    }
    {
        YeptrisJsonParseOptions jo = json_opts(0);
        jo.reserved = 1;
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.json = &jo;
        EXPECT_EQ(yeptris_jsonl_new(ok.data(), ok.size(), &o), nullptr);
    }
    {
        YeptrisJsonParseOptions jo = json_opts(0);
        jo.bom_policy = 7;
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.json = &jo;
        EXPECT_EQ(yeptris_jsonl_new(ok.data(), ok.size(), &o), nullptr);
    }
    {
        /* NULL opts = defaults: duplicate keys rejected */
        yeptris_jsonl_reader* r = yeptris_jsonl_new(dup.data(), dup.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
        yeptris_jsonl_free(r);
    }
    {
        /* a zero-initialized struct (size 0) = defaults */
        YeptrisJsonlOptions z;
        memset(&z, 0, sizeof(z));
        yeptris_jsonl_reader* r = yeptris_jsonl_new(dup.data(), dup.size(), &z);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
    }
    {
        /* truncated older struct covering size only: defaults apply */
        uint64_t raw[8];
        uint32_t sz = 4;
        memset(raw, 0, sizeof(raw));
        memcpy(raw, &sz, sizeof(sz));
        yeptris_jsonl_reader* r =
            yeptris_jsonl_new(dup.data(), dup.size(), (const YeptrisJsonlOptions*)raw);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r);
        /* ... and a blank line is still an error */
        const std::string blank = "\n";
        yeptris_jsonl_reader* r2 =
            yeptris_jsonl_new(blank.data(), blank.size(), (const YeptrisJsonlOptions*)raw);
        ASSERT_NE(r2, nullptr);
        d = nullptr;
        st = yeptris_jsonl_next(r2, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        yeptris_jsonl_free(r2);
    }
    {
        /* truncated struct covering size + flags: the flag applies, the
         * rest defaults */
        struct {
            uint32_t size;
            uint32_t flags;
        } trunc = {(uint32_t)sizeof(trunc), YEPTRIS_JSONL_SKIP_BLANK};
        const std::string in = "\n1\n";
        yeptris_jsonl_reader* r =
            yeptris_jsonl_new(in.data(), in.size(), (const YeptrisJsonlOptions*)&trunc);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(sp.line, 2u);
        yeptris_jsonl_free(r);
    }
    {
        /* truncated struct with an unknown flag bit still rejects */
        struct {
            uint32_t size;
            uint32_t flags;
        } bad = {(uint32_t)sizeof(bad), 1u << 5};
        EXPECT_EQ(yeptris_jsonl_new(ok.data(), ok.size(), (const YeptrisJsonlOptions*)&bad),
                  nullptr);
    }
    {
        /* max_line_bytes = 0 selects the 16 MiB default (a short line passes) */
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.max_line_bytes = 0;
        yeptris_jsonl_reader* r = yeptris_jsonl_new(ok.data(), ok.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_jsonl_free(r);
    }
}

/* ---------------- BOM ---------------- */

TEST(Jsonl, BomPolicy) {
    {
        /* default: a leading BOM fails record 1 with detail BOM at offset 0 */
        const std::string in = "\xEF\xBB\xBF{\"a\":1}\n";
        ASSERT_EQ(in.size(), 11u);
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, 1u);
        EXPECT_EQ(c, 1u);
        uint32_t el = 0, ec = 0;
        std::string msg = yeptris_last_error(&el, &ec);
        EXPECT_EQ(el, 1u);
        EXPECT_EQ(ec, 1u);
        EXPECT_NE(msg.find("byte-order mark"), std::string::npos);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_BOM);
        EXPECT_EQ(det.offset, 0u);
        EXPECT_EQ(det.line, 1u);
        EXPECT_EQ(det.col, 1u);
        yeptris_jsonl_free(r);
    }
    {
        /* BOM on a later line: absolute offset is that record's rec_off */
        const std::string in = "1\n\xEF\xBB\xBF"
                               "2\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        d = nullptr;
        st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, 2u);
        EXPECT_EQ(c, 1u);
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_BOM);
        EXPECT_EQ(det.offset, 2u);
        EXPECT_EQ(det.line, 2u);
        EXPECT_EQ(det.col, 1u);
        yeptris_jsonl_free(r);
    }
    {
        /* opts->json SKIP_UTF8 applies per record: the BOM record parses */
        YeptrisJsonParseOptions jo = json_opts(0);
        jo.bom_policy = YEPTRIS_JSON_BOM_SKIP_UTF8;
        YeptrisJsonlOptions o = jsonl_opts(0);
        o.json = &jo;
        const std::string in = "\xEF\xBB\xBF{\"a\":1}\n{\"b\":2}\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &o);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        YeptrisNode root = yeptris_document_root(d, 0);
        int64_t iv = 0;
        YeptrisStatus irst = yeptris_node_int(yeptris_node_map_get(root, "a", 1), &iv);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(irst, YEPTRIS_OK);
        EXPECT_EQ(iv, 1);
        /* the span's record bytes include the BOM (it is not whitespace);
         * the strict face skips it */
        EXPECT_EQ(sp.line_off, 0u);
        EXPECT_EQ(sp.line_len, 10u);
        EXPECT_EQ(sp.rec_off, 0u);
        EXPECT_EQ(sp.rec_len, 10u);

        d = nullptr;
        st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        root = yeptris_document_root(d, 0);
        iv = 0;
        irst = yeptris_node_int(yeptris_node_map_get(root, "b", 1), &iv);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(irst, YEPTRIS_OK);
        EXPECT_EQ(iv, 2);
        EXPECT_EQ(sp.line, 2u);
        EXPECT_EQ(sp.line_off, 11u);
        EXPECT_EQ(sp.line_len, 7u);
        EXPECT_EQ(sp.rec_off, 11u);
        EXPECT_EQ(sp.rec_len, 7u);
        yeptris_jsonl_free(r);
    }
}

/* ---------------- route/verdict parity with yeptris_parse_json_ex ---------------- */

TEST(Jsonl, StrictParityOnRecords) {
    const char* payloads[] = {
        "{\"a\":1}",
        "{\"a\":1,\"a\":2}",
        "[1,2",
        "1 2",
        "NaN",
        "Infinity",
        "{\"a\":}",
        "\"x\"",
        "-0.5e3",
        "true",
        "{\"a\":[1,{\"b\":null}]}",
        "[[[1]]]",
        "[\"\xff\"]",
        "{\"k\":1,\"k\":2}",
        "\"\\u00e9\"",
        "[1, 2, 3]",
        "{\"a\":1.5e2}",
        "false",
    };
    /* option sets: name, flags, max_depth, max_bytes */
    struct OptSet {
        const char* name;
        uint32_t flags;
        int max_depth;
        size_t max_bytes;
    } sets[] = {
        {"default", 0, 0, 0},
        {"allow_dup", YEPTRIS_JSON_F_ALLOW_DUPLICATE_KEYS, 0, 0},
        {"allow_nonfinite", YEPTRIS_JSON_F_ALLOW_NONFINITE, 0, 0},
        {"depth2", 0, 2, 0},
        {"maxbytes3", 0, 0, 3},
    };
    for (const auto& set : sets) {
        YeptrisJsonParseOptions jo = json_opts(set.flags);
        jo.max_depth = set.max_depth;
        jo.max_bytes = set.max_bytes;
        for (const char* p : payloads) {
            SCOPED_TRACE(std::string(set.name) + " / " + p);
            std::string payload(p, strlen(p));
            /* direct strict-face verdict on the record bytes */
            YeptrisStatus st_ex = YEPTRIS_ERROR_INTERNAL;
            YeptrisDocument d_ex =
                yeptris_parse_json_ex(payload.data(), payload.size(), &jo, &st_ex);
            YeptrisJsonError det_ex;
            memset(&det_ex, 0, sizeof(det_ex));
            bool has_ex = yeptris_json_last_error(&det_ex) == YEPTRIS_OK;
            /* the reader over "1\n" + payload + "\n": record 1 shifts by 2 */
            const std::string in = std::string("1\n") + payload + "\n";
            YeptrisJsonlOptions lo = jsonl_opts(0);
            lo.json = &jo;
            yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), &lo);
            ASSERT_NE(r, nullptr);
            {
                YeptrisDocument first = nullptr;
                YeptrisStatus fst = yeptris_jsonl_next(r, &first, nullptr);
                ASSERT_NE(first, nullptr);
                free_doc(first);
                ASSERT_EQ(fst, YEPTRIS_OK);
            }
            YeptrisDocument d_r = nullptr;
            YeptrisJsonlSpan sp;
            scribble_span(&sp);
            YeptrisStatus st_r = yeptris_jsonl_next(r, &d_r, &sp);
            YeptrisJsonError det_r;
            memset(&det_r, 0, sizeof(det_r));
            bool has_r = yeptris_jsonl_last_error(r, &det_r) == YEPTRIS_OK;
            uint32_t rl = 0, rc = 0;
            YeptrisStatus sst = yeptris_jsonl_status(r, &rl, &rc);

            EXPECT_EQ(st_r, st_ex);
            EXPECT_EQ(d_r != nullptr, d_ex != nullptr);
            EXPECT_EQ(sst, st_ex);
            if (d_ex != nullptr && d_r != nullptr) {
                size_t l1 = 0, l2 = 0;
                char* s1 = yeptris_serialize_json(d_ex, &l1);
                char* s2 = yeptris_serialize_json(d_r, &l2);
                ASSERT_NE(s1, nullptr);
                ASSERT_NE(s2, nullptr);
                std::string j1(s1, l1), j2(s2, l2);
                free(s1);
                free(s2);
                EXPECT_EQ(j1, j2);
                EXPECT_EQ(sp.index, 1u);
                EXPECT_EQ(sp.line, 2u);
                EXPECT_EQ(sp.rec_off, 2u);
                EXPECT_EQ(sp.rec_len, payload.size());
                EXPECT_EQ(sp.line_off, 2u);
                EXPECT_EQ(sp.line_len, payload.size());
            }
            if (d_ex == nullptr) {
                EXPECT_EQ(has_r, has_ex);
                if (has_ex && has_r) {
                    EXPECT_EQ(det_r.code, det_ex.code);
                    EXPECT_EQ(det_r.offset, det_ex.offset + 2u);
                    if (det_ex.code == (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY) {
                        EXPECT_EQ(det_r.first_off, det_ex.first_off + 2u);
                        EXPECT_EQ(det_r.first_len, det_ex.first_len);
                        EXPECT_EQ(det_r.dup_off, det_ex.dup_off + 2u);
                        EXPECT_EQ(det_r.dup_len, det_ex.dup_len);
                    }
                    EXPECT_STREQ(det_r.path, det_ex.path);
                    if (det_ex.line != 0) {
                        EXPECT_EQ(det_r.line, det_ex.line + 1u);
                        EXPECT_EQ(det_r.col, det_ex.col);
                        EXPECT_EQ(rl, det_r.line);
                        EXPECT_EQ(rc, det_r.col);
                    } else {
                        EXPECT_EQ(det_r.line, 2u);
                        EXPECT_EQ(det_r.col, 1u);
                        EXPECT_EQ(rl, 2u);
                        EXPECT_EQ(rc, 1u);
                    }
                }
            }
            free_doc(d_ex);
            free_doc(d_r);
            yeptris_jsonl_free(r);
        }
    }
}

/* ---------------- memory borrowing / span contract / API misuse ---------------- */

TEST(Jsonl, DocumentsBorrowBufferAndSpanUntouched) {
    {
        /* a returned scalar value is a view into the caller's buffer */
        const std::string in = "\"hello\"\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        ASSERT_NE(d, nullptr);
        size_t vlen = 0;
        const char* vp = yeptris_node_value(yeptris_document_root(d, 0), &vlen);
        bool in_buf = vp != nullptr && vp >= in.data() && vp + vlen <= in.data() + in.size();
        std::string v = node_str(yeptris_document_root(d, 0));
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(v, "hello");
        EXPECT_TRUE(in_buf);
        EXPECT_EQ(vp, in.data() + 1); /* the record's string content */
        EXPECT_EQ(sp.line, 1u);

        /* end of input leaves the span untouched and *out NULL */
        scribble_span(&sp);
        d = reinterpret_cast<YeptrisDocument>(static_cast<uintptr_t>(0x1234));
        st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        EXPECT_TRUE(span_is_scribbled(&sp));
        yeptris_jsonl_free(r);
    }
    {
        /* an error leaves the span untouched */
        const std::string in = "1 2\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisJsonlSpan sp;
        scribble_span(&sp);
        YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        EXPECT_TRUE(span_is_scribbled(&sp));
        yeptris_jsonl_free(r);
    }
}

TEST(Jsonl, ApiMisuseArguments) {
    const std::string in = "1\n";
    yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
    ASSERT_NE(r, nullptr);
    YeptrisDocument d = nullptr;
    EXPECT_EQ(yeptris_jsonl_next(nullptr, &d, nullptr), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_jsonl_next(r, nullptr, nullptr), YEPTRIS_ERROR_ARG);
    /* the reader is not failed by the misuse: the record still reads */
    YeptrisJsonlSpan sp;
    YeptrisStatus st = yeptris_jsonl_next(r, &d, &sp);
    ASSERT_NE(d, nullptr);
    free_doc(d);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(sp.line, 1u);

    uint32_t l = 7, c = 9;
    EXPECT_EQ(yeptris_jsonl_status(nullptr, &l, &c), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(l, 7u);
    EXPECT_EQ(c, 9u);
    /* line/col may be NULL individually */
    EXPECT_EQ(yeptris_jsonl_status(r, nullptr, &c), YEPTRIS_OK);
    EXPECT_EQ(c, 0u);
    EXPECT_EQ(yeptris_jsonl_status(r, &l, nullptr), YEPTRIS_OK);
    EXPECT_EQ(l, 0u);

    YeptrisJsonError det;
    memset(&det, 0x5A, sizeof(det));
    EXPECT_EQ(yeptris_jsonl_last_error(nullptr, &det), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_jsonl_last_error(r, nullptr), YEPTRIS_ERROR_ARG);
    /* no failure yet -> NOT_FOUND, out untouched */
    EXPECT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_ERROR_NOT_FOUND);
    EXPECT_EQ(det.code, 0x5A5A5A5Au);
    yeptris_jsonl_free(r);
    yeptris_jsonl_free(nullptr);
}

TEST(Jsonl, StatusAndLastErrorAgreement) {
    {
        const std::string in = "{\"a\":1}\n{\"a\":1,\"a\":2}\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        /* after a successful record: status OK 0/0, no detail */
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        uint32_t l = 7, c = 9;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_OK);
        EXPECT_EQ(l, 0u);
        EXPECT_EQ(c, 0u);
        YeptrisJsonError det;
        EXPECT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_ERROR_NOT_FOUND);

        /* failure on record 2: every channel agrees on line 2, col 8 */
        d = nullptr;
        st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, 2u);
        EXPECT_EQ(c, 8u);
        uint32_t el = 0, ec = 0;
        std::string msg = yeptris_last_error(&el, &ec);
        EXPECT_EQ(el, 2u);
        EXPECT_EQ(ec, 8u);
        EXPECT_EQ(msg, "duplicate object key at byte 15");
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_DUPLICATE_KEY);
        EXPECT_EQ(det.offset, 15u);
        EXPECT_EQ(det.line, 2u);
        EXPECT_EQ(det.col, 8u);
        EXPECT_EQ(det.first_off, 9u);
        EXPECT_EQ(det.dup_off, 15u);

        /* fail-stop no-op keeps the state */
        d = nullptr;
        st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_EQ(d, nullptr);
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, 2u);
        EXPECT_EQ(c, 8u);
        EXPECT_EQ(yeptris_last_error(&el, &ec), msg);
        EXPECT_EQ(el, 2u);
        EXPECT_EQ(ec, 8u);
        YeptrisJsonError keep;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &keep), YEPTRIS_OK);
        EXPECT_EQ(keep.offset, 15u);
        yeptris_jsonl_free(r);
    }
    {
        /* split record with leading whitespace: status, tls error and detail
         * all translate the record-relative strict position */
        const std::string in = "1\n  {\"a\":\n";
        yeptris_jsonl_reader* r = yeptris_jsonl_new(in.data(), in.size(), nullptr);
        ASSERT_NE(r, nullptr);
        YeptrisDocument d = nullptr;
        YeptrisStatus st = yeptris_jsonl_next(r, &d, nullptr);
        ASSERT_NE(d, nullptr);
        free_doc(d);
        EXPECT_EQ(st, YEPTRIS_OK);
        d = nullptr;
        st = yeptris_jsonl_next(r, &d, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(d, nullptr);
        uint32_t l = 0, c = 0;
        EXPECT_EQ(yeptris_jsonl_status(r, &l, &c), YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(l, 2u);
        EXPECT_EQ(c, 8u);
        uint32_t el = 0, ec = 0;
        std::string msg = yeptris_last_error(&el, &ec);
        EXPECT_EQ(el, 2u);
        EXPECT_EQ(ec, 8u);
        EXPECT_EQ(msg, "not strict JSON at byte 9");
        YeptrisJsonError det;
        ASSERT_EQ(yeptris_jsonl_last_error(r, &det), YEPTRIS_OK);
        EXPECT_EQ(det.code, (uint32_t)YEPTRIS_JSON_ERR_SYNTAX);
        EXPECT_EQ(det.offset, 9u);
        EXPECT_EQ(det.line, 2u);
        EXPECT_EQ(det.col, 8u);
        yeptris_jsonl_free(r);
    }
}
