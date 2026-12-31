/* test_adversarial.cpp — the adversarial resource-bound contract (#2020).
 *
 * The 2026 parser-security thesis found 14/16 YAML parsers timing out
 * on at least one adversarial input, two scaling non-linearly on deep
 * nesting and two stack-overflowing. yeptris's contract (docs/security.md)
 * is that every such input either completes in time and memory linear
 * in the input, or fails with a documented error status — never a
 * crash, never a hang, never an unbounded expansion:
 *
 *   - nesting past the depth guard (default 1000; YeptrisParseOptions
 *     .max_depth, clamped to 1000) is YEPTRIS_ERROR_DEPTH — the parser
 *     is a non-recursive state machine with an explicit stack;
 *   - anchors and aliases are REFERENCED, never expanded: a billion-
 *     laughs document costs O(input) nodes and bytes on every face
 *     (DOM, events, YAML/JSON emit, Ruby Marshal);
 *   - the bounded-parse guard caps allocation linearly in the input
 *     (nodes <= N + 1024; expanded bytes <= 128 x N + 1 MiB, including
 *     %TAG prefix composition on the default lazy route) and fails
 *     past it with YEPTRIS_ERROR_MEMORY;
 *   - ill-formed UTF-8, malformed UTF-16/32 and non-printable bytes
 *     (raw NUL, C0 controls, DEL, C1 except NEL, U+FFFE/U+FFFF) are
 *     rejected with YEPTRIS_ERROR_ENCODING by every text face — an
 *     embedded NUL never truncates;
 *   - wide/tall/pathological shapes stay linear in the input.
 *
 * The timing and RSS evidence gate (2x input < 3.5x CPU time, peak RSS
 * within the arena cap) lives in test/security_probe.c; the CLI rows
 * live in scripts/cli-smoke.sh. */

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <yeptris.h>
#include <yeptris/cbor.h>
#include <yeptris/json.h>
#include <yeptris/json5.h>
#include <yeptris/marshal.h>
#include <yeptris/msgpack.h>
#include <yeptris/parse.h>
#include <yeptris/toml.h>

namespace {

std::string nested_block_seq(size_t depth) {
    std::string s;
    s.reserve(depth * 2 + 8);
    for (size_t i = 0; i < depth; i++) {
        s += "- ";
    }
    s += "leaf\n";
    return s;
}

std::string nested_flow_seq(size_t depth) {
    std::string s(depth, '[');
    s += '1';
    s += std::string(depth, ']');
    s += '\n';
    return s;
}

/* depth nested block mappings: (depth - 1) "a:" lines + "x: 1" */
std::string nested_block_map(size_t depth) {
    std::string s;
    for (size_t i = 0; i + 1 < depth; i++) {
        s += std::string(i * 2, ' ');
        s += "a:\n";
    }
    s += std::string((depth - 1) * 2, ' ');
    s += "x: 1\n";
    return s;
}

std::string utf16(const std::string& ascii, bool le) {
    std::string s;
    if (le) {
        s += '\xFF';
        s += '\xFE';
    } else {
        s += '\xFE';
        s += '\xFF';
    }
    for (unsigned char c : ascii) {
        if (le) {
            s += (char)c;
            s += '\0';
        } else {
            s += '\0';
            s += (char)c;
        }
    }
    return s;
}

std::string utf32(const std::string& ascii, bool le) {
    std::string s;
    if (le) {
        s += '\xFF';
        s += '\xFE';
        s += '\0';
        s += '\0';
    } else {
        s += '\0';
        s += '\0';
        s += '\xFE';
        s += '\xFF';
    }
    for (unsigned char c : ascii) {
        if (le) {
            s += (char)c;
            s += '\0';
            s += '\0';
            s += '\0';
        } else {
            s += '\0';
            s += '\0';
            s += '\0';
            s += (char)c;
        }
    }
    return s;
}

int count_events(void* ctx, const YeptrisEvent* ev) {
    (void)ev;
    (*(size_t*)ctx)++;
    return 0;
}

std::string value_of(YeptrisNode node) {
    size_t len = 0;
    const char* p = yeptris_node_value(node, &len);
    return std::string(p ? p : "", len);
}

/* the classic 9-ary anchor-alias expansion: 9^levels logical leaves,
 * O(levels) bytes of input */
std::string billion_laughs(int levels) {
    std::string y = "a: &a [l,l,l,l,l,l,l,l,l]\n";
    for (int level = 1; level < levels; level++) {
        char name = (char)('a' + level);
        char prev = (char)('a' + level - 1);
        y += name;
        y += ": &";
        y += name;
        y += " [";
        for (int i = 0; i < 9; i++) {
            if (i) {
                y += ',';
            }
            y += '*';
            y += prev;
        }
        y += "]\n";
    }
    return y;
}

std::string tag_bomb(size_t prefix_len, size_t nodes) {
    std::string y = "%TAG !e! tag:example.com,2026:";
    y += std::string(prefix_len, 'x');
    y += '\n';
    for (size_t i = 0; i < nodes; i++) {
        y += "k: !e! v\n";
    }
    return y;
}

} // namespace

/* ---- billion laughs / anchor-alias expansion --------------------------- */

TEST(Adversarial, BillionLaughsIsReferencedNotExpanded) {
    const std::string y = billion_laughs(9); /* 9^9 logical leaves */
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    EXPECT_EQ(yeptris_document_count(doc), 1u);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_map_count(root), 9u);

    /* the deepest level is 9 ALIAS nodes, not an expanded 9^8 tree */
    YeptrisNode deep = yeptris_node_map_get(root, "i", 1);
    ASSERT_NE(deep, nullptr);
    ASSERT_EQ(yeptris_node_kind(deep), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(deep), 9u);
    YeptrisNode alias = yeptris_node_seq_at(deep, 0);
    ASSERT_NE(alias, nullptr);
    EXPECT_EQ(yeptris_node_kind(alias), YEPTRIS_NODE_ALIAS);
    YeptrisNode target = yeptris_node_alias_target(alias);
    ASSERT_NE(target, nullptr);
    EXPECT_EQ(yeptris_node_kind(target), YEPTRIS_NODE_SEQUENCE);

    /* every emit projection stays O(input): YAML keeps the alias
     * spelling, JSON writes null and never dereferences */
    size_t ylen = 0;
    char* yout = yeptris_serialize(doc, &ylen);
    ASSERT_NE(yout, nullptr);
    EXPECT_LT(ylen, y.size() * 4 + 256);
    EXPECT_NE(std::string(yout, ylen).find("*h"), std::string::npos);
    free(yout);
    size_t jlen = 0;
    char* jout = yeptris_serialize_json(doc, &jlen);
    ASSERT_NE(jout, nullptr);
    EXPECT_LT(jlen, y.size() * 8 + 256);
    free(jout);
    size_t plen = 0;
    char* pout = yeptris_serialize_json_pretty(doc, &plen, nullptr, 0);
    ASSERT_NE(pout, nullptr);
    EXPECT_LT(plen, y.size() * 16 + 512);
    free(pout);

    /* Ruby Marshal keeps alias identity as object links (or declines) */
    char* mout = nullptr;
    size_t mlen = 0;
    YeptrisStatus ms = yeptris_marshal(y.data(), y.size(), YEPTRIS_SCHEMA_12_CORE,
                                       YEPTRIS_MARSHAL_ALL_DOCS, &mout, &mlen);
    EXPECT_TRUE(ms == YEPTRIS_OK || ms == YEPTRIS_ERROR_UNSUPPORTED);
    if (ms == YEPTRIS_OK) {
        EXPECT_LT(mlen, y.size() * 8 + 1024);
    }
    yeptris_marshal_free(mout);

    /* the event faces see the alias events, not an expansion */
    size_t events = 0;
    YeptrisStatus ps = yeptris_push_parse(y.data(), y.size(), count_events, &events);
    EXPECT_EQ(ps, YEPTRIS_OK);
    EXPECT_LT(events, y.size() * 4);

    /* validation walks the same linear tree */
    yeptris_validate_report* rpt = nullptr;
    YeptrisStatus vs = yeptris_validate(y.data(), y.size(), YEPTRIS_SCHEMA_12_CORE, &rpt);
    EXPECT_EQ(vs, YEPTRIS_OK);
    yeptris_validate_report_free(rpt);
    yeptris_document_free(doc);
}

TEST(Adversarial, MergeKeyBombStaysLinear) {
    /* 2000 merge keys into one anchored base: grammar-level tags, not
     * resolved at parse time — O(input) nodes/bytes */
    std::string y = "base: &b {k: v}\n";
    for (int i = 0; i < 2000; i++) {
        y += "m" + std::to_string(i) + ":\n  <<: *b\n  x: 1\n";
    }
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(doc, 0);
    EXPECT_EQ(yeptris_node_map_count(root), 2001u);
    size_t jlen = 0;
    char* jout = yeptris_serialize_json(doc, &jlen);
    ASSERT_NE(jout, nullptr);
    EXPECT_LT(jlen, y.size() * 4 + 256);
    free(jout);
    /* merge keys are not expressible in Ruby Marshal: UNSUPPORTED */
    char* mout = nullptr;
    size_t mlen = 0;
    YeptrisStatus ms = yeptris_marshal(y.data(), y.size(), YEPTRIS_SCHEMA_12_CORE,
                                       YEPTRIS_MARSHAL_ALL_DOCS, &mout, &mlen);
    EXPECT_EQ(ms, YEPTRIS_ERROR_UNSUPPORTED);
    yeptris_marshal_free(mout);
    yeptris_document_free(doc);
}

TEST(Adversarial, AliasCyclesDoNotExpandOrLoop) {
    const char* cases[] = {"a: &a [*a]\n", "a: &a {self: *a}\n", "a: &a [*a, [*a, *a]]\n"};
    for (const char* y : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << y;
        EXPECT_EQ(st, YEPTRIS_OK);
        size_t ylen = 0;
        char* yout = yeptris_serialize(doc, &ylen);
        ASSERT_NE(yout, nullptr) << y;
        EXPECT_LT(ylen, strlen(y) * 4 + 64);
        free(yout);
        size_t jlen = 0;
        char* jout = yeptris_serialize_json(doc, &jlen);
        ASSERT_NE(jout, nullptr) << y;
        EXPECT_LT(jlen, strlen(y) * 8 + 128);
        free(jout);
        yeptris_document_free(doc);
    }
}

/* ---- deep nesting: block + flow --------------------------------------- */

TEST(Adversarial, DeepNestingBlockAndFlowBoundaries) {
    /* exactly at the guard: accepted (a non-recursive state machine) */
    {
        const std::string okb = nested_block_seq(1000);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(okb.data(), okb.size(), &st);
        EXPECT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(doc);

        const std::string okf = nested_flow_seq(1000);
        st = YEPTRIS_OK;
        doc = yeptris_parse(okf.data(), okf.size(), &st);
        EXPECT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(doc);

        const std::string okm = nested_block_map(1000);
        st = YEPTRIS_OK;
        doc = yeptris_parse(okm.data(), okm.size(), &st);
        EXPECT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(doc);
    }
    /* one past: hard YEPTRIS_ERROR_DEPTH, never a crash */
    {
        struct Case {
            std::string yaml;
            const char* label;
        } cases[] = {
            {nested_block_seq(1001), "block seq 1001"}, {nested_flow_seq(1001), "flow seq 1001"},
            {nested_block_map(1001), "block map 1001"}, {nested_block_seq(5000), "block seq 5000"},
            {nested_flow_seq(5000), "flow seq 5000"},
        };
        for (const auto& c : cases) {
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument doc = yeptris_parse(c.yaml.data(), c.yaml.size(), &st);
            EXPECT_EQ(doc, nullptr) << c.label;
            EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH) << c.label;
            const char* msg = yeptris_last_error(nullptr, nullptr);
            EXPECT_NE(msg, nullptr) << c.label;
            EXPECT_NE(std::string(msg ? msg : "").find("depth"), std::string::npos) << c.label;
        }
    }
}

TEST(Adversarial, DepthGuardThroughEveryFace) {
    const std::string deep = nested_block_seq(1001);

    /* parse_ex */
    {
        YeptrisParseOptions opts;
        memset(&opts, 0, sizeof opts);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_ex(deep.data(), deep.size(), &opts, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
    }
    /* stream_iter: the failed document is YEPTRIS_ERROR_DEPTH, and the
     * iterator resyncs to the next document */
    {
        std::string two = deep + "--- 1\n";
        YeptrisParseOptions opts;
        memset(&opts, 0, sizeof opts);
        yeptris_stream_iter* it = yeptris_stream_iter_new(two.data(), two.size(), &opts);
        ASSERT_NE(it, nullptr);
        YeptrisDocument d = nullptr;
        size_t idx = 99;
        YeptrisStatus st = yeptris_stream_iter_next(it, &d, &idx);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
        EXPECT_EQ(d, nullptr);
        EXPECT_EQ(idx, 0u);
        uint32_t line = 0, col = 0;
        EXPECT_EQ(yeptris_stream_iter_status(it, &line, &col), YEPTRIS_ERROR_DEPTH);
        st = yeptris_stream_iter_next(it, &d, &idx);
        EXPECT_EQ(st, YEPTRIS_OK);
        EXPECT_NE(d, nullptr);
        EXPECT_EQ(idx, 1u);
        yeptris_document_free(d);
        yeptris_stream_iter_free(it);
    }
    /* validate: the parse guard composes (documented) */
    {
        yeptris_validate_report* rpt = nullptr;
        YeptrisStatus st = yeptris_validate(deep.data(), deep.size(), YEPTRIS_SCHEMA_12_CORE, &rpt);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
        yeptris_validate_report_free(rpt);
    }
    /* the one-shot event faces report the engine's parse-class status */
    {
        size_t ec = 0;
        YeptrisStatus st = yeptris_push_parse(deep.data(), deep.size(), count_events, &ec);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_EQ(ec, 1002u); /* stream start + doc start + 1000 seq starts */
        EXPECT_NE(std::string(yeptris_last_error(nullptr, nullptr)).find("depth"),
                  std::string::npos);
    }
    {
        YeptrisPullParser p = yeptris_pull_new(deep.data(), deep.size());
        ASSERT_NE(p, nullptr);
        while (yeptris_pull_next(p) != nullptr) {}
        EXPECT_EQ(yeptris_pull_status(p, nullptr, nullptr), YEPTRIS_ERROR_PARSE);
        yeptris_pull_free(p);
    }
    {
        YeptrisRecorder r = yeptris_recorder_new();
        ASSERT_NE(r, nullptr);
        YeptrisStatus st = yeptris_recorder_feed(r, deep.data(), deep.size(), 1);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_NE(std::string(yeptris_last_error(nullptr, nullptr)).find("depth"),
                  std::string::npos);
        yeptris_recorder_free(r);
    }
    /* marshal: the value faces' documented PARSE-class status */
    {
        char* out = nullptr;
        size_t olen = 0;
        YeptrisStatus st = yeptris_marshal(deep.data(), deep.size(), YEPTRIS_SCHEMA_12_CORE,
                                           YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        yeptris_marshal_free(out);
    }
}

TEST(Adversarial, MaxDepthOptionHonoredAndClamped) {
    YeptrisParseOptions opts;
    memset(&opts, 0, sizeof opts);
    opts.schema = YEPTRIS_SCHEMA_12_CORE;
    opts.max_depth = 5;
    {
        const std::string ok = nested_block_seq(5);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_ex(ok.data(), ok.size(), &opts, &st);
        EXPECT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(doc);

        const std::string okflow = nested_flow_seq(5);
        st = YEPTRIS_OK;
        doc = yeptris_parse_ex(okflow.data(), okflow.size(), &opts, &st);
        EXPECT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(doc);

        /* the fused block-map route honours max_depth too (the option
         * reaches the tape runners, not only the engine) */
        const std::string okmap = nested_block_map(5);
        st = YEPTRIS_OK;
        doc = yeptris_parse_ex(okmap.data(), okmap.size(), &opts, &st);
        EXPECT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(doc);
    }
    {
        const std::string over = nested_block_seq(6);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_ex(over.data(), over.size(), &opts, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);

        const std::string overflow = nested_flow_seq(6);
        st = YEPTRIS_OK;
        doc = yeptris_parse_ex(overflow.data(), overflow.size(), &opts, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);

        const std::string overmap = nested_block_map(6);
        st = YEPTRIS_OK;
        doc = yeptris_parse_ex(overmap.data(), overmap.size(), &opts, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
    }
    /* max_depth is clamped to the DOM's 1000: an option past it cannot
     * lift the guard */
    {
        opts.max_depth = 5000;
        const std::string ok = nested_block_seq(1000);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_ex(ok.data(), ok.size(), &opts, &st);
        EXPECT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(doc);

        const std::string over = nested_block_seq(1001);
        st = YEPTRIS_OK;
        doc = yeptris_parse_ex(over.data(), over.size(), &opts, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
    }
    /* a non-positive option means the library default */
    {
        opts.max_depth = -7;
        const std::string over = nested_block_seq(1001);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_ex(over.data(), over.size(), &opts, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
    }
}

TEST(Adversarial, OtherFacesDepthGuards) {
    /* strict JSON: the grammar's own 256-depth cap (parse_json accepts
     * depth 256 through the lazy tape route; 257+ is YEPTRIS_ERROR_PARSE
     * — a hard error, never a crash or an unbounded stack) */
    {
        const std::string okj = std::string(256, '[') + "1" + std::string(256, ']') + "\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_json(okj.data(), okj.size(), &st);
        EXPECT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        if (doc != nullptr) {
            size_t jl = 0;
            char* j = yeptris_serialize_json(doc, &jl);
            EXPECT_NE(j, nullptr);
            free(j);
            yeptris_document_free(doc);
        }
        const std::string deepj = std::string(1000, '[') + "1" + std::string(1000, ']');
        st = YEPTRIS_OK;
        doc = yeptris_parse_json(deepj.data(), deepj.size(), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_NE(std::string(yeptris_last_error(nullptr, nullptr)).find("JSON"),
                  std::string::npos);
    }
    /* JSON5: the DOM's 1000 guard */
    {
        const std::string ok = nested_flow_seq(1000);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_json5_parse(ok.data(), ok.size() - 1, &st);
        EXPECT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(doc);

        const std::string over = nested_flow_seq(1001);
        st = YEPTRIS_OK;
        doc = yeptris_json5_parse(over.data(), over.size() - 1, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
    }
    /* CBOR: 1001 nested indefinite-less arrays */
    {
        std::string cbor(1001, '\x81');
        cbor += '\x00';
        YeptrisStatus st = YEPTRIS_ERROR_ARG;
        YeptrisDocument doc = yeptris_cbor_decode(cbor.data(), cbor.size(), 0, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
        EXPECT_NE(std::string(yeptris_last_error(nullptr, nullptr)).find("depth"),
                  std::string::npos);
    }
    /* MessagePack: 1001 nested arrays */
    {
        std::string mp(1001, '\x91');
        mp += '\x00';
        YeptrisStatus st = YEPTRIS_ERROR_ARG;
        YeptrisDocument doc = yeptris_msgpack_decode(mp.data(), mp.size(), 0, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
    }
    /* TOML: a 1001-deep array value */
    {
        std::string t = "a = ";
        t += std::string(1001, '[');
        t += std::string(1001, ']');
        t += "\n";
        YeptrisStatus st = YEPTRIS_ERROR_ARG;
        YeptrisDocument doc = yeptris_toml_parse(t.data(), t.size(), 0, &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_DEPTH);
    }
}

/* ---- malformed UTF-16 / UTF-32 ---------------------------------------- */

TEST(Adversarial, MalformedUtf16AndUtf32Rejected) {
    struct Case {
        std::string bytes;
        const char* label;
    } cases[] = {
        {std::string("\xFF\xFE"
                     "a",
                     3),
         "utf16le odd length"},
        {std::string("\xFE\xFF\xD8\x00", 4), "utf16be lone high surrogate"},
        {std::string("\xFF\xFE\x00\xDC", 4), "utf16le lone low surrogate"},
        {std::string("\xFE\xFF\xD8\x00\x00\x41", 6), "utf16be bad pair"},
        {std::string("\xFF\xFE\x00\x00"
                     "a\0",
                     6),
         "utf32le truncated unit"},
        {std::string("\x00\x00\xFE\xFF\x00\x00\x00", 7), "utf32be truncated unit"},
        /* U+110000: past the Unicode ceiling */
        {std::string("\xFF\xFE\x00\x00\x00\x00\x11\x00", 8), "utf32le > U+10FFFF"},
        /* U+D800 as a UTF-32 scalar */
        {std::string("\xFF\xFE\x00\x00\x00\xD8\x00\x00", 8), "utf32le surrogate"},
        /* well-formed UTF-16BE whose content is a raw NUL code point */
        {std::string("\xFE\xFF\x00"
                     "a\x00:\x00 \x00\x00",
                     10),
         "utf16be content NUL"},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.bytes.data(), c.bytes.size(), &st);
        EXPECT_EQ(doc, nullptr) << c.label;
        EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING) << c.label;
        const char* msg = yeptris_last_error(nullptr, nullptr);
        EXPECT_TRUE(msg != nullptr && msg[0] != '\0') << c.label;
        yeptris_document_free(doc);
    }
    /* a large UTF-16 document whose tail is a lone surrogate: rejected
     * after a linear scan, never truncated or accepted */
    {
        std::string big = utf16("a: 1\n", true);
        /* 2000 lines, then a lone high surrogate at the end */
        std::string many;
        for (int i = 0; i < 2000; i++) {
            many += utf16("a: 1\n", true).substr(2);
        }
        std::string y = utf16("", true) + many + std::string("\x00\xD8", 2);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING);
        (void)big;
    }
}

TEST(Adversarial, ValidUtf16AndUtf32Parity) {
    const std::string ascii = "a: 1\nb: [x, y]\n";
    for (int kind = 0; kind < 4; kind++) {
        std::string bytes;
        const char* label = "";
        switch (kind) {
        case 0:
            bytes = utf16(ascii, true);
            label = "utf16le";
            break;
        case 1:
            bytes = utf16(ascii, false);
            label = "utf16be";
            break;
        case 2:
            bytes = utf32(ascii, true);
            label = "utf32le";
            break;
        default:
            bytes = utf32(ascii, false);
            label = "utf32be";
            break;
        }
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(bytes.data(), bytes.size(), &st);
        ASSERT_NE(doc, nullptr) << label << ": " << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK) << label;
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr) << label;
        YeptrisNode a = yeptris_node_map_get(root, "a", 1);
        ASSERT_NE(a, nullptr) << label;
        EXPECT_EQ(value_of(a), "1") << label;
        YeptrisNode b = yeptris_node_map_get(root, "b", 1);
        ASSERT_NE(b, nullptr) << label;
        ASSERT_EQ(yeptris_node_kind(b), YEPTRIS_NODE_SEQUENCE) << label;
        EXPECT_EQ(yeptris_node_seq_count(b), 2u) << label;
        EXPECT_EQ(value_of(yeptris_node_seq_at(b, 0)), "x") << label;
        EXPECT_EQ(value_of(yeptris_node_seq_at(b, 1)), "y") << label;
        size_t len = 0;
        char* out = yeptris_serialize(doc, &len);
        ASSERT_NE(out, nullptr) << label;
        EXPECT_NE(std::string(out, len).find("a: 1"), std::string::npos) << label;
        free(out);
        yeptris_document_free(doc);
    }
}

/* ---- NUL / control injection ------------------------------------------ */

TEST(Adversarial, NulAndControlInjectionRejected) {
    /* raw NUL and the forbidden control code points, wherever they sit */
    struct Case {
        std::string yaml;
        const char* label;
    } cases[] = {
        {std::string("a: 1\0b: 2\n", 10), "NUL in plain scalar"},
        {std::string("a: \"x\0y\"\n", 9), "NUL in double-quoted scalar"},
        {std::string("a: 'x\0y'\n", 9), "NUL in single-quoted scalar"},
        {std::string("# c\0d\na: 1\n", 11), "NUL in comment"},
        {std::string("a\0b: 1\n", 7), "NUL in key"},
        {std::string("[1,\0 2]\n", 8), "NUL in flow"},
        {std::string("\0", 1), "NUL only"},
        {std::string("a: 1\n\0", 6), "trailing NUL"},
        {std::string("a: \x01\n", 5), "SOH"},
        {std::string("a: \x07\n", 5), "BEL"},
        {std::string("a: \x1b\n", 5), "ESC"},
        {std::string("a: \x7f\n", 5), "DEL"},
        {std::string("a: \xC2\x80\n", 6), "C1 U+0080"},
        {std::string("a: \xC2\x9F\n", 6), "C1 U+009F"},
        {std::string("a: \xEF\xBF\xBE\n", 7), "U+FFFE"},
        {std::string("a: \xEF\xBF\xBF\n", 7), "U+FFFF"},
        {std::string("a: \xC0\xAF\n", 6), "overlong UTF-8"},
        {std::string("a: \xED\xA0\x80\n", 7), "UTF-8 surrogate"},
        {std::string("a: \xE2\x82\n", 6), "truncated UTF-8"},
        {std::string("a: \xF4\x90\x80\x80\n", 8), "UTF-8 past U+10FFFF"},
        {std::string("a: \x80\x80\n", 6), "lone continuation bytes"},
        {std::string("a: \xFE\xFF\n", 6), "non-UTF-8 bytes"},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.yaml.data(), c.yaml.size(), &st);
        EXPECT_EQ(doc, nullptr) << c.label;
        EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING) << c.label;
        const char* msg = yeptris_last_error(nullptr, nullptr);
        EXPECT_TRUE(msg != nullptr && msg[0] != '\0') << c.label;
        yeptris_document_free(doc);
    }
    /* the allowed breaks and blanks still parse: TAB, LF, CR, NEL */
    {
        const char* ok[] = {"a:\t1\n", "a: 1\r\nb: 2\n", "a: 1\rb: 2\n",
                            ("a: 1\xC2\x85"
                             "b: 2\n")};
        for (const char* y : ok) {
            YeptrisStatus st = YEPTRIS_OK;
            YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
            EXPECT_NE(doc, nullptr) << y;
            EXPECT_EQ(st, YEPTRIS_OK) << y;
            yeptris_document_free(doc);
        }
    }
}

TEST(Adversarial, CharsetGateOnEveryTextFace) {
    /* the same bad bytes must be refused by every entry that takes raw
     * text — a NUL never slips through an event or value face */
    const std::string bad1("a: 1\0b: 2\n", 10);
    const std::string bad2("a: x\xFF\xFEy\n", 8);
    for (const std::string* bp : {&bad1, &bad2}) {
        const std::string& y = *bp;
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING);
        yeptris_document_free(doc);

        /* push */
        size_t ec = 0;
        st = yeptris_push_parse(y.data(), y.size(), count_events, &ec);
        EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING);
        EXPECT_EQ(ec, 0u); /* refused before any event is emitted */

        /* pull */
        YeptrisPullParser p = yeptris_pull_new(y.data(), y.size());
        ASSERT_NE(p, nullptr);
        EXPECT_EQ(yeptris_pull_next(p), nullptr);
        EXPECT_EQ(yeptris_pull_status(p, nullptr, nullptr), YEPTRIS_ERROR_ENCODING);
        yeptris_pull_free(p);

        /* recorder (whole feed) */
        YeptrisRecorder r = yeptris_recorder_new();
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(yeptris_recorder_feed(r, y.data(), y.size(), 1), YEPTRIS_ERROR_ENCODING);
        yeptris_recorder_free(r);

        /* iterparse: a failed run still surfaces the stream-start event,
         * then ends with the encoding verdict */
        YeptrisIterparse it = yeptris_iterparse_new(y.data(), y.size());
        ASSERT_NE(it, nullptr);
        while (yeptris_iterparse_next(it, nullptr) != nullptr) {}
        EXPECT_EQ(yeptris_iterparse_status(it, nullptr, nullptr), YEPTRIS_ERROR_ENCODING);
        yeptris_iterparse_free(it);

        /* stream_iter */
        YeptrisParseOptions opts;
        memset(&opts, 0, sizeof opts);
        yeptris_stream_iter* si = yeptris_stream_iter_new(y.data(), y.size(), &opts);
        ASSERT_NE(si, nullptr);
        YeptrisDocument d = nullptr;
        size_t idx = 0;
        st = yeptris_stream_iter_next(si, &d, &idx);
        EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING);
        EXPECT_EQ(d, nullptr);
        yeptris_stream_iter_free(si);

        /* validate */
        yeptris_validate_report* rpt = nullptr;
        st = yeptris_validate(y.data(), y.size(), YEPTRIS_SCHEMA_12_CORE, &rpt);
        EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING);
        yeptris_validate_report_free(rpt);

        /* marshal: the value faces' documented PARSE-class status */
        char* out = nullptr;
        size_t olen = 0;
        st = yeptris_marshal(y.data(), y.size(), YEPTRIS_SCHEMA_12_CORE, YEPTRIS_MARSHAL_ALL_DOCS,
                             &out, &olen);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        yeptris_marshal_free(out);

        /* strict JSON: a grammar violation (YEPTRIS_ERROR_PARSE) */
        st = YEPTRIS_OK;
        doc = yeptris_parse_json(y.data(), y.size(), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        yeptris_document_free(doc);
    }
}

TEST(Adversarial, ChunkedRecorderGateIsTransportInvariant) {
    /* a multi-document stream whose second document carries a raw NUL:
     * the chunked feed and the whole-buffer feed must agree (status and
     * emitted event count) — the charset gate runs per parsed slice, so
     * transport never changes the verdict (fuzz_feed's equality law) */
    const std::string y("a: 1\n---\nb: 2\0c: 3\n", 19);
    /* the whole-buffer feed: doc 1's events are emitted before doc 2
     * fails the charset gate */
    size_t whole_n = 0;
    {
        YeptrisRecorder r = yeptris_recorder_new();
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(yeptris_recorder_feed(r, y.data(), y.size(), 1), YEPTRIS_ERROR_ENCODING);
        (void)yeptris_recorder_records(r, &whole_n);
        yeptris_recorder_free(r);
    }
    ASSERT_GT(whole_n, 0u);
    /* every transport split yields the same verdict and the same
     * emitted record count (the store resets at each feed, so the
     * drains sum) */
    for (int split = 1; split < (int)y.size(); split++) {
        YeptrisRecorder r = yeptris_recorder_new();
        ASSERT_NE(r, nullptr);
        size_t n = 0;
        YeptrisStatus s = yeptris_recorder_feed(r, y.data(), (size_t)split, 0);
        if (s == YEPTRIS_OK) {
            size_t c1 = 0;
            (void)yeptris_recorder_records(r, &c1);
            n += c1;
            s = yeptris_recorder_feed(r, y.data() + split, y.size() - (size_t)split, 1);
        }
        EXPECT_EQ(s, YEPTRIS_ERROR_ENCODING) << "split=" << split;
        size_t c2 = 0;
        (void)yeptris_recorder_records(r, &c2);
        n += c2;
        EXPECT_EQ(n, whole_n) << "split=" << split;
        yeptris_recorder_free(r);
    }
}

TEST(Adversarial, EscapedNulAndControlsRoundTrip) {
    struct Case {
        std::string yaml;
        std::string expect;
        const char* label;
    } cases[] = {
        {std::string("a: \"x\\0y\"\n"), std::string("x\0y", 3), "escaped \\0"},
        {std::string("a: \"\\x00\"\n"), std::string("\0", 1), "escaped \\x00"},
        {std::string("a: \"\\u0000\"\n"), std::string("\0", 1), "escaped \\u0000"},
        {std::string("a: \"\\u001f\"\n"), std::string("\x1f", 1), "escaped \\u001f"},
        {std::string("a: \"\\u007f\"\n"), std::string("\x7f", 1), "escaped \\u007f"},
        {std::string("a: \"\\u0080\"\n"), std::string("\xC2\x80", 2), "escaped C1 U+0080"},
        {std::string("a: \"\\u0085\"\n"), std::string("\xC2\x85", 2), "escaped NEL U+0085"},
        {std::string("a: \"\\uFFFF\"\n"), std::string("\xEF\xBF\xBF", 3), "escaped U+FFFF"},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.yaml.data(), c.yaml.size(), &st);
        ASSERT_NE(doc, nullptr) << c.label;
        EXPECT_EQ(st, YEPTRIS_OK) << c.label;
        YeptrisNode v = yeptris_node_map_get(yeptris_document_root(doc, 0), "a", 1);
        ASSERT_NE(v, nullptr) << c.label;
        EXPECT_EQ(value_of(v), c.expect) << c.label;

        /* YAML emit escapes the control — no raw control byte (except
         * the trailing newline) may appear, and the re-parse is exact */
        size_t yl = 0;
        char* yo = yeptris_serialize(doc, &yl);
        ASSERT_NE(yo, nullptr) << c.label;
        for (size_t i = 0; i + 1 < yl; i++) {
            unsigned char b = (unsigned char)yo[i];
            EXPECT_GE(b, 0x20u) << c.label << " byte " << i;
            EXPECT_NE(b, 0x7Fu) << c.label << " byte " << i;
        }
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_parse(yo, yl, &st2);
        ASSERT_NE(doc2, nullptr) << c.label << ": " << yeptris_last_error(nullptr, nullptr);
        YeptrisNode v2 = yeptris_node_map_get(yeptris_document_root(doc2, 0), "a", 1);
        ASSERT_NE(v2, nullptr) << c.label;
        EXPECT_EQ(value_of(v2), c.expect) << c.label;
        yeptris_document_free(doc2);
        free(yo);

        /* JSON emit is valid strict JSON carrying the same string */
        size_t jl = 0;
        char* jo = yeptris_serialize_json(doc, &jl);
        ASSERT_NE(jo, nullptr) << c.label;
        YeptrisStatus st3 = YEPTRIS_OK;
        YeptrisDocument jdoc = yeptris_parse_json(jo, jl, &st3);
        ASSERT_NE(jdoc, nullptr) << c.label << ": " << yeptris_last_error(nullptr, nullptr);
        YeptrisNode jv = yeptris_node_map_get(yeptris_document_root(jdoc, 0), "a", 1);
        ASSERT_NE(jv, nullptr) << c.label;
        EXPECT_EQ(value_of(jv), c.expect) << c.label;
        yeptris_document_free(jdoc);
        free(jo);
        yeptris_document_free(doc);
    }
}

TEST(Adversarial, JsonControlCharsetContract) {
    /* strict JSON allows DEL and escaped controls; raw C0 is a grammar
     * violation (YEPTRIS_ERROR_PARSE) */
    {
        const std::string raw_nul("{\"a\":\"x\0y\"}", 11);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_json(raw_nul.data(), raw_nul.size(), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        yeptris_document_free(doc);
    }
    {
        const std::string raw_tab("{\"a\":\"x\ty\"}", 10);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_json(raw_tab.data(), raw_tab.size(), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        yeptris_document_free(doc);
    }
    {
        const char* ok = "{\"a\":\"x\\u0000y\",\"d\":\"\x7f\"}";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_json(ok, strlen(ok), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode a = yeptris_node_map_get(yeptris_document_root(doc, 0), "a", 1);
        ASSERT_NE(a, nullptr);
        EXPECT_EQ(value_of(a), std::string("x\0y", 3));
        yeptris_document_free(doc);
    }
    /* the YAML c-printable set is stricter than JSON: DEL and U+0080
     * are YAML input errors only when raw */
    {
        const char* ydel = "a: \x7f\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(ydel, strlen(ydel), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_ENCODING);
        yeptris_document_free(doc);
    }
    /* strict JSON requires well-formed UTF-8 (the charset gate) */
    {
        const std::string bad("{\"a\":\"\xFF\"}", 9);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_json(bad.data(), bad.size(), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_TRUE(st == YEPTRIS_ERROR_ENCODING || st == YEPTRIS_ERROR_PARSE);
        yeptris_document_free(doc);
    }
}

/* ---- huge keys, anchors, tags ----------------------------------------- */

TEST(Adversarial, SimpleKeyBudgetAndHugeExplicitKeys) {
    /* the libyaml-compatible simple-key budget: 1024 characters */
    {
        std::string ok(1024, 'x');
        ok += ": v\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(ok.data(), ok.size(), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        yeptris_document_free(doc);

        std::string over(1025, 'x');
        over += ": v\n";
        st = YEPTRIS_OK;
        doc = yeptris_parse(over.data(), over.size(), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
        EXPECT_NE(std::string(yeptris_last_error(nullptr, nullptr)).find("1024"),
                  std::string::npos);
        yeptris_document_free(doc);
    }
    /* an explicit key has no budget: a 1 MiB key parses and round-trips */
    {
        const size_t n = 1u << 20;
        std::string y = "? ";
        y += std::string(n, 'k');
        y += "\n: v\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(yeptris_node_map_count(root), 1u);
        YeptrisNode k = nullptr;
        YeptrisNode v = nullptr;
        ASSERT_EQ(yeptris_node_map_at(root, 0, &k, &v), YEPTRIS_OK);
        ASSERT_NE(k, nullptr);
        EXPECT_EQ(value_of(k).size(), n);
        EXPECT_EQ(value_of(v), "v");
        size_t ylen = 0;
        char* yout = yeptris_serialize(doc, &ylen);
        ASSERT_NE(yout, nullptr);
        EXPECT_LT(ylen, y.size() * 2 + 64);
        free(yout);
        yeptris_document_free(doc);
    }
    /* a 1 MiB plain scalar value: accepted, content intact */
    {
        const size_t n = 1u << 20;
        std::string y = "big: ";
        y += std::string(n, 'x');
        y += '\n';
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode v = yeptris_node_map_get(yeptris_document_root(doc, 0), "big", 3);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(value_of(v).size(), n);
        yeptris_document_free(doc);
    }
}

TEST(Adversarial, HugeAnchorsAndAliases) {
    for (size_t n : {(size_t)65536, (size_t)(1u << 20)}) {
        std::string name(n, 'a');
        std::string y = "[&";
        y += name;
        y += " 1, *";
        y += name;
        y += "]\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr) << "name=" << n << ": " << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_SEQUENCE);
        EXPECT_EQ(yeptris_node_seq_count(root), 2u);
        YeptrisNode alias = yeptris_node_seq_at(root, 1);
        ASSERT_NE(alias, nullptr);
        ASSERT_EQ(yeptris_node_kind(alias), YEPTRIS_NODE_ALIAS);
        YeptrisNode target = yeptris_node_alias_target(alias);
        ASSERT_NE(target, nullptr);
        EXPECT_EQ(value_of(target), "1");
        /* the anchor name is readable and exact */
        YeptrisNode first = yeptris_node_seq_at(root, 0);
        ASSERT_NE(first, nullptr);
        size_t alen = 0;
        const char* av = yeptris_node_anchor(first, &alen);
        ASSERT_NE(av, nullptr);
        EXPECT_EQ(alen, n);
        /* YAML emit bounds: O(input), alias kept */
        size_t ylen = 0;
        char* yout = yeptris_serialize(doc, &ylen);
        ASSERT_NE(yout, nullptr);
        EXPECT_LT(ylen, y.size() * 2 + 64);
        free(yout);
        yeptris_document_free(doc);
    }
}

TEST(Adversarial, DuplicatedAnchorsLastWinsAndLinear) {
    const size_t n = 10000;
    std::string y = "[";
    for (size_t i = 0; i < n; i++) {
        y += "&a ";
        y += std::to_string(i);
        y += ",";
    }
    y += "*a]\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(yeptris_node_seq_count(root), n + 1);
    YeptrisNode alias = yeptris_node_seq_at(root, n);
    ASSERT_NE(alias, nullptr);
    ASSERT_EQ(yeptris_node_kind(alias), YEPTRIS_NODE_ALIAS);
    YeptrisNode target = yeptris_node_alias_target(alias);
    ASSERT_NE(target, nullptr);
    EXPECT_EQ(value_of(target), std::to_string(n - 1)); /* last definition wins */
    size_t ylen = 0;
    char* yout = yeptris_serialize(doc, &ylen);
    ASSERT_NE(yout, nullptr);
    EXPECT_LT(ylen, y.size() * 2 + 64);
    free(yout);
    yeptris_document_free(doc);
}

TEST(Adversarial, UndefinedAndForwardAliasesRejected) {
    struct Case {
        const char* yaml;
        const char* label;
    } cases[] = {
        {"a: *missing\n", "undefined alias"},
        {"[*a, &a 1]\n", "forward alias"},
        {"[*a]\n", "lone alias"},
    };
    for (const auto& c : cases) {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(c.yaml, strlen(c.yaml), &st);
        EXPECT_EQ(doc, nullptr) << c.label;
        EXPECT_EQ(st, YEPTRIS_ERROR_PARSE) << c.label;
        EXPECT_NE(std::string(yeptris_last_error(nullptr, nullptr)).find("anchor"),
                  std::string::npos)
            << c.label;
        yeptris_document_free(doc);
    }
}

TEST(Adversarial, TagExpansionBombIsMemoryGuarded) {
    /* a %TAG prefix composed once per node: O(input^2) bytes without a
     * cap. The bounded-parse budget (128 x input + 1 MiB) refuses it
     * with YEPTRIS_ERROR_MEMORY on every text face — before this pin
     * the default lazy route accepted the 74 KiB bomb at ~19 MiB RSS
     * and a 200 KiB quadratic point would have allocated ~400 MiB. */
    const std::string bomb = tag_bomb(2000, 8000);
    {
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(bomb.data(), bomb.size(), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_MEMORY);
        const std::string msg = yeptris_last_error(nullptr, nullptr);
        EXPECT_NE(msg.find("bounded-parse"), std::string::npos) << msg;
        yeptris_document_free(doc);
    }
    {
        size_t ec = 0;
        YeptrisStatus st = yeptris_push_parse(bomb.data(), bomb.size(), count_events, &ec);
        EXPECT_EQ(st, YEPTRIS_ERROR_MEMORY);
    }
    {
        YeptrisPullParser p = yeptris_pull_new(bomb.data(), bomb.size());
        ASSERT_NE(p, nullptr);
        while (yeptris_pull_next(p) != nullptr) {}
        EXPECT_EQ(yeptris_pull_status(p, nullptr, nullptr), YEPTRIS_ERROR_MEMORY);
        yeptris_pull_free(p);
    }
    {
        YeptrisRecorder r = yeptris_recorder_new();
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(yeptris_recorder_feed(r, bomb.data(), bomb.size(), 1), YEPTRIS_ERROR_MEMORY);
        yeptris_recorder_free(r);
    }
    {
        yeptris_validate_report* rpt = nullptr;
        YeptrisStatus st = yeptris_validate(bomb.data(), bomb.size(), YEPTRIS_SCHEMA_12_CORE, &rpt);
        EXPECT_EQ(st, YEPTRIS_ERROR_MEMORY);
        yeptris_validate_report_free(rpt);
    }
    {
        YeptrisParseOptions opts;
        memset(&opts, 0, sizeof opts);
        yeptris_stream_iter* it = yeptris_stream_iter_new(bomb.data(), bomb.size(), &opts);
        ASSERT_NE(it, nullptr);
        YeptrisDocument d = nullptr;
        size_t idx = 0;
        EXPECT_EQ(yeptris_stream_iter_next(it, &d, &idx), YEPTRIS_ERROR_MEMORY);
        EXPECT_EQ(d, nullptr);
        yeptris_stream_iter_free(it);
    }
    {
        char* out = nullptr;
        size_t olen = 0;
        YeptrisStatus st = yeptris_marshal(bomb.data(), bomb.size(), YEPTRIS_SCHEMA_12_CORE,
                                           YEPTRIS_MARSHAL_ALL_DOCS, &out, &olen);
        EXPECT_EQ(st, YEPTRIS_ERROR_MEMORY);
        yeptris_marshal_free(out);
    }
    /* the quadratic point: 20k-byte prefix x 20k nodes (~200 KiB) */
    {
        const std::string quad = tag_bomb(20000, 20000);
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(quad.data(), quad.size(), &st);
        EXPECT_EQ(doc, nullptr);
        EXPECT_EQ(st, YEPTRIS_ERROR_MEMORY);
        yeptris_document_free(doc);
    }
}

TEST(Adversarial, UnderCapTagExpansionStillParses) {
    /* the cap is generous for legitimate documents: a real %TAG prefix
     * repeated across 2000 nodes stays far below 128 x input + 1 MiB */
    const std::string y = tag_bomb(0, 2000);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
    ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
    EXPECT_EQ(st, YEPTRIS_OK);
    YeptrisNode root = yeptris_document_root(doc, 0);
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(yeptris_node_map_count(root), 2000u);
    YeptrisNode val = yeptris_node_map_get(root, "k", 1);
    ASSERT_NE(val, nullptr);
    size_t tlen = 0;
    const char* tag = yeptris_node_tag(val, &tlen);
    ASSERT_NE(tag, nullptr);
    EXPECT_EQ(std::string(tag, tlen), "tag:example.com,2026:");
    yeptris_document_free(doc);
}

/* ---- wide flow collections -------------------------------------------- */

TEST(Adversarial, WideFlowCollectionsBounded) {
    {
        const size_t n = 100000;
        std::string y = "[";
        for (size_t i = 0; i < n; i++) {
            if (i) {
                y += ',';
            }
            y += (char)('0' + (int)(i % 10));
        }
        y += "]\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_SEQUENCE);
        EXPECT_EQ(yeptris_node_seq_count(root), n);
        EXPECT_EQ(value_of(yeptris_node_seq_at(root, 0)), "0");
        EXPECT_EQ(value_of(yeptris_node_seq_at(root, n - 1)), "9");
        size_t jl = 0;
        char* jo = yeptris_serialize_json(doc, &jl);
        ASSERT_NE(jo, nullptr);
        EXPECT_LT(jl, y.size() * 2 + 64);
        free(jo);
        yeptris_document_free(doc);
    }
    {
        const size_t n = 20000;
        std::string y = "{";
        for (size_t i = 0; i < n; i++) {
            if (i) {
                y += ',';
            }
            y += "k" + std::to_string(i) + ": " + std::to_string(i);
        }
        y += "}\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_MAPPING);
        EXPECT_EQ(yeptris_node_map_count(root), n);
        YeptrisNode first = yeptris_node_map_get(root, "k0", 2);
        ASSERT_NE(first, nullptr);
        EXPECT_EQ(value_of(first), "0");
        YeptrisNode last = yeptris_node_map_get(root, ("k" + std::to_string(n - 1)).c_str(),
                                                std::to_string(n - 1).size() + 1);
        ASSERT_NE(last, nullptr);
        EXPECT_EQ(value_of(last), std::to_string(n - 1));
        yeptris_document_free(doc);
    }
}

/* ---- pathological plain scalars / comments ---------------------------- */

TEST(Adversarial, PathologicalPlainScalarsAndComments) {
    /* colon/dash-soup plain scalar (1 MiB): accepted, content exact */
    {
        const size_t units = 100000;
        std::string y = "a: x";
        y.reserve(4 + units * 3 + 2);
        for (size_t i = 0; i < units; i++) {
            y += ":-x";
        }
        y += '\n';
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode v = yeptris_node_map_get(yeptris_document_root(doc, 0), "a", 1);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(value_of(v).size(), 1 + units * 3);
        yeptris_document_free(doc);
    }
    /* comment storm: 50000 comment lines then one key */
    {
        std::string y;
        for (int i = 0; i < 50000; i++) {
            y += "# comment line\n";
        }
        y += "a: 1\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        EXPECT_EQ(yeptris_node_map_count(root), 1u);
        EXPECT_EQ(value_of(yeptris_node_map_get(root, "a", 1)), "1");
        yeptris_document_free(doc);
    }
    /* folded multi-line plain scalar and a large literal block: 20000
     * continuation lines exceeds the old fixed 8192-line fold array and
     * is a valid document (registered as MEMORY before issue #2020) */
    {
        std::string y = "a: w\n";
        for (int i = 0; i < 20000; i++) {
            y += "  w\n";
        }
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode v = yeptris_node_map_get(yeptris_document_root(doc, 0), "a", 1);
        ASSERT_NE(v, nullptr);
        EXPECT_GT(value_of(v).size(), 40000u);
        yeptris_document_free(doc);
    }
    {
        std::string y = "a: |\n";
        for (int i = 0; i < 20000; i++) {
            y += "  xxxxx\n";
        }
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode v = yeptris_node_map_get(yeptris_document_root(doc, 0), "a", 1);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(value_of(v).size(), 120000u);
        yeptris_document_free(doc);
    }
    /* hyphen-run sequence lines and quotes inside plain scalars */
    {
        std::string y;
        for (int i = 0; i < 20000; i++) {
            y += "- - - - - x\n";
        }
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y.data(), y.size(), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode root = yeptris_document_root(doc, 0);
        ASSERT_NE(root, nullptr);
        ASSERT_EQ(yeptris_node_kind(root), YEPTRIS_NODE_SEQUENCE);
        EXPECT_EQ(yeptris_node_seq_count(root), 20000u);
        yeptris_document_free(doc);
    }
    {
        const char* y = "a: it's a \"test\" with 'quotes' and \\backslashes\\\n";
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse(y, strlen(y), &st);
        ASSERT_NE(doc, nullptr) << yeptris_last_error(nullptr, nullptr);
        EXPECT_EQ(st, YEPTRIS_OK);
        YeptrisNode v = yeptris_node_map_get(yeptris_document_root(doc, 0), "a", 1);
        ASSERT_NE(v, nullptr);
        EXPECT_NE(value_of(v).find("it's a \"test\""), std::string::npos);
        yeptris_document_free(doc);
    }
}
