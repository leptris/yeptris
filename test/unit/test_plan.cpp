// test_plan.cpp — the compiled plan walk (TODO.restructure/87 slice
// one, #293): spec compilation, the columnar walk over a strict tape,
// null/missing/mismatch handling, and the lenient tape's NUM records.
#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/plan.h>
#include <yeptris/tape.h>

namespace {

struct PlanGuard {
    yeptris_plan* p{};

    ~PlanGuard() {
        yeptris_plan_free(p);
    }

    void compile(const char* spec) {
        YeptrisStatus st = YEPTRIS_OK;
        p = yeptris_plan_compile(spec, strlen(spec), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << spec;
        ASSERT_NE(p, nullptr) << spec;
    }
};

struct TapeGuard {
    yeptris_json_tape t{};

    ~TapeGuard() {
        yeptris_tape_free(&t);
    }

    void parse(const char* doc) {
        ASSERT_EQ(yeptris_parse_json_tape(doc, strlen(doc), &t), YEPTRIS_OK) << doc;
    }
};

} // namespace

TEST(PlanWalk, SeqRootTypedColumns) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[
        {"name":"id","kind":"int"},
        {"name":"name","kind":"str"},
        {"name":"ok","kind":"bool"},
        {"name":"score","kind":"float"}]})");
    TapeGuard tape;
    tape.parse(R"([{"id":1,"name":"a","ok":true,"score":1.5},
                    {"id":2,"name":"b","ok":false,"score":2},
                    {"id":3,"name":"c"}])");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 3u);

    const int64_t* ids = yeptris_plan_result_ints(r, 0);
    ASSERT_NE(ids, nullptr);
    EXPECT_EQ(ids[0], 1);
    EXPECT_EQ(ids[1], 2);
    EXPECT_EQ(ids[2], 3);

    const uint32_t* offs = yeptris_plan_result_str_offs(r, 1);
    const uint32_t* lens = yeptris_plan_result_str_lens(r, 1);
    const uint8_t* nulls = yeptris_plan_result_nulls(r, 1);
    ASSERT_NE(offs, nullptr);
    EXPECT_EQ(std::string((const char*)tape.t._src + offs[0], lens[0]), "a");
    EXPECT_EQ(std::string((const char*)tape.t._src + offs[2], lens[2]), "c");
    EXPECT_EQ(nulls[0], 0);

    const int64_t* oks = yeptris_plan_result_ints(r, 2);
    EXPECT_EQ(oks[0], 1);
    EXPECT_EQ(oks[1], 0);
    EXPECT_EQ(yeptris_plan_result_nulls(r, 2)[2], 1); // missing leaf

    const double* scores = yeptris_plan_result_floats(r, 3);
    EXPECT_DOUBLE_EQ(scores[0], 1.5);
    EXPECT_DOUBLE_EQ(scores[1], 2.0); // int text into a float column
    EXPECT_EQ(yeptris_plan_result_nulls(r, 3)[2], 1);
    yeptris_plan_result_free(r);
}

TEST(PlanWalk, MapRootPathSelectsRows) {
    PlanGuard plan;
    plan.compile(R"({"kind":"map","path":"items","children":[
        {"name":"id","kind":"int"},{"name":"tag","kind":"str"}]})");
    TapeGuard tape;
    tape.parse(R"({"meta":{"skip":1},"items":[{"id":7,"tag":"x"}],"other":9})");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 1u);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[0], 7);
    const uint32_t* lens = yeptris_plan_result_str_lens(r, 1);
    const uint32_t* offs = yeptris_plan_result_str_offs(r, 1);
    EXPECT_EQ(std::string((const char*)tape.t._src + offs[0], lens[0]), "x");
    yeptris_plan_result_free(r);
}

TEST(PlanWalk, MapRootScalarMapLeafIsOneRow) {
    /* the single-record shape (yeptris-ruby#430): the path leaf is a
     * map of scalars — the container itself is ONE row */
    PlanGuard plan;
    plan.compile(R"({"kind":"map","path":["config","database"],"children":[
        {"name":"host","kind":"str"},{"name":"port","kind":"int"},
        {"name":"name","kind":"str"},{"name":"user","kind":"str"},
        {"name":"password","kind":"str"}]})");
    TapeGuard tape;
    tape.parse(R"({"config":{"database":{"host":"localhost","port":5432,
                    "name":"myapp","user":"admin","password":"secret"}}})");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 1u);
    const uint32_t* offs = yeptris_plan_result_str_offs(r, 0);
    const uint32_t* lens = yeptris_plan_result_str_lens(r, 0);
    ASSERT_NE(offs, nullptr);
    EXPECT_EQ(std::string((const char*)tape.t._src + offs[0], lens[0]), "localhost");
    EXPECT_EQ(yeptris_plan_result_ints(r, 1)[0], 5432);
    EXPECT_EQ(std::string((const char*)tape.t._src + yeptris_plan_result_str_offs(r, 2)[0],
                          yeptris_plan_result_str_lens(r, 2)[0]),
              "myapp");
    EXPECT_EQ(yeptris_plan_result_nulls(r, 0)[0], 0);
    EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[0], 0);
    EXPECT_EQ(yeptris_plan_result_nulls(r, 4)[0], 0);
    yeptris_plan_result_free(r);
}

TEST(PlanWalk, ScalarMapLeafMissingLeavesStayNull) {
    PlanGuard plan;
    plan.compile(R"({"kind":"map","path":"db","children":[
        {"name":"host","kind":"str"},{"name":"port","kind":"int"},
        {"name":"gone","kind":"str"}]})");
    TapeGuard tape;
    tape.parse(R"({"db":{"host":"h","port":null,"other":7}})");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 1u);
    EXPECT_EQ(yeptris_plan_result_nulls(r, 0)[0], 0);
    EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[0], 1); /* explicit null */
    EXPECT_EQ(yeptris_plan_result_nulls(r, 2)[0], 1); /* missing leaf */
    yeptris_plan_result_free(r);
}

TEST(PlanWalk, ScalarMapLeafNestedValueSkipsToItsClose) {
    /* a planned leaf holding a nested object stays null AND its
     * contents never fill later columns (the OPEN-skip used to walk
     * nested keys as row keys and derailed the record fill) */
    PlanGuard plan;
    plan.compile(R"({"kind":"map","path":"db","children":[
        {"name":"host","kind":"str"},{"name":"tls","kind":"int"},
        {"name":"port","kind":"int"}]})");
    TapeGuard tape;
    tape.parse(R"({"db":{"host":"h","tls":{"deep":9},"port":5432}})");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 1u);
    EXPECT_EQ(yeptris_plan_result_ints(r, 2)[0], 5432); /* the sibling after the nested map */
    EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[0], 1);   /* the nested object: null */
    yeptris_plan_result_free(r);
}

TEST(PlanWalk, RowLeafNestedValueDoesNotLeakNestedKeys) {
    /* the same CLOSE-skip on the rows-of-records form: a matched key
     * whose value is a nested map must not walk the nested keys as
     * row keys (the OPEN-skip used to leak the nested value into the
     * column AND derail the depth for every row after it) */
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[
        {"name":"id","kind":"int"},{"name":"deep","kind":"int"}]})");
    TapeGuard tape;
    tape.parse(R"([{"id":1,"deep":{"deep":9}},{"id":2,"deep":7}])");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 2u);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[0], 1);
    EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[0], 1); /* the nested "deep" does not leak */
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[1], 2);  /* the sibling row still fills */
    EXPECT_EQ(yeptris_plan_result_ints(r, 1)[1], 7);
    yeptris_plan_result_free(r);
}

TEST(PlanWalk, ScalarMapLeafEmptyContainerIsZeroRows) {
    PlanGuard plan;
    plan.compile(R"({"kind":"map","path":"db","children":[
        {"name":"host","kind":"str"}]})");
    TapeGuard tape;
    tape.parse(R"({"db":{}})");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 0u); /* empty: no record, no row */
    yeptris_plan_result_free(r);
}

TEST(PlanWalk, MapRootMappingValuesWinOverTheRecordForm) {
    /* a map-of-records keeps its shape even beside scalar siblings */
    PlanGuard plan;
    plan.compile(R"({"kind":"map","path":"items","children":[
        {"name":"id","kind":"int"}]})");
    TapeGuard tape;
    tape.parse(R"({"items":{"a":{"id":1},"b":2,"c":{"id":3}}})");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 2u); /* the mapping values only */
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[0], 1);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[1], 3);
    yeptris_plan_result_free(r);
}

TEST(PlanWalk, NullsAndUnknownLeaves) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[{"name":"v","kind":"int"}]})");
    TapeGuard tape;
    tape.parse(R"([{"v":null,"extra":[1,2]},{"v":5}])");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 2u);
    EXPECT_EQ(yeptris_plan_result_nulls(r, 0)[0], 1); // explicit null
    EXPECT_EQ(yeptris_plan_result_nulls(r, 0)[1], 0);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[1], 5);
    yeptris_plan_result_free(r);
}

TEST(PlanWalk, ShapeDisagreementIsAParseError) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[{"name":"id","kind":"int"}]})");
    TapeGuard tape; // scalar root: no rows container
    tape.parse("42");

    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_tape_plan_walk(&tape.t, plan.p, &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
}

TEST(PlanWalk, LenientTapeNumRecordsConvert) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[{"name":"n","kind":"int"}]})");
    yeptris_json_tape t;
    const char* doc = "[{\"n\":41},{\"n\":42}]";
    ASSERT_EQ(yeptris_parse_json_tape_lenient(doc, strlen(doc), &t), YEPTRIS_OK);
    yeptris_tape_columns(&t); /* item 07: the lenient columns are lazy */

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[0], 41);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[1], 42);
    yeptris_plan_result_free(r);
    yeptris_tape_free(&t);
}

/* The walk materializes the lenient tape's columns ITSELF (item 07) and
 * honors the materialization's verdict before any column read: a lazy
 * lenient tape walks with no explicit yeptris_tape_columns call, and the
 * verdict arm (nonzero = MEMORY, NULL result) stays reachable for a tape
 * shape the library does not build today. */
TEST(PlanWalk, LenientTapeMaterializesItsOwnColumns) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[{"name":"n","kind":"int"},
                                              {"name":"s","kind":"str"}]})");
    yeptris_json_tape t;
    const char* doc = "[{\"n\":7,\"s\":\"a\"},{\"n\":8,\"s\":\"b\"}]";
    ASSERT_EQ(yeptris_parse_json_tape_lenient(doc, strlen(doc), &t), YEPTRIS_OK);
    ASSERT_EQ(t._rec_primary, 1);
    ASSERT_EQ(t._cols_ready, 0); /* still lazy: the walk's own touch */

    YeptrisStatus st = YEPTRIS_ERROR_INTERNAL;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&t, plan.p, &st);
    EXPECT_EQ(t._cols_ready, 1); /* materialized by the walk */
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 2u);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[0], 7);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[1], 8);
    const uint32_t* soff = yeptris_plan_result_str_offs(r, 1);
    const uint32_t* slen = yeptris_plan_result_str_lens(r, 1);
    ASSERT_NE(soff, nullptr);
    ASSERT_NE(slen, nullptr);
    EXPECT_EQ(slen[0], 1u);
    EXPECT_EQ(doc[soff[0]], 'a'); /* the tape leg's spans point into the source */
    EXPECT_EQ(doc[soff[1]], 'b');
    EXPECT_EQ(yeptris_plan_result_strs(r, 1), nullptr); /* tape leg: offs/lens only */
    yeptris_plan_result_free(r);
    yeptris_tape_free(&t);
}

TEST(PlanWalk, SegmentedPathWalksNestedMaps) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","path":["data","items"],"children":[
        {"name":"id","kind":"int"},
        {"name":"score","kind":"float"}]})");
    TapeGuard tape;
    tape.parse(R"({"meta":{"v":2},"data":{"items":[
                    {"id":1,"score":0.5},{"id":2,"score":1.5}],
                    "other":[{"id":9}]}})");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 2);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[0], 1);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[1], 2);
    EXPECT_DOUBLE_EQ(yeptris_plan_result_floats(r, 1)[0], 0.5);
    EXPECT_DOUBLE_EQ(yeptris_plan_result_floats(r, 1)[1], 1.5);
    yeptris_plan_result_free(r);
}

TEST(PlanWalk, SegmentedPathMidSegmentScalarIsADisagreement) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","path":["data","items"],"children":[
        {"name":"id","kind":"int"}]})");
    TapeGuard tape;
    tape.parse(R"({"data":{"items":42}})");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(r, nullptr);
}

TEST(PlanWalk, SegmentedPathMissingSegmentIsADisagreement) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","path":["nope","items"],"children":[
        {"name":"id","kind":"int"}]})");
    TapeGuard tape;
    tape.parse(R"({"data":{"items":[{"id":1}]}})");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(r, nullptr);
}

TEST(PlanWalk, PathSegmentMustBeAString) {
    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan* p = yeptris_plan_compile(
        R"({"kind":"seq","path":[1,2],"children":[{"name":"a","kind":"int"}]})",
        strlen(R"({"kind":"seq","path":[1,2],"children":[{"name":"a","kind":"int"}]})"), &st);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    EXPECT_EQ(p, nullptr);
}

TEST(PlanWalk, MalformedSpecsAreRejected) {
    const char* bad[] = {
        "{}", // no kind/children
        R"({"kind":"zzz","children":[]})",
        R"({"kind":"seq","children":[{"name":"x"}]})", // no leaf kind
        R"({"kind":"seq","children":[{"name":"x","kind":"bogus"}]})",
        R"({"kind":"seq","children":[],"extra":1})", // unknown key
        "[1,2]",                                     // not a mapping
    };
    for (const char* s : bad) {
        YeptrisStatus st = YEPTRIS_OK;
        EXPECT_EQ(yeptris_plan_compile(s, strlen(s), &st), nullptr) << s;
        EXPECT_NE(st, YEPTRIS_OK) << s;
    }
}

// ---- the DOM leg (the YAML form): the same plan over yeptris_parse ----

namespace {

struct DocGuard {
    YeptrisDocument d{};

    ~DocGuard() {
        yeptris_document_free(d);
    }

    void parse(const char* doc) {
        YeptrisStatus st = YEPTRIS_OK;
        d = yeptris_parse(doc, strlen(doc), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << doc;
        ASSERT_NE(d, nullptr) << doc;
    }
};

} // namespace

TEST(PlanDomWalk, BlockYamlSeqRootTypedColumns) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[
        {"name":"id","kind":"int"},
        {"name":"name","kind":"str"},
        {"name":"ok","kind":"bool"},
        {"name":"score","kind":"float"}]})");
    DocGuard doc;
    doc.parse("- id: 1\n"
              "  name: one\n"
              "  ok: true\n"
              "  score: 1.5\n"
              "- id: 2\n"
              "  name: two\n"
              "  ok: false\n"
              "  score: 2\n"
              "- id: 3\n"
              "  name:\n");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_document_plan_walk(doc.d, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 3);
    const int64_t* ids = yeptris_plan_result_ints(r, 0);
    EXPECT_EQ(ids[0], 1);
    EXPECT_EQ(ids[1], 2);
    EXPECT_EQ(ids[2], 3);
    const yeptris_plan_str* names = yeptris_plan_result_strs(r, 1);
    ASSERT_NE(names, nullptr);
    EXPECT_EQ(std::string(names[0].p, names[0].len), "one");
    EXPECT_EQ(std::string(names[1].p, names[1].len), "two");
    const uint8_t* name_nulls = yeptris_plan_result_nulls(r, 1);
    EXPECT_EQ(name_nulls[2], 1); /* the missing name stays null */
    const int64_t* oks = yeptris_plan_result_ints(r, 2);
    EXPECT_EQ(oks[0], 1);
    EXPECT_EQ(oks[1], 0);
    EXPECT_EQ(yeptris_plan_result_nulls(r, 2)[2], 1);
    const double* scores = yeptris_plan_result_floats(r, 3);
    EXPECT_DOUBLE_EQ(scores[0], 1.5);
    EXPECT_DOUBLE_EQ(scores[1], 2.0); /* int text promotes into float */
    yeptris_plan_result_free(r);
}

TEST(PlanDomWalk, SegmentedPathOnBlockYaml) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","path":["data","items"],"children":[
        {"name":"id","kind":"int"}]})");
    DocGuard doc;
    doc.parse("data:\n"
              "  items:\n"
              "    - id: 1\n"
              "    - id: 2\n"
              "  other:\n"
              "    - id: 9\n");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_document_plan_walk(doc.d, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 2);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[0], 1);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[1], 2);
    yeptris_plan_result_free(r);
}

TEST(PlanDomWalk, MapRootYieldsMappingRows) {
    PlanGuard plan;
    plan.compile(R"({"kind":"map","path":"items","children":[
        {"name":"id","kind":"int"}]})");
    DocGuard doc;
    doc.parse("items:\n"
              "  first:\n"
              "    id: 1\n"
              "  second:\n"
              "    id: 2\n");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_document_plan_walk(doc.d, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 2);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[0], 1);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[1], 2);
    yeptris_plan_result_free(r);
}

TEST(PlanDomWalk, MapRootScalarMapLeafIsOneRow) {
    /* the single-record shape (yeptris-ruby#430) on the YAML leg */
    PlanGuard plan;
    plan.compile(R"({"kind":"map","path":["config","database"],"children":[
        {"name":"host","kind":"str"},{"name":"port","kind":"int"},
        {"name":"name","kind":"str"}]})");
    DocGuard doc;
    doc.parse("config:\n"
              "  database:\n"
              "    host: localhost\n"
              "    port: 5432\n"
              "    name: myapp\n");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_document_plan_walk(doc.d, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 1);
    const yeptris_plan_str* hosts = yeptris_plan_result_strs(r, 0);
    ASSERT_NE(hosts, nullptr);
    EXPECT_EQ(std::string(hosts[0].p, hosts[0].len), "localhost");
    EXPECT_EQ(yeptris_plan_result_ints(r, 1)[0], 5432);
    EXPECT_EQ(
        std::string(yeptris_plan_result_strs(r, 2)[0].p, yeptris_plan_result_strs(r, 2)[0].len),
        "myapp");
    EXPECT_EQ(yeptris_plan_result_nulls(r, 0)[0], 0);
    yeptris_plan_result_free(r);
}

TEST(PlanDomWalk, ScalarMapLeafNestedValueSkipsAndKeepsWalking) {
    PlanGuard plan;
    plan.compile(R"({"kind":"map","path":"db","children":[
        {"name":"host","kind":"str"},{"name":"tls","kind":"str"},
        {"name":"port","kind":"int"}]})");
    DocGuard doc;
    doc.parse("db:\n"
              "  host: h\n"
              "  tls:\n"
              "    enabled: true\n"
              "  port: 5432\n");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_document_plan_walk(doc.d, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 1);
    EXPECT_EQ(yeptris_plan_result_ints(r, 2)[0], 5432); /* the sibling after the nested map */
    EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[0], 1);   /* the nested mapping: null */
    yeptris_plan_result_free(r);
}

TEST(PlanDomWalk, ScalarMapLeafEmptyContainerIsZeroRows) {
    PlanGuard plan;
    plan.compile(R"({"kind":"map","path":"db","children":[
        {"name":"host","kind":"str"}]})");
    DocGuard doc;
    doc.parse("db: {}\n");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_document_plan_walk(doc.d, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 0);
    yeptris_plan_result_free(r);
}

TEST(PlanDomWalk, AliasesResolveAndNullsStayNull) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[
        {"name":"id","kind":"int"},
        {"name":"name","kind":"str"}]})");
    DocGuard doc;
    doc.parse("- &d\n"
              "  id: 99\n"
              "  name: base\n"
              "- *d\n"
              "- id: 2\n"
              "  name: ~\n");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_document_plan_walk(doc.d, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 3);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[0], 99);
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[1], 99); /* through the alias */
    EXPECT_EQ(yeptris_plan_result_ints(r, 0)[2], 2);
    EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[0], 0); /* "base" */
    EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[1], 0); /* the alias target's "base" */
    EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[2], 1); /* ~ stays null */
    yeptris_plan_result_free(r);
}

TEST(PlanDomWalk, TypeDisagreementLeavesNull) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[
        {"name":"id","kind":"int"},
        {"name":"name","kind":"str"}]})");
    DocGuard doc;
    doc.parse("- id: not-a-number\n"
              "  name: 123\n"); /* str value in an int column, int text in str */

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_document_plan_walk(doc.d, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r), 1);
    EXPECT_EQ(yeptris_plan_result_nulls(r, 0)[0], 1); /* int col, str text */
    EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[0], 0); /* str col takes any scalar */
    const yeptris_plan_str* names = yeptris_plan_result_strs(r, 1);
    EXPECT_EQ(std::string(names[0].p, names[0].len), "123");
    yeptris_plan_result_free(r);
}

TEST(PlanDomWalk, ShapeDisagreementIsAParseError) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[{"name":"id","kind":"int"}]})");
    DocGuard doc;
    doc.parse("a: 1\n");

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_document_plan_walk(doc.d, plan.p, &st);
    EXPECT_EQ(st, YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(r, nullptr);
}

TEST(PlanDomWalk, TapeLegStrsAccessorIsNull) {
    PlanGuard plan;
    plan.compile(R"({"kind":"seq","children":[{"name":"name","kind":"str"}]})");
    TapeGuard tape;
    tape.parse(R"([{"name":"a"}])");
    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_plan_result_strs(r, 0), nullptr); /* the tape leg rides offs/lens */
    yeptris_plan_result_free(r);
}

// ---- slice two (#1947): nested paths, list columns, defaults, bytes ----

namespace {

static std::string tape_str_at(const yeptris_json_tape& t, const yeptris_plan_result* r, size_t col,
                               size_t i) {
    const uint32_t* o = yeptris_plan_result_str_offs(r, col);
    const uint32_t* l = yeptris_plan_result_str_lens(r, col);
    EXPECT_NE(o, nullptr);
    EXPECT_NE(l, nullptr);
    return std::string((const char*)t._src + o[i], l[i]);
}

static std::string dom_str_at(const yeptris_plan_result* r, size_t col, size_t i) {
    const yeptris_plan_str* s = yeptris_plan_result_strs(r, col);
    EXPECT_NE(s, nullptr);
    return std::string(s[i].p ? s[i].p : "", s[i].len);
}

static std::string bytes_at(const yeptris_plan_result* r, size_t col, size_t i) {
    const yeptris_plan_str* s = yeptris_plan_result_bytes(r, col);
    EXPECT_NE(s, nullptr);
    return std::string(s[i].p ? s[i].p : "", s[i].len);
}

} // namespace

TEST(PlanNested, NestedLeafPathsTapeAndDom) {
    const char* spec = R"({"kind":"seq","children":[
        {"name":"id","kind":"int"},
        {"name":"city","path":"address.city","kind":"str"},
        {"name":"zip","path":["address","zip"],"kind":"int"},
        {"name":"first","path":"matrix[0]","kind":"int"},
        {"name":"last","path":"matrix[-1]","kind":"int"}]})";
    const char* doc = R"([
        {"id":1,"address":{"city":"Paris","zip":75001,"extra":{"deep":true}},"matrix":[10,20,30]},
        {"id":2,"address":42,"matrix":[]},
        {"id":3}])";
    PlanGuard plan;
    plan.compile(spec);
    TapeGuard tape;
    tape.parse(doc);
    DocGuard jdoc;
    jdoc.parse(doc); // strict JSON through yeptris_parse (the DOM leg)

    for (int leg = 0; leg < 2; leg++) {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = leg == 0 ? yeptris_tape_plan_walk(&tape.t, plan.p, &st)
                                          : yeptris_document_plan_walk(jdoc.d, plan.p, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(yeptris_plan_result_rows(r), 3u);
        const int64_t* ids = yeptris_plan_result_ints(r, 0);
        EXPECT_EQ(ids[0], 1);
        EXPECT_EQ(ids[1], 2);
        EXPECT_EQ(ids[2], 3);
        if (leg == 0) {
            EXPECT_EQ(tape_str_at(tape.t, r, 1, 0), "Paris");
        } else {
            EXPECT_EQ(dom_str_at(r, 1, 0), "Paris");
        }
        EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[0], 0);
        EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[1], 1); // scalar at an intermediate
        EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[2], 1); // missing intermediate
        EXPECT_EQ(yeptris_plan_result_ints(r, 2)[0], 75001);
        EXPECT_EQ(yeptris_plan_result_nulls(r, 2)[1], 1);
        EXPECT_EQ(yeptris_plan_result_ints(r, 3)[0], 10);
        EXPECT_EQ(yeptris_plan_result_ints(r, 4)[0], 30);
        EXPECT_EQ(yeptris_plan_result_nulls(r, 4)[1], 1); // empty sequence index
        yeptris_plan_result_free(r);
    }
    EXPECT_EQ(yeptris_plan_column_list(plan.p, 0), 0);
    EXPECT_EQ(yeptris_plan_column_list(plan.p, 1), 0);
    EXPECT_EQ(yeptris_plan_column_optional(plan.p, 1), 0);
}

TEST(PlanNested, ListColumnPathCollectsSequenceTapeAndDom) {
    const char* spec = R"({"kind":"seq","children":[
        {"name":"id","kind":"int"},
        {"name":"skus","path":"items[].sku","kind":"str"}]})";
    const char* doc = R"([
        {"id":1,"items":[{"sku":"a"},{"sku":"b"},{"other":1},{"sku":"c"}]},
        {"id":2,"items":[]},
        {"id":3},
        {"id":4,"items":{"sku":"x"}}])";
    PlanGuard plan;
    plan.compile(spec);
    TapeGuard tape;
    tape.parse(doc);
    DocGuard jdoc;
    jdoc.parse(doc);

    EXPECT_EQ(yeptris_plan_column_list(plan.p, 0), 0);
    EXPECT_EQ(yeptris_plan_column_list(plan.p, 1), 1);
    for (int leg = 0; leg < 2; leg++) {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = leg == 0 ? yeptris_tape_plan_walk(&tape.t, plan.p, &st)
                                          : yeptris_document_plan_walk(jdoc.d, plan.p, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(yeptris_plan_result_rows(r), 4u);
        const uint32_t* offs = yeptris_plan_result_seq_offs(r, 1);
        const uint32_t* lens = yeptris_plan_result_seq_lens(r, 1);
        ASSERT_NE(offs, nullptr);
        ASSERT_NE(lens, nullptr);
        EXPECT_EQ(yeptris_plan_result_seq_offs(r, 0), nullptr); // scalar col
        EXPECT_EQ(offs[0], 0u);
        EXPECT_EQ(lens[0], 3u);
        EXPECT_EQ(lens[1], 0u);
        EXPECT_EQ(lens[2], 0u);
        EXPECT_EQ(lens[3], 0u);
        const uint8_t* nulls = yeptris_plan_result_nulls(r, 1);
        EXPECT_EQ(nulls[0], 0);
        EXPECT_EQ(nulls[1], 0); // present empty sequence is not null
        EXPECT_EQ(nulls[2], 1);
        EXPECT_EQ(nulls[3], 1); // mapping is not a sequence
        for (uint32_t i = 0; i < 3; i++) {
            std::string s = leg == 0 ? tape_str_at(tape.t, r, 1, i) : dom_str_at(r, 1, i);
            EXPECT_EQ(s, i == 0 ? "a" : i == 1 ? "b" : "c");
        }
        yeptris_plan_result_free(r);
    }
}

TEST(PlanNested, ListColumnScalarAndNestedIteration) {
    const char* spec = R"({"kind":"seq","children":[
        {"name":"nums","path":"tags[]","kind":"int"},
        {"name":"ids","path":"groups[].members[].id","kind":"int"}]})";
    const char* doc = R"([
        {"tags":[1,2,3],"groups":[{"members":[{"id":10},{"id":11}]},{"members":[{"id":12}]}]},
        {"tags":["x",4],"groups":[]}])";
    PlanGuard plan;
    plan.compile(spec);
    TapeGuard tape;
    tape.parse(doc);
    DocGuard jdoc;
    jdoc.parse(doc);
    for (int leg = 0; leg < 2; leg++) {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = leg == 0 ? yeptris_tape_plan_walk(&tape.t, plan.p, &st)
                                          : yeptris_document_plan_walk(jdoc.d, plan.p, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(r, nullptr);
        const uint32_t* o0 = yeptris_plan_result_seq_offs(r, 0);
        const uint32_t* l0 = yeptris_plan_result_seq_lens(r, 0);
        EXPECT_EQ(l0[0], 3u);
        EXPECT_EQ(l0[1], 1u); // the non-int element is skipped
        const int64_t* n = yeptris_plan_result_ints(r, 0);
        EXPECT_EQ(n[o0[0] + 0], 1);
        EXPECT_EQ(n[o0[0] + 2], 3);
        EXPECT_EQ(n[o0[1] + 0], 4);
        const uint32_t* l1 = yeptris_plan_result_seq_lens(r, 1);
        EXPECT_EQ(l1[0], 3u);
        EXPECT_EQ(l1[1], 0u);
        const int64_t* ids = yeptris_plan_result_ints(r, 1);
        const uint32_t* o1 = yeptris_plan_result_seq_offs(r, 1);
        EXPECT_EQ(ids[o1[0] + 0], 10);
        EXPECT_EQ(ids[o1[0] + 2], 12);
        yeptris_plan_result_free(r);
    }
}

TEST(PlanNested, OptionalAndDefaultSlots) {
    const char* spec = R"({"kind":"seq","children":[
        {"name":"n","kind":"int","optional":true,"default":7},
        {"name":"f","kind":"float","default":1.5},
        {"name":"b","kind":"bool","default":true},
        {"name":"raw","kind":"bytes","default":"dflt"},
        {"name":"s","kind":"str"}]})";
    const char* doc = R"([
        {"n":1,"f":2.5,"b":false,"raw":"x","s":"ok"},
        {"n":null},
        {},
        {"n":"bad","b":0}])";
    PlanGuard plan;
    plan.compile(spec);
    TapeGuard tape;
    tape.parse(doc);
    DocGuard jdoc;
    jdoc.parse(doc);
    EXPECT_EQ(yeptris_plan_column_optional(plan.p, 0), 1);
    EXPECT_EQ(yeptris_plan_column_optional(plan.p, 1), 0);
    EXPECT_EQ(yeptris_plan_column_optional(plan.p, 99), -1);
    for (int leg = 0; leg < 2; leg++) {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = leg == 0 ? yeptris_tape_plan_walk(&tape.t, plan.p, &st)
                                          : yeptris_document_plan_walk(jdoc.d, plan.p, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(r, nullptr);
        const int64_t* n = yeptris_plan_result_ints(r, 0);
        EXPECT_EQ(n[0], 1);
        EXPECT_EQ(n[1], 7);                               // explicit null takes the default
        EXPECT_EQ(n[2], 7);                               // missing takes the default
        EXPECT_EQ(yeptris_plan_result_nulls(r, 0)[3], 1); // mistyped stays null
        const double* f = yeptris_plan_result_floats(r, 1);
        EXPECT_DOUBLE_EQ(f[0], 2.5);
        EXPECT_DOUBLE_EQ(f[1], 1.5);
        EXPECT_DOUBLE_EQ(f[2], 1.5);
        const int64_t* b = yeptris_plan_result_ints(r, 2);
        EXPECT_EQ(b[0], 0);
        EXPECT_EQ(b[1], 1);
        EXPECT_EQ(b[2], 1);
        EXPECT_EQ(yeptris_plan_result_nulls(r, 2)[3], 1); // int 0 is not a bool
        EXPECT_EQ(bytes_at(r, 3, 0), "x");
        EXPECT_EQ(bytes_at(r, 3, 1), "dflt");
        EXPECT_EQ(bytes_at(r, 3, 2), "dflt");
        EXPECT_EQ(bytes_at(r, 3, 3), "dflt");
        EXPECT_EQ(yeptris_plan_result_nulls(r, 4)[2], 1);
        yeptris_plan_result_free(r);
    }
}

TEST(PlanNested, StringDefaultIsRefusedAndListDefaultIsRefused) {
    const char* a = R"({"kind":"seq","children":[{"name":"s","kind":"str","default":"x"}]})";
    const char* b =
        R"({"kind":"seq","children":[{"name":"t","path":"tags[]","kind":"int","default":1}]})";
    YeptrisStatus st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_plan_compile(a, strlen(a), &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
    st = YEPTRIS_OK;
    EXPECT_EQ(yeptris_plan_compile(b, strlen(b), &st), nullptr);
    EXPECT_EQ(st, YEPTRIS_ERROR_ARG);
}

TEST(PlanNested, BytesLeafJsonEscapesAndYamlBinary) {
    /* JSON: tape unescape and DOM content bytes agree */
    const char* spec = R"({"kind":"seq","children":[
        {"name":"id","kind":"int"},{"name":"raw","kind":"bytes"}]})";
    PlanGuard plan;
    plan.compile(spec);
    const char* doc = R"([{"id":1,"raw":"he\nllo"},{"id":2,"raw":"aGVsbG8="},{"id":3,"raw":42}])";
    TapeGuard tape;
    tape.parse(doc);
    DocGuard jdoc;
    jdoc.parse(doc);
    for (int leg = 0; leg < 2; leg++) {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = leg == 0 ? yeptris_tape_plan_walk(&tape.t, plan.p, &st)
                                          : yeptris_document_plan_walk(jdoc.d, plan.p, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(yeptris_plan_result_kind(r, 1), YEP_PLAN_BYTES);
        EXPECT_EQ(bytes_at(r, 1, 0), "he\nllo");
        EXPECT_EQ(bytes_at(r, 1, 1), "aGVsbG8="); // a JSON string is literal bytes
        EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[2], 1);
        yeptris_plan_result_free(r);
    }

    /* YAML: !!binary is base64-decoded into the bytes lane */
    DocGuard yaml;
    yaml.parse("- id: 1\n  raw: !!binary \"aGVsbG8=\"\n- id: 2\n  raw: \"\\x41\\x42\"\n");
    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_document_plan_walk(yaml.d, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(bytes_at(r, 1, 0), "hello");
    EXPECT_EQ(bytes_at(r, 1, 1), "AB");
    EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[0], 0);
    yeptris_plan_result_free(r);
}

TEST(PlanNested, DottedRootPathAndBracketSegments) {
    const char* spec = R"({"kind":"seq","path":"a.b[]","children":[
        {"name":"c","kind":"int"},{"name":"d","path":"x.y","kind":"str"}]})";
    const char* doc = R"({"a":{"b":[{"c":1,"x":{"y":"p"}},{"c":2,"x":{"y":"q"}}]}})";
    PlanGuard plan;
    plan.compile(spec);
    TapeGuard tape;
    tape.parse(doc);
    DocGuard jdoc;
    jdoc.parse(doc);
    for (int leg = 0; leg < 2; leg++) {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = leg == 0 ? yeptris_tape_plan_walk(&tape.t, plan.p, &st)
                                          : yeptris_document_plan_walk(jdoc.d, plan.p, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(yeptris_plan_result_rows(r), 2u);
        EXPECT_EQ(yeptris_plan_result_ints(r, 0)[0], 1);
        EXPECT_EQ(yeptris_plan_result_ints(r, 0)[1], 2);
        if (leg == 0) {
            EXPECT_EQ(tape_str_at(tape.t, r, 1, 1), "q");
        } else {
            EXPECT_EQ(dom_str_at(r, 1, 1), "q");
        }
        yeptris_plan_result_free(r);
    }
    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan* p2 = yeptris_plan_compile(
        R"({"kind":"seq","path":["a","b[]"],"children":[{"name":"c","kind":"int"}]})",
        strlen(R"({"kind":"seq","path":["a","b[]"],"children":[{"name":"c","kind":"int"}]})"), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(p2, nullptr);
    yeptris_plan_result* r2 = yeptris_tape_plan_walk(&tape.t, p2, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r2, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r2), 2u);
    yeptris_plan_result_free(r2);
    yeptris_plan_free(p2);
}

TEST(PlanNested, MapRootNestedPathAndBracketIndexRoot) {
    const char* spec = R"({"kind":"map","path":"db.rows","children":[
        {"name":"host","path":"net.host","kind":"str"}]})";
    const char* doc = R"({"db":{"rows":{"a":{"net":{"host":"h1"}},"b":{"net":{"host":"h2"}}}}})";
    PlanGuard plan;
    plan.compile(spec);
    TapeGuard tape;
    tape.parse(doc);
    DocGuard jdoc;
    jdoc.parse(doc);
    for (int leg = 0; leg < 2; leg++) {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = leg == 0 ? yeptris_tape_plan_walk(&tape.t, plan.p, &st)
                                          : yeptris_document_plan_walk(jdoc.d, plan.p, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(yeptris_plan_result_rows(r), 2u);
        std::string a = leg == 0 ? tape_str_at(tape.t, r, 0, 0) : dom_str_at(r, 0, 0);
        EXPECT_EQ(a, "h1");
        yeptris_plan_result_free(r);
    }
    const char* spec2 = R"({"kind":"seq","path":"docs[1].rows","children":[
        {"name":"v","kind":"int"}]})";
    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan* p2 = yeptris_plan_compile(spec2, strlen(spec2), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(p2, nullptr);
    TapeGuard t2;
    t2.parse(R"({"docs":[{"rows":[{"v":0}]},{"rows":[{"v":9},{"v":10}]}]})");
    yeptris_plan_result* r2 = yeptris_tape_plan_walk(&t2.t, p2, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r2, nullptr);
    EXPECT_EQ(yeptris_plan_result_rows(r2), 2u);
    EXPECT_EQ(yeptris_plan_result_ints(r2, 0)[0], 9);
    yeptris_plan_result_free(r2);
    yeptris_plan_free(p2);
}

TEST(PlanNested, ListColumnCrossesSingleRecordMap) {
    /* the map single-record form with a list leaf */
    const char* spec = R"({"kind":"map","path":"cfg","children":[
        {"name":"tags","path":"tags[]","kind":"str"},{"name":"name","kind":"str"}]})";
    const char* doc = R"({"cfg":{"name":"n","tags":["x","y"]}})";
    PlanGuard plan;
    plan.compile(spec);
    TapeGuard tape;
    tape.parse(doc);
    DocGuard jdoc;
    jdoc.parse(doc);
    for (int leg = 0; leg < 2; leg++) {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = leg == 0 ? yeptris_tape_plan_walk(&tape.t, plan.p, &st)
                                          : yeptris_document_plan_walk(jdoc.d, plan.p, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(yeptris_plan_result_rows(r), 1u);
        EXPECT_EQ(yeptris_plan_result_seq_lens(r, 0)[0], 2u);
        std::string a = leg == 0 ? tape_str_at(tape.t, r, 0, 1) : dom_str_at(r, 0, 1);
        EXPECT_EQ(a, "y");
        yeptris_plan_result_free(r);
    }
}

/* ---- zero-copy decoded string views (#2022) --------------------------- */

namespace {

struct JDocGuard {
    YeptrisDocument d{};

    ~JDocGuard() {
        yeptris_document_free(d);
    }

    void parse(const char* doc) {
        YeptrisStatus st = YEPTRIS_OK;
        d = yeptris_parse_json(doc, strlen(doc), &st);
        ASSERT_EQ(st, YEPTRIS_OK) << doc;
        ASSERT_NE(d, nullptr) << doc;
    }
};

} // namespace

TEST(PlanStrView, DecodedBytesAgreeOnBothLegs) {
    const char* spec = R"({"kind":"seq","children":[
        {"name":"id","kind":"int"},{"name":"s","kind":"str"}]})";
    const char* doc =
        R"([{"id":1,"s":"a\nb\tc\\d"},{"id":2,"s":"plain"},{"id":3,"s":""},{"id":4,"s":null}])";
    const std::string decoded0 = "a\nb\tc\\d";
    PlanGuard plan;
    plan.compile(spec);
    TapeGuard tape;
    tape.parse(doc);
    JDocGuard jdoc;
    jdoc.parse(doc);

    for (int leg = 0; leg < 2; leg++) {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = leg == 0 ? yeptris_tape_plan_walk(&tape.t, plan.p, &st)
                                          : yeptris_document_plan_walk(jdoc.d, plan.p, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(r, nullptr);
        ASSERT_EQ(yeptris_plan_result_rows(r), 4u);
        EXPECT_EQ(yeptris_plan_result_kind(r, 1), YEP_PLAN_STR);
        EXPECT_EQ(yeptris_plan_result_nulls(r, 1)[3], 1);

        YeptrisStringView v{};
        ASSERT_EQ(yeptris_plan_result_str_view(r, 1, 0, &v), YEPTRIS_OK);
        EXPECT_EQ(std::string(v.p, v.len), decoded0);
        if (leg == 0) {
            /* escaped: decoded into the view's own heap buffer */
            EXPECT_EQ(v.owned, 1);
            const uint32_t* offs = yeptris_plan_result_str_offs(r, 1);
            const uint32_t* lens = yeptris_plan_result_str_lens(r, 1);
            /* the raw span still carries the escape sequences (10 raw
             * bytes for 7 decoded ones) */
            EXPECT_EQ(lens[0], 10u);
            EXPECT_NE(lens[0], (uint32_t)decoded0.size());
            EXPECT_EQ(std::string((const char*)tape.t._src + offs[0], lens[0]), "a\\nb\\tc\\\\d");
        } else {
            EXPECT_EQ(v.owned, 0); /* the document's own decoded scalar */
            const yeptris_plan_str* views = yeptris_plan_result_strs(r, 1);
            ASSERT_NE(views, nullptr);
            EXPECT_EQ(v.p, views[0].p);
            EXPECT_EQ(v.len, views[0].len);
        }
        yeptris_string_view_free(&v);

        /* unescaped: borrowed zero-copy on BOTH legs */
        ASSERT_EQ(yeptris_plan_result_str_view(r, 1, 1, &v), YEPTRIS_OK);
        EXPECT_EQ(v.owned, 0);
        EXPECT_EQ(std::string(v.p, v.len), "plain");
        if (leg == 0) {
            const char* src = (const char*)tape.t._src;
            const uint32_t* offs = yeptris_plan_result_str_offs(r, 1);
            EXPECT_EQ(v.p, src + offs[1]);
        }
        yeptris_string_view_free(&v);

        /* empty string: p NULL, len 0, borrowed */
        ASSERT_EQ(yeptris_plan_result_str_view(r, 1, 2, &v), YEPTRIS_OK);
        EXPECT_EQ(v.p, nullptr);
        EXPECT_EQ(v.len, 0u);
        EXPECT_EQ(v.owned, 0);

        /* a null slot answers the empty borrowed view (nulls bitmap
         * tells it from the empty string) */
        ASSERT_EQ(yeptris_plan_result_str_view(r, 1, 3, &v), YEPTRIS_OK);
        EXPECT_EQ(v.p, nullptr);
        EXPECT_EQ(v.len, 0u);
        EXPECT_EQ(v.owned, 0);
        yeptris_plan_result_free(r);
    }
}

TEST(PlanStrView, ListColumnEntriesDecodePerEntry) {
    const char* spec = R"({"kind":"seq","children":[
        {"name":"tags","path":"tags[]","kind":"str"}]})";
    const char* doc = R"([{"tags":["x\ty","z"]},{"tags":[]},{"tags":["\u00e9"]}])";
    PlanGuard plan;
    plan.compile(spec);
    TapeGuard tape;
    tape.parse(doc);
    JDocGuard jdoc;
    jdoc.parse(doc);

    for (int leg = 0; leg < 2; leg++) {
        YeptrisStatus st = YEPTRIS_OK;
        yeptris_plan_result* r = leg == 0 ? yeptris_tape_plan_walk(&tape.t, plan.p, &st)
                                          : yeptris_document_plan_walk(jdoc.d, plan.p, &st);
        ASSERT_EQ(st, YEPTRIS_OK);
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(yeptris_plan_result_rows(r), 3u);
        const uint32_t* so = yeptris_plan_result_seq_offs(r, 0);
        const uint32_t* sl = yeptris_plan_result_seq_lens(r, 0);
        ASSERT_NE(so, nullptr);
        ASSERT_NE(sl, nullptr);
        EXPECT_EQ(so[0], 0u);
        EXPECT_EQ(sl[0], 2u);
        EXPECT_EQ(so[1], 2u);
        EXPECT_EQ(sl[1], 0u);
        EXPECT_EQ(so[2], 2u);
        EXPECT_EQ(sl[2], 1u);

        YeptrisStringView v{};
        ASSERT_EQ(yeptris_plan_result_str_view(r, 0, so[0], &v), YEPTRIS_OK);
        EXPECT_EQ(std::string(v.p, v.len), "x\ty");
        EXPECT_EQ(v.owned, leg == 0 ? 1 : 0);
        yeptris_string_view_free(&v);

        ASSERT_EQ(yeptris_plan_result_str_view(r, 0, so[0] + 1, &v), YEPTRIS_OK);
        EXPECT_EQ(v.owned, 0);
        EXPECT_EQ(std::string(v.p, v.len), "z");
        yeptris_string_view_free(&v);

        ASSERT_EQ(yeptris_plan_result_str_view(r, 0, so[2], &v), YEPTRIS_OK);
        EXPECT_EQ(std::string(v.p, v.len), "\xC3\xA9");
        EXPECT_EQ(v.owned, leg == 0 ? 1 : 0);
        yeptris_string_view_free(&v);
        yeptris_plan_result_free(r);
    }
}

TEST(PlanStrView, ArgContract) {
    const char* spec = R"({"kind":"seq","children":[
        {"name":"id","kind":"int"},{"name":"s","kind":"str"}]})";
    const char* doc = R"([{"id":1,"s":"x"}])";
    PlanGuard plan;
    plan.compile(spec);
    TapeGuard tape;
    tape.parse(doc);
    YeptrisStatus st = YEPTRIS_OK;
    yeptris_plan_result* r = yeptris_tape_plan_walk(&tape.t, plan.p, &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(r, nullptr);

    YeptrisStringView v{};
    memset(&v, 0xAB, sizeof(v));
    EXPECT_EQ(yeptris_plan_result_str_view(nullptr, 0, 0, &v), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(v.p, nullptr);
    EXPECT_EQ(v.len, 0u);
    EXPECT_EQ(yeptris_plan_result_str_view(r, 0, 0, &v), YEPTRIS_ERROR_ARG); /* int column */
    EXPECT_EQ(yeptris_plan_result_str_view(r, 2, 0, &v), YEPTRIS_ERROR_ARG); /* col range */
    EXPECT_EQ(yeptris_plan_result_str_view(r, 1, 1, &v), YEPTRIS_ERROR_ARG); /* entry range */
    EXPECT_EQ(yeptris_plan_result_str_view(r, 1, 0, nullptr), YEPTRIS_ERROR_ARG);
    ASSERT_EQ(yeptris_plan_result_str_view(r, 1, 0, &v), YEPTRIS_OK);
    EXPECT_EQ(v.owned, 0);
    yeptris_string_view_free(&v); /* borrowed: no-op */
    yeptris_plan_result_free(r);
    yeptris_plan_result_free(nullptr);
}
