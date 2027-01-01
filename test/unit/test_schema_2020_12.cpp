// test_schema_2020_12.cpp — the JSON Schema 2020-12 conformance faces (issue
// #2021): the DOCUMENT instance face (an already-parsed tree), the
// CBOR instance face (the binary JSON data model), the compiled
// keyword plan's observable laws (first-occurrence-wins keyword reads,
// vocabulary resolution), and the streaming/early-fail face's
// verdict parity with the eager route.
#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include <yeptris/cbor.h>
#include <yeptris/dom.h>
#include <yeptris/json.h>
#include <yeptris/parse.h>
#include <yeptris/validate.h>

namespace {

yeptris_schema* compile_schema(const char* json) {
    yeptris_schema* s = yeptris_schema_compile(json, strlen(json));
    EXPECT_NE(s, nullptr) << "schema must compile: " << json;
    return s;
}

YeptrisDocument parse_yaml(const char* src) {
    YeptrisParseOptions po;
    memset(&po, 0, sizeof po);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_ex(src, strlen(src), &po, &st);
    EXPECT_EQ(st, YEPTRIS_OK) << src;
    return d;
}

std::string cbor_of(const char* json) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d = yeptris_parse_json(json, strlen(json), &st);
    EXPECT_EQ(st, YEPTRIS_OK) << json;
    EXPECT_NE(d, nullptr);
    size_t n = 0;
    void* bytes = yeptris_cbor_encode(d, 0, &n);
    EXPECT_NE(bytes, nullptr);
    std::string out(static_cast<const char*>(bytes), n);
    free(bytes);
    yeptris_document_free(d);
    return out;
}

} // namespace

// ---- the document instance face -------------------------------------------

TEST(SchemaDocumentFace, ValidatesParsedDocuments) {
    yeptris_schema* s =
        compile_schema(R"({"type":"object","properties":{"a":{"type":"integer","minimum":3}},)"
                       R"("required":["a"],"additionalProperties":false})");
    ASSERT_NE(s, nullptr);

    YeptrisDocument ok = parse_yaml("{\"a\": 7}");
    ASSERT_NE(ok, nullptr);
    yeptris_validate_report* r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_document(s, ok, &r), YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_validate_report_count(r), (size_t)0);
    yeptris_validate_report_free(r);

    /* the same tree validates twice with the same verdict (pure reader) */
    r = nullptr;
    EXPECT_EQ(yeptris_schema_validate_document(s, ok, &r), YEPTRIS_OK);
    EXPECT_EQ(yeptris_validate_report_count(r), (size_t)0);
    yeptris_validate_report_free(r);
    yeptris_document_free(ok);

    /* YAML block instance: a below the minimum and an extra property */
    YeptrisDocument bad = parse_yaml("a: 1\nb: 2\n");
    ASSERT_NE(bad, nullptr);
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_document(s, bad, &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)2);
    const yeptris_diagnostic* d0 = yeptris_validate_report_at(r, 0);
    ASSERT_NE(d0, nullptr);
    EXPECT_EQ(d0->code, (uint32_t)YEPTRIS_DIAG_MINIMUM);
    EXPECT_STREQ(d0->path, "/a");
    const yeptris_diagnostic* d1 = yeptris_validate_report_at(r, 1);
    ASSERT_NE(d1, nullptr);
    EXPECT_EQ(d1->code, (uint32_t)YEPTRIS_DIAG_ADDITIONAL_PROPERTY);
    /* an additional-property miss sits at the OBJECT's pointer (the key
     * is named in the detail) */
    EXPECT_STREQ(d1->path, "");
    EXPECT_NE(strstr(d1->detail, "\"b\""), nullptr);
    /* the report borrows nothing from the document: it outlives it */
    yeptris_document_free(bad);
    EXPECT_EQ(yeptris_validate_report_count(r), (size_t)2);
    yeptris_validate_report_free(r);
    yeptris_schema_free(s);
}

TEST(SchemaDocumentFace, StreamsAttributeTheirDocument) {
    yeptris_schema* s = compile_schema(R"({"type":"integer"})");
    ASSERT_NE(s, nullptr);
    YeptrisDocument doc = parse_yaml("1\n---\n\"x\"\n");
    ASSERT_NE(doc, nullptr);
    yeptris_validate_report* r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_document(s, doc, &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    const yeptris_diagnostic* d = yeptris_validate_report_at(r, 0);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->code, (uint32_t)YEPTRIS_DIAG_TYPE);
    EXPECT_STREQ(d->path, "/1");
    yeptris_validate_report_free(r);
    yeptris_document_free(doc);
    yeptris_schema_free(s);
}

TEST(SchemaDocumentFace, NullAndArgGates) {
    yeptris_schema* s = compile_schema(R"({"type":"integer"})");
    ASSERT_NE(s, nullptr);
    yeptris_validate_report* r = nullptr;

    /* a NULL / empty document is the empty stream: valid, empty report */
    ASSERT_EQ(yeptris_schema_validate_document(s, NULL, &r), YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_validate_report_count(r), (size_t)0);
    yeptris_validate_report_free(r);

    YeptrisDocument doc = parse_yaml("1\n");
    ASSERT_NE(doc, nullptr);
    r = nullptr;
    EXPECT_EQ(yeptris_schema_validate_document(NULL, doc, &r), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(r, nullptr);
    EXPECT_EQ(yeptris_schema_validate_document(s, doc, NULL), YEPTRIS_ERROR_ARG);
    yeptris_document_free(doc);
    yeptris_schema_free(s);
}

// ---- the compiled keyword plan's laws -------------------------------------

TEST(SchemaKeywordPlan, FirstOccurrenceWins) {
    /* duplicate keyword keys: the plan keeps kw_get's first-occurrence
     * law — "type" reads "string", the later "integer" is invisible */
    yeptris_schema* s = compile_schema(R"({"type":"string","type":"integer"})");
    ASSERT_NE(s, nullptr);
    yeptris_validate_report* r = nullptr;
    EXPECT_EQ(yeptris_schema_validate(s, "\"x\"", 3, &r), YEPTRIS_OK);
    yeptris_validate_report_free(r);
    r = nullptr;
    EXPECT_EQ(yeptris_schema_validate(s, "7", 1, &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    EXPECT_EQ(yeptris_validate_report_at(r, 0)->code, (uint32_t)YEPTRIS_DIAG_TYPE);
    yeptris_validate_report_free(r);
    yeptris_schema_free(s);
}

TEST(SchemaKeywordPlan, CompiledSchemaIsShareable) {
    /* one compiled handle, many instance streams: the plan is a pure
     * reader (compile once, validate many) */
    yeptris_schema* s = compile_schema(
        R"({"$defs":{"n":{"type":"integer","minimum":0}},"type":"array","items":{"$ref":"#/$defs/n"}})");
    ASSERT_NE(s, nullptr);
    for (int i = 0; i < 3; i++) {
        yeptris_validate_report* r = nullptr;
        ASSERT_EQ(yeptris_schema_validate(s, "[1, 2, 3]", 9, &r), YEPTRIS_OK);
        yeptris_validate_report_free(r);
        r = nullptr;
        ASSERT_EQ(yeptris_schema_validate(s, "[1, -2]", 7, &r), YEPTRIS_ERROR_SCHEMA);
        ASSERT_NE(r, nullptr);
        ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
        EXPECT_STREQ(yeptris_validate_report_at(r, 0)->path, "/1");
        yeptris_validate_report_free(r);
    }
    yeptris_schema_free(s);
}

// ---- the CBOR instance face ------------------------------------------------

#ifdef YEPTRIS_WITH_CBOR
TEST(SchemaCborFace, ValidatesCborInstances) {
    yeptris_schema* s = compile_schema(
        R"({"type":"object","properties":{"n":{"type":"integer","minimum":1},)"
        R"("s":{"type":"string"}},"required":["n","s"],"additionalProperties":false})");
    ASSERT_NE(s, nullptr);

    std::string ok = cbor_of(R"({"n":5,"s":"hi"})");
    yeptris_validate_report* r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_cbor(s, ok.data(), ok.size(), 0, &r), YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_validate_report_count(r), (size_t)0);
    yeptris_validate_report_free(r);

    std::string bad = cbor_of(R"({"n":0,"s":"hi"})");
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_cbor(s, bad.data(), bad.size(), 0, &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    const yeptris_diagnostic* d = yeptris_validate_report_at(r, 0);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->code, (uint32_t)YEPTRIS_DIAG_MINIMUM);
    EXPECT_STREQ(d->path, "/n");
    /* a binary buffer has no lines: line/col are 0, offset is a byte */
    EXPECT_EQ(d->line, (uint32_t)0);
    EXPECT_EQ(d->col, (uint32_t)0);
    yeptris_validate_report_free(r);

    std::string missing = cbor_of(R"({"n":5})");
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_cbor(s, missing.data(), missing.size(), 0, &r),
              YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    EXPECT_EQ(yeptris_validate_report_at(r, 0)->code, (uint32_t)YEPTRIS_DIAG_REQUIRED);
    EXPECT_STREQ(yeptris_validate_report_at(r, 0)->path, "/s");
    yeptris_validate_report_free(r);
    yeptris_schema_free(s);
}

TEST(SchemaCborFace, DecodeGatesAndStrictProfile) {
    yeptris_schema* s = compile_schema(R"({"type":"integer"})");
    ASSERT_NE(s, nullptr);
    yeptris_validate_report* r = nullptr;

    /* non-minimal integer 1 (0x18 0x01): accepted by the default decode,
     * rejected under the deterministic input profile */
    const unsigned char nonmin[] = {0x18, 0x01};
    ASSERT_EQ(yeptris_schema_validate_cbor(s, nonmin, sizeof nonmin, 0, &r), YEPTRIS_OK);
    yeptris_validate_report_free(r);
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_cbor(s, nonmin, sizeof nonmin, YEPTRIS_CBOR_STRICT, &r),
              YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(r, nullptr);

    /* truncated item: the decode's parse failure, no report */
    const unsigned char trunc[] = {0xa1};
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_cbor(s, trunc, sizeof trunc, 0, &r), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(r, nullptr);

    /* trailing bytes after the one item: parse failure */
    const unsigned char trail[] = {0x01, 0x02};
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_cbor(s, trail, sizeof trail, 0, &r), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(r, nullptr);

    /* argument gates */
    const unsigned char one[] = {0x01};
    r = nullptr;
    EXPECT_EQ(yeptris_schema_validate_cbor(NULL, one, sizeof one, 0, &r), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_schema_validate_cbor(s, NULL, 1, 0, &r), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_schema_validate_cbor(s, one, sizeof one, 0, NULL), YEPTRIS_ERROR_ARG);
    yeptris_schema_free(s);
}

TEST(SchemaCborFace, CborMapsValidateAsObjects) {
    /* the CBOR decode builds the same JSON data model: an array of
     * objects with a $ref'd item schema validates identically */
    yeptris_schema* s =
        compile_schema(R"({"$defs":{"item":{"type":"object","properties":{"id":{"type":"integer",)"
                       R"("minimum":1}},"required":["id"],"additionalProperties":false}},)"
                       R"("type":"array","items":{"$ref":"#/$defs/item"},"minItems":1})");
    ASSERT_NE(s, nullptr);
    std::string ok = cbor_of(R"([{"id":1},{"id":2}])");
    yeptris_validate_report* r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_cbor(s, ok.data(), ok.size(), 0, &r), YEPTRIS_OK);
    yeptris_validate_report_free(r);
    std::string bad = cbor_of(R"([{"id":1},{"id":0,"x":true}])");
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_cbor(s, bad.data(), bad.size(), 0, &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)2);
    EXPECT_STREQ(yeptris_validate_report_at(r, 0)->path, "/1/id");
    EXPECT_STREQ(yeptris_validate_report_at(r, 1)->path, "/1");
    EXPECT_NE(strstr(yeptris_validate_report_at(r, 1)->detail, "\"x\""), nullptr);
    yeptris_validate_report_free(r);
    yeptris_schema_free(s);
}
#endif /* YEPTRIS_WITH_CBOR */

// ---- the streaming / early-fail face ----------------------------------------

TEST(SchemaStreamFace, StreamabilityClassification) {
    struct Case {
        const char* schema;
        int expect;
    } cases[] = {
        // the deterministic subset: streamable
        {R"({"type":"object","properties":{"a":{"type":"integer"}},"required":["a"],)"
         R"("additionalProperties":false})",
         1},
        {R"({"type":"array","items":{"$ref":"#/$defs/n"},"$defs":{"n":{"type":"integer",)"
         R"("minimum":0}}})",
         1},
        {R"({"allOf":[{"type":"object"},{"required":["a"]}]})", 1},
        {R"({"type":"string","enum":["a","b"]})", 1},
        {R"({"type":"string","pattern":"^x+$"})", 1},
        {R"({"properties":{"a":{"type":"integer"}},"properties":{"a":{"type":"string"}}})", 1},
        {R"({"type":"object","properties":{"child":{"$ref":"#"}}})", 1},
        {R"({"type":"object","additionalProperties":{"$ref":"#"}})", 1},
        {R"({"type":"object","patternProperties":{"^x":{"type":"integer"}}})", 1},
        {R"({"type":"object","dependentRequired":{"a":["b"]}})", 1},
        {R"(true)", 1},
        {R"(false)", 1},
        // non-streamable: the eager route owns these
        {R"({"anyOf":[{"type":"integer"},{"type":"string"}]})", 0},
        {R"({"oneOf":[{"type":"integer"}]})", 0},
        {R"({"not":{"type":"integer"}})", 0},
        {R"({"if":{"type":"integer"},"then":{"minimum":5}})", 0},
        {R"({"dependentSchemas":{"a":{"required":["b"]}}})", 0},
        {R"({"unevaluatedProperties":false})", 0},
        {R"({"unevaluatedItems":false})", 0},
        {R"({"type":"array","uniqueItems":true})", 0},
        {R"({"type":"array","contains":{"type":"integer"}})", 0},
        {R"({"propertyNames":{"minLength":1}})", 0},
        {R"({"$dynamicRef":"#meta"})", 0},
        {R"({"const":{"a":1}})", 0},
        {R"({"enum":[{"a":1}]})", 0},
        {R"({"$ref":"#/$defs/missing"})", 0},
        {R"({"$ref":"#"})", 0},
    };
    for (const Case& c : cases) {
        yeptris_schema* s = compile_schema(c.schema);
        ASSERT_NE(s, nullptr);
        EXPECT_EQ(yeptris_schema_streamable(s), c.expect) << c.schema;
        yeptris_schema_free(s);
    }
    EXPECT_EQ(yeptris_schema_streamable(nullptr), 0);
}

TEST(SchemaStreamFace, ValidatesAndEarlyFails) {
    const char* schema =
        R"({"type":"object","properties":{"a":{"type":"integer","minimum":3},)"
        R"("b":{"type":"string","pattern":"^x+$"},)"
        R"("c":{"type":"array","items":{"type":"number","maximum":10},"minItems":1}},)"
        R"("required":["a","b","c"],"additionalProperties":false})";
    yeptris_schema* s = compile_schema(schema);
    ASSERT_NE(s, nullptr);
    ASSERT_EQ(yeptris_schema_streamable(s), 1);

    /* valid JSON and YAML block instances */
    yeptris_validate_report* r = nullptr;
    const char* ok_json = R"({"a":7,"b":"xxx","c":[1,2.5]})";
    ASSERT_EQ(yeptris_schema_validate_stream(s, ok_json, strlen(ok_json), &r), YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_validate_report_count(r), (size_t)0);
    yeptris_validate_report_free(r);
    const char* yaml = "a: 9\nb: xxx\nc:\n  - 1\n  - 4.5\n";
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(s, yaml, strlen(yaml), &r), YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_validate_report_count(r), (size_t)0);
    yeptris_validate_report_free(r);

    /* early fail: the FIRST violation in document order aborts the
     * walk — one diagnostic, not the eager route's full enumeration */
    const char* bad = R"({"a":1,"b":"y","c":[11]})";
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(s, bad, strlen(bad), &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    const yeptris_diagnostic* d = yeptris_validate_report_at(r, 0);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->code, (uint32_t)YEPTRIS_DIAG_MINIMUM);
    EXPECT_STREQ(d->path, "/a");
    EXPECT_EQ(d->line, (uint32_t)1);
    EXPECT_GT(d->col, (uint32_t)0);
    EXPECT_GT(d->offset, (uint32_t)0);
    yeptris_validate_report_free(r);

    /* a missing required property: named at the object's position */
    const char* missing = R"({"a":7,"b":"x"})";
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(s, missing, strlen(missing), &r),
              YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    d = yeptris_validate_report_at(r, 0);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->code, (uint32_t)YEPTRIS_DIAG_REQUIRED);
    EXPECT_STREQ(d->path, "/c");
    EXPECT_NE(strstr(d->detail, "\"c\""), nullptr);
    yeptris_validate_report_free(r);

    /* an additional property: the OBJECT's path (the eager route's
     * convention), positioned at the key */
    const char* extra = R"({"a":7,"b":"x","c":[1],"z":1})";
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(s, extra, strlen(extra), &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    d = yeptris_validate_report_at(r, 0);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->code, (uint32_t)YEPTRIS_DIAG_ADDITIONAL_PROPERTY);
    EXPECT_STREQ(d->path, "");
    EXPECT_NE(strstr(d->detail, "z"), nullptr);
    yeptris_validate_report_free(r);

    /* an array item: the instance pointer names the index */
    const char* item_bad = R"({"a":7,"b":"x","c":[1,11]})";
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(s, item_bad, strlen(item_bad), &r),
              YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    d = yeptris_validate_report_at(r, 0);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->code, (uint32_t)YEPTRIS_DIAG_MAXIMUM);
    EXPECT_STREQ(d->path, "/c/1");
    yeptris_validate_report_free(r);

    /* argument gates */
    r = nullptr;
    EXPECT_EQ(yeptris_schema_validate_stream(NULL, "1", 1, &r), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_schema_validate_stream(s, "1", 1, NULL), YEPTRIS_ERROR_ARG);
    yeptris_schema_free(s);
}

TEST(SchemaStreamFace, DependentRequiredAndItemSchemas) {
    yeptris_schema* s = compile_schema(R"({"type":"object","dependentRequired":{"a":["b"]}})");
    ASSERT_NE(s, nullptr);
    ASSERT_EQ(yeptris_schema_streamable(s), 1);
    yeptris_validate_report* r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(s, "{\"a\":1}", strlen("{\"a\":1}"), &r),
              YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    const yeptris_diagnostic* d = yeptris_validate_report_at(r, 0);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->code, (uint32_t)YEPTRIS_DIAG_DEPENDENT_REQUIRED);
    EXPECT_STREQ(d->path, "/b");
    EXPECT_NE(strstr(d->detail, "requires"), nullptr);
    yeptris_validate_report_free(r);
    r = nullptr;
    ASSERT_EQ(
        yeptris_schema_validate_stream(s, "{\"a\":1,\"b\":2}", strlen("{\"a\":1,\"b\":2}"), &r),
        YEPTRIS_OK);
    yeptris_validate_report_free(r);

    /* items: false fails the first item; prefixItems are per-index */
    yeptris_schema* arr = compile_schema(
        R"({"type":"array","prefixItems":[{"type":"integer"},{"type":"string"}],"items":false})");
    ASSERT_NE(arr, nullptr);
    ASSERT_EQ(yeptris_schema_streamable(arr), 1);
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(arr, "[1,\"x\"]", strlen("[1,\"x\"]"), &r),
              YEPTRIS_OK);
    yeptris_validate_report_free(r);
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(arr, "[1,2]", strlen("[1,2]"), &r),
              YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    d = yeptris_validate_report_at(r, 0);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->code, (uint32_t)YEPTRIS_DIAG_TYPE);
    EXPECT_STREQ(d->path, "/1");
    yeptris_validate_report_free(r);
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(arr, "[1,\"x\",3]", strlen("[1,\"x\",3]"), &r),
              YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    d = yeptris_validate_report_at(r, 0);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->code, (uint32_t)YEPTRIS_DIAG_FALSE_SCHEMA);
    EXPECT_STREQ(d->path, "/2");
    yeptris_validate_report_free(r);
    yeptris_schema_free(arr);
    yeptris_schema_free(s);
}

TEST(SchemaStreamFace, FallsBackOnNonStreamableShapes) {
    /* a non-streamable schema: same verdicts through the eager route */
    yeptris_schema* any = compile_schema(R"({"anyOf":[{"type":"integer"},{"type":"string"}]})");
    ASSERT_NE(any, nullptr);
    ASSERT_EQ(yeptris_schema_streamable(any), 0);
    yeptris_validate_report* r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(any, "[1]", strlen("[1]"), &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    EXPECT_EQ(yeptris_validate_report_at(r, 0)->code, (uint32_t)YEPTRIS_DIAG_ANY_OF);
    yeptris_validate_report_free(r);
    yeptris_schema_free(any);

    /* a streamable schema with an input shape the event walk hands to
     * the eager route: a YAML alias (the anchored target validates) */
    yeptris_schema* s = compile_schema(
        R"({"type":"object","properties":{"a":{"type":"integer","minimum":5},"b":{}}})");
    ASSERT_NE(s, nullptr);
    ASSERT_EQ(yeptris_schema_streamable(s), 1);
    const char* alias_ok = "k: &k 7\na: *k\nb: *k\n";
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(s, alias_ok, strlen(alias_ok), &r), YEPTRIS_OK);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_validate_report_count(r), (size_t)0);
    yeptris_validate_report_free(r);
    /* the alias target violates the schema: the eager route reports it */
    const char* alias_bad = "k: &k 1\na: *k\n";
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(s, alias_bad, strlen(alias_bad), &r),
              YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_GE(yeptris_validate_report_count(r), (size_t)1);
    EXPECT_EQ(yeptris_validate_report_at(r, 0)->code, (uint32_t)YEPTRIS_DIAG_MINIMUM);
    yeptris_validate_report_free(r);
    /* a multi-document stream: the eager route attributes the docs */
    const char* multi = "a: 7\n---\na: 1\n";
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(s, multi, strlen(multi), &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    EXPECT_STREQ(yeptris_validate_report_at(r, 0)->path, "/1/a");
    yeptris_validate_report_free(r);
    /* a duplicate mapping key: handed to the eager route */
    const char* dup = "a: 7\na: 1\n";
    r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(s, dup, strlen(dup), &r), YEPTRIS_OK);
    yeptris_validate_report_free(r);
    yeptris_schema_free(s);
}

TEST(SchemaStreamFace, FalseSchemaAndRefComposition) {
    /* a false root schema */
    yeptris_schema* f = compile_schema("false");
    ASSERT_NE(f, nullptr);
    ASSERT_EQ(yeptris_schema_streamable(f), 1);
    yeptris_validate_report* r = nullptr;
    ASSERT_EQ(yeptris_schema_validate_stream(f, "1", strlen("1"), &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    EXPECT_EQ(yeptris_validate_report_at(r, 0)->code, (uint32_t)YEPTRIS_DIAG_FALSE_SCHEMA);
    yeptris_validate_report_free(r);
    yeptris_schema_free(f);

    /* $ref composes with sibling keywords (2020-12): both the target's
     * constraints and the sibling's apply */
    yeptris_schema* s = compile_schema(
        R"({"$defs":{"base":{"type":"object","properties":{"n":{"type":"integer"}},"required":["n"]}},)"
        R"("$ref":"#/$defs/base","properties":{"name":{"type":"string","minLength":2}},"required":["name"]})");
    ASSERT_NE(s, nullptr);
    ASSERT_EQ(yeptris_schema_streamable(s), 1);
    r = nullptr;
    const char* ok2 = R"({"n":1,"name":"ok"})";
    ASSERT_EQ(yeptris_schema_validate_stream(s, ok2, strlen(ok2), &r), YEPTRIS_OK);
    yeptris_validate_report_free(r);
    r = nullptr;
    const char* bad2 = R"({"n":1})";
    ASSERT_EQ(yeptris_schema_validate_stream(s, bad2, strlen(bad2), &r), YEPTRIS_ERROR_SCHEMA);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(yeptris_validate_report_count(r), (size_t)1);
    EXPECT_EQ(yeptris_validate_report_at(r, 0)->code, (uint32_t)YEPTRIS_DIAG_REQUIRED);
    yeptris_validate_report_free(r);
    yeptris_schema_free(s);
}
