/* test_drain_agree.cpp — the record drain and both value drains answer
 * one tag for every untagged plain scalar (issue #1907).
 *
 * The 1.1 float regexp (yaml.org/type/float.html) requires a signed
 * exponent; the 1.2 core regexp (spec 10.3.2) makes the sign optional.
 * A JSON-shaped document used to take the value drain's direct builder
 * with the core resolver installed by default, so `[1e3]` was FLOAT on
 * the columnar drain and STR on the recorder under 11_COMPAT.
 */

#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include <yeptris.h>
#include <yeptris/values.h>

namespace {

struct Scalar {
    uint8_t tag;
    uint8_t kind; /* 0 on the recorder, which carries a tag only */
};

struct Drains {
    int st;
    int n;
    Scalar rec[8];
    Scalar val[8];
    Scalar col[8];
};

int is_value(uint8_t kind) {
    return kind == YEP_V_NULL || kind == YEP_V_BOOL || kind == YEP_V_INT || kind == YEP_V_FLOAT ||
           kind == YEP_V_STR || kind == YEP_V_TIMESTAMP;
}

Drains drain_all(const char* s, YeptrisSchema schema) {
    Drains d;
    memset(&d, 0, sizeof(d));
    YeptrisRecorder rec = yeptris_recorder_new_ex(schema);
    if (rec == nullptr) {
        d.st = -1;
        return d;
    }
    YeptrisStatus st = yeptris_recorder_feed(rec, s, strlen(s), 1);
    if (st != YEPTRIS_OK) {
        yeptris_recorder_free(rec);
        d.st = (int)st;
        return d;
    }
    size_t n = 0;
    const YeptrisEventRecord* rs = yeptris_recorder_records(rec, &n);
    for (size_t i = 0; i < n && d.n < 8; i++) {
        if (rs[i].type == YEPTRIS_EV_SCALAR) {
            d.rec[d.n].tag = rs[i].tag_id;
            d.n++;
        }
    }
    int nrec = d.n;
    yeptris_recorder_free(rec);

    YeptrisValue* vals = nullptr;
    size_t vn = 0;
    char* arena = nullptr;
    size_t alen = 0;
    st = yeptris_value_drain(s, strlen(s), schema, &vals, &vn, &arena, &alen);
    if (st != YEPTRIS_OK) {
        d.st = (int)st;
        return d;
    }
    int nv = 0;
    for (size_t i = 0; i < vn && nv < 8; i++) {
        if (!is_value(vals[i].kind)) {
            continue;
        }
        d.val[nv].tag = vals[i].tag_id;
        d.val[nv].kind = vals[i].kind;
        nv++;
    }
    yeptris_value_free(vals, arena);

    YeptrisValueColumns cols;
    memset(&cols, 0, sizeof(cols));
    st = yeptris_value_drain_columns(s, strlen(s), schema, &cols);
    if (st != YEPTRIS_OK) {
        d.st = (int)st;
        return d;
    }
    int nc = 0;
    for (size_t i = 0; i < cols.count && nc < 8; i++) {
        if (!is_value(cols.kinds[i])) {
            continue;
        }
        d.col[nc].tag = cols.tags[i];
        d.col[nc].kind = cols.kinds[i];
        nc++;
    }
    yeptris_value_free_columns(&cols);
    if (nrec != nv || nv != nc) {
        d.st = -2;
    }
    return d;
}

void expect_agree(const char* s, YeptrisSchema schema, int which, uint8_t want) {
    Drains d = drain_all(s, schema);
    ASSERT_EQ(d.st, 0) << s;
    ASSERT_GT(d.n, which) << s;
    EXPECT_EQ(d.rec[which].tag, want) << s;
    EXPECT_EQ(d.val[which].tag, want) << s;
    EXPECT_EQ(d.col[which].tag, want) << s;
    EXPECT_EQ(d.val[which].kind, d.col[which].kind) << s;
}

/* Positions: flow item, flow key, flow value, block item, block key,
 * block value. The subject is always the first scalar except flow/block
 * values, where a literal key precedes it. */
void expect_positions(const char* word, YeptrisSchema schema, uint8_t want) {
    std::string flow_item = std::string("[") + word + "]";
    std::string flow_key = std::string("{") + word + ": 1}";
    std::string flow_val = std::string("{k: ") + word + "}";
    std::string block_item = std::string("- ") + word + "\n";
    std::string block_key = std::string(word) + ": 1\n";
    std::string block_val = std::string("k: ") + word + "\n";
    expect_agree(flow_item.c_str(), schema, 0, want);
    expect_agree(flow_key.c_str(), schema, 0, want);
    expect_agree(flow_val.c_str(), schema, 1, want);
    expect_agree(block_item.c_str(), schema, 0, want);
    expect_agree(block_key.c_str(), schema, 0, want);
    expect_agree(block_val.c_str(), schema, 1, want);
}

} // namespace

TEST(DrainAgree, UnsignedExponentIsStringUnder11Compat) {
    /* yaml.org/type/float.html: ([eE][-+][0-9]+)? — the sign is required.
     * Spec 10.3.2 makes it optional, so 12_CORE stays FLOAT. */
    const char* words[] = {"1e3", "1.5e3", "1e+3", "1e-3", "1.5E3", "1E3", "0.4e66"};
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        expect_positions(words[i], YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_TAG_STR);
        /* 1e+3 / 1e-3 have no dot: 1.1 still a string (the regexp requires
         * a dot). 1.2 core accepts a digit run plus an exponent. */
        uint8_t core = YEPTRIS_TAG_FLOAT;
        expect_positions(words[i], YEPTRIS_SCHEMA_12_CORE, core);
    }
}

TEST(DrainAgree, SignedExponentControlsStayFloat) {
    const char* words[] = {"1.5e+3", "1.5e-3", "1.5E+03", ".5e+1"};
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        expect_positions(words[i], YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_TAG_FLOAT);
        expect_positions(words[i], YEPTRIS_SCHEMA_12_CORE, YEPTRIS_TAG_FLOAT);
    }
}

TEST(DrainAgree, ResolverTableAgreesAcrossDrains) {
    struct Row {
        const char* word;
        uint8_t compat;
        uint8_t core;
    };
    const Row rows[] = {
        {"0", YEPTRIS_TAG_INT, YEPTRIS_TAG_INT},
        {"42", YEPTRIS_TAG_INT, YEPTRIS_TAG_INT},
        {"-7", YEPTRIS_TAG_INT, YEPTRIS_TAG_INT},
        {"1.5", YEPTRIS_TAG_FLOAT, YEPTRIS_TAG_FLOAT},
        {".5", YEPTRIS_TAG_FLOAT, YEPTRIS_TAG_FLOAT},
        {"true", YEPTRIS_TAG_BOOL, YEPTRIS_TAG_BOOL},
        {"false", YEPTRIS_TAG_BOOL, YEPTRIS_TAG_BOOL},
        {"yes", YEPTRIS_TAG_BOOL, YEPTRIS_TAG_STR},
        {"null", YEPTRIS_TAG_NULL, YEPTRIS_TAG_NULL},
        {"~", YEPTRIS_TAG_NULL, YEPTRIS_TAG_NULL},
        {".inf", YEPTRIS_TAG_FLOAT, YEPTRIS_TAG_FLOAT},
        {".nan", YEPTRIS_TAG_FLOAT, YEPTRIS_TAG_FLOAT},
        {"hello", YEPTRIS_TAG_STR, YEPTRIS_TAG_STR},
        {"1_000", YEPTRIS_TAG_INT, YEPTRIS_TAG_STR},
    };
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        expect_positions(rows[i].word, YEPTRIS_SCHEMA_11_COMPAT, rows[i].compat);
        expect_positions(rows[i].word, YEPTRIS_SCHEMA_12_CORE, rows[i].core);
    }
}

TEST(DrainAgree, ExtremeUnsignedExponentStaysText) {
    std::string word = "0.4e";
    word.append(120, '0');
    word.push_back('1');
    expect_positions(word.c_str(), YEPTRIS_SCHEMA_11_COMPAT, YEPTRIS_TAG_STR);
    expect_positions(word.c_str(), YEPTRIS_SCHEMA_12_CORE, YEPTRIS_TAG_FLOAT);
}
