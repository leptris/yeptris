/* test_abi.cpp — ABI pinning (TODO.impl/01).
 *
 * Bindings hard-code handle sizes and enum values; these assertions make
 * an accidental ABI change fail the build/run instead of silently breaking
 * a binding. Changing a pinned value requires a major version bump
 * (docs/ABI.md, TODO.impl/20).
 */

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <gtest/gtest.h>

#include <yeptris.h>
#include <yeptris/jmespath.h>
#include <yeptris/json.h>
#include <yeptris/jsonl.h>
#include <yeptris/jsonpath.h>
#include <yeptris/plan.h>
#include <yeptris/query.h>
#include <yeptris/tape.h>

/* ---- Handle sizes: opaque, pointer-sized — by construction and by test. */
static_assert(sizeof(YeptrisDocument) == sizeof(void*), "YeptrisDocument must be pointer-sized");
static_assert(sizeof(YeptrisNode) == sizeof(void*), "YeptrisNode must be pointer-sized");
static_assert(sizeof(YeptrisParser) == sizeof(void*), "YeptrisParser must be pointer-sized");
static_assert(sizeof(YeptrisPullParser) == sizeof(void*),
              "YeptrisPullParser must be pointer-sized");
static_assert(sizeof(YeptrisRecorder) == sizeof(void*), "YeptrisRecorder must be pointer-sized");
static_assert(sizeof(YeptrisIterparse) == sizeof(void*), "YeptrisIterparse must be pointer-sized");
static_assert(sizeof(YeptrisEmitter) == sizeof(void*), "YeptrisEmitter must be pointer-sized");

/* ---- Status enum values: pinned, stable, 0-based, contiguous. */
static_assert(YEPTRIS_OK == 0, "pinned ABI value");
static_assert(YEPTRIS_ERROR_PARSE == 1, "pinned ABI value");
static_assert(YEPTRIS_ERROR_MEMORY == 2, "pinned ABI value");
static_assert(YEPTRIS_ERROR_DEPTH == 3, "pinned ABI value");
static_assert(YEPTRIS_ERROR_ENCODING == 4, "pinned ABI value");
static_assert(YEPTRIS_ERROR_IO == 5, "pinned ABI value");
static_assert(YEPTRIS_ERROR_ARG == 6, "pinned ABI value");
static_assert(YEPTRIS_ERROR_UNSUPPORTED == 7, "pinned ABI value");
static_assert(YEPTRIS_ERROR_INTERNAL == 8, "pinned ABI value");
static_assert(YEPTRIS_ERROR_SCHEMA == 9, "pinned ABI value");
static_assert(YEPTRIS_ERROR_NOT_FOUND == 10, "pinned ABI value (#1944)");
static_assert(YEPTRIS_ERROR_PATCH == 11, "pinned ABI value (#1946)");
static_assert(YEPTRIS_ERROR_JMESPATH_SYNTAX == 12, "pinned ABI value (#1945)");
static_assert(YEPTRIS_ERROR_JMESPATH_UNKNOWN_FUNCTION == 13, "pinned ABI value (#1945)");
static_assert(YEPTRIS_ERROR_JMESPATH_ARITY == 14, "pinned ABI value (#1945)");
static_assert(YEPTRIS_ERROR_JMESPATH_TYPE == 15, "pinned ABI value (#1945)");
static_assert(YEPTRIS_ERROR_JMESPATH_VALUE == 16, "pinned ABI value (#1945)");
static_assert(YEPTRIS_ERROR_JSONPATH_SYNTAX == 17, "pinned ABI value (#1978)");
static_assert(YEPTRIS_ERROR_JSONPATH_UNKNOWN_FUNCTION == 18, "pinned ABI value (#1978)");
static_assert(YEPTRIS_ERROR_JSONPATH_ARITY == 19, "pinned ABI value (#1978)");
static_assert(YEPTRIS_ERROR_JSONPATH_TYPE == 20, "pinned ABI value (#1978)");
static_assert(YEPTRIS_ERROR_JSONPATH_VALUE == 21, "pinned ABI value (#1978)");
static_assert(YEPTRIS_ERROR_LIMIT == 22, "pinned ABI value (#2032)");

/* ---- strict-JSON options face enums: pinned (#2032). */
static_assert(YEPTRIS_JSON_BOM_REJECT == 0, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_BOM_SKIP_UTF8 == 1, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_BOM_TRANSCODE == 2, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_F_RAW_TOKENS == 1u, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_F_ALLOW_NONFINITE == 2u, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_F_ALLOW_DUPLICATE_KEYS == 4u, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_ERR_NONE == 0, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_ERR_SYNTAX == 1, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_ERR_DUPLICATE_KEY == 2, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_ERR_NONFINITE == 3, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_ERR_BOM == 4, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_ERR_ENCODING == 5, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_ERR_DEPTH == 6, "pinned ABI value (#2032)");
static_assert(YEPTRIS_JSON_ERR_LIMIT == 7, "pinned ABI value (#2032)");

/* ---- JSON Lines reader face enums: pinned (#2032). */
static_assert(YEPTRIS_JSONL_SKIP_BLANK == 1u, "pinned ABI value (#2032)");
/* ---- YAML multi-document stream face (#2032): marker flag bits pinned. */
static_assert(YEPTRIS_DOC_MARKER_START == 1u, "pinned ABI value (#2032)");
static_assert(YEPTRIS_DOC_MARKER_END == 2u, "pinned ABI value (#2032)");
static_assert(YEPTRIS_DOC_MARKER_DIRECTIVE == 4u, "pinned ABI value (#2032)");
static_assert(offsetof(YeptrisDocSpan, index) == 0, "doc span layout pinned");
static_assert(offsetof(YeptrisDocSpan, off) == sizeof(size_t), "doc span layout pinned");
static_assert(offsetof(YeptrisDocSpan, len) == 2 * sizeof(size_t), "doc span layout pinned");
static_assert(offsetof(YeptrisDocSpan, first_line) == 3 * sizeof(size_t), "doc span layout pinned");
static_assert(offsetof(YeptrisDocSpan, last_line) ==
                  offsetof(YeptrisDocSpan, first_line) + sizeof(uint32_t),
              "doc span layout pinned");
static_assert(offsetof(YeptrisDocSpan, markers) ==
                  offsetof(YeptrisDocSpan, last_line) + sizeof(uint32_t),
              "doc span layout pinned");
static_assert(offsetof(YeptrisYdocOptions, parse) == (sizeof(void*) == 8 ? 8 : 4),
              "doc options layout pinned");
static_assert(offsetof(YeptrisYdocOptions, max_documents) ==
                  offsetof(YeptrisYdocOptions, parse) + sizeof(const YeptrisParseOptions*),
              "doc options layout pinned");
static_assert(offsetof(YeptrisYdocOptions, reserved) ==
                  offsetof(YeptrisYdocOptions, max_documents) + sizeof(int),
              "doc options layout pinned");
static_assert(offsetof(YeptrisYdocWriteOptions, emit) == (sizeof(void*) == 8 ? 8 : 4),
              "doc write options layout pinned");

/* ---- JMESPath value kinds + view layout pinned (#1945). */
static_assert(YEPTRIS_JMES_NULL == 0, "pinned ABI value");
static_assert(YEPTRIS_JMES_BOOL == 1, "pinned ABI value");
static_assert(YEPTRIS_JMES_NUMBER == 2, "pinned ABI value");
static_assert(YEPTRIS_JMES_STRING == 3, "pinned ABI value");
static_assert(YEPTRIS_JMES_ARRAY == 4, "pinned ABI value");
static_assert(YEPTRIS_JMES_OBJECT == 5, "pinned ABI value");
static_assert(offsetof(YeptrisJmesValue, i64) == 8, "jmes value layout pinned");
static_assert(offsetof(YeptrisJmesValue, f64) == 16, "jmes value layout pinned");
static_assert(offsetof(YeptrisJmesValue, str) == 24, "jmes value layout pinned");

/* ---- JSONPath value kinds + view layout pinned (#1978). */
static_assert(YEPTRIS_JSONPATH_NULL == 0, "pinned ABI value");
static_assert(YEPTRIS_JSONPATH_BOOL == 1, "pinned ABI value");
static_assert(YEPTRIS_JSONPATH_NUMBER == 2, "pinned ABI value");
static_assert(YEPTRIS_JSONPATH_STRING == 3, "pinned ABI value");
static_assert(YEPTRIS_JSONPATH_ARRAY == 4, "pinned ABI value");
static_assert(YEPTRIS_JSONPATH_OBJECT == 5, "pinned ABI value");
static_assert(offsetof(YeptrisJsonPathValue, i64) == 8, "jsonpath value layout pinned");
static_assert(offsetof(YeptrisJsonPathValue, f64) == 16, "jsonpath value layout pinned");
static_assert(offsetof(YeptrisJsonPathValue, str) == 24, "jsonpath value layout pinned");
static_assert(offsetof(YeptrisJsonPathValue, str_len) ==
                  offsetof(YeptrisJsonPathValue, str) + sizeof(const char*),
              "jsonpath value layout pinned: str_len follows str with no gap");
static_assert(offsetof(YeptrisJsonPathValue, count) ==
                  offsetof(YeptrisJsonPathValue, str_len) + sizeof(size_t),
              "jsonpath value layout pinned: count follows str_len with no gap");
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(YeptrisJsonPathValue) == 48, "jsonpath value layout pinned");
#else
/* 32-bit ABIs shrink the three pointer-sized tail fields; the struct's
 * 8-byte alignment may still pad the tail (MSVC x86: 40, a 4-byte-
 * aligned ABI: 36). Pin the lower bound and the field relations above. */
static_assert(sizeof(YeptrisJsonPathValue) >=
                  offsetof(YeptrisJsonPathValue, count) + sizeof(size_t),
              "jsonpath value layout pinned");
#endif

/* ---- JSON Pointer (RFC 6901) view: kinds + layout pinned (#1944). */
static_assert(YEPTRIS_POINTER_NULL == 0, "pinned ABI value");
static_assert(YEPTRIS_POINTER_BOOL == 1, "pinned ABI value");
static_assert(YEPTRIS_POINTER_INT == 2, "pinned ABI value");
static_assert(YEPTRIS_POINTER_FLOAT == 3, "pinned ABI value");
static_assert(YEPTRIS_POINTER_STRING == 4, "pinned ABI value");
static_assert(YEPTRIS_POINTER_SEQUENCE == 5, "pinned ABI value");
static_assert(YEPTRIS_POINTER_MAPPING == 6, "pinned ABI value");
static_assert(offsetof(YeptrisPointerView, str) == 8, "pointer view layout pinned");
static_assert(offsetof(YeptrisPointerView, i64) ==
                  offsetof(YeptrisPointerView, str) + sizeof(const char*) + sizeof(size_t),
              "pointer view: the 64-bit payload follows str/str_len with no padding");

/* ---- Zero-copy decoded string view (#2022): layout pinned. */
static_assert(offsetof(YeptrisStringView, len) == sizeof(const char*),
              "string view layout pinned: len follows p with no gap");
static_assert(offsetof(YeptrisStringView, owned) == sizeof(const char*) + sizeof(size_t),
              "string view layout pinned: owned follows len with no gap");
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(YeptrisStringView) == 24, "string view layout pinned");
#endif

/* ---- Node kind / scalar style enums: pinned (TODO.impl/11). */
static_assert(YEPTRIS_NODE_SCALAR == 0, "pinned ABI value");
static_assert(YEPTRIS_NODE_SEQUENCE == 1, "pinned ABI value");
static_assert(YEPTRIS_NODE_MAPPING == 2, "pinned ABI value");
static_assert(YEPTRIS_NODE_ALIAS == 3, "pinned ABI value");

static_assert(YEPTRIS_STYLE_ANY == 0, "pinned ABI value");
static_assert(YEPTRIS_STYLE_PLAIN == 1, "pinned ABI value");
static_assert(YEPTRIS_STYLE_SINGLE_QUOTED == 2, "pinned ABI value");
static_assert(YEPTRIS_STYLE_DOUBLE_QUOTED == 3, "pinned ABI value");
static_assert(YEPTRIS_STYLE_LITERAL == 4, "pinned ABI value");
static_assert(YEPTRIS_STYLE_FOLDED == 5, "pinned ABI value");

/* ---- Schemas / diagnostics: pinned (#882). */
static_assert(YEPTRIS_SCHEMA_12_CORE == 0, "pinned ABI value");
static_assert(YEPTRIS_SCHEMA_11_COMPAT == 1, "pinned ABI value");
static_assert(YEPTRIS_SCHEMA_12_JSON == 2, "pinned ABI value");
static_assert(YEPTRIS_SCHEMA_12_FULL == 3, "pinned ABI value (#906 slice 3)");

static_assert(YEPTRIS_DIAG_NONE == 0, "pinned ABI value");
static_assert(YEPTRIS_DIAG_TAG_MISMATCH == 1, "pinned ABI value");
static_assert(YEPTRIS_DIAG_KEY_NOT_STRING == 2, "pinned ABI value");
static_assert(YEPTRIS_DIAG_NON_JSON_TYPE == 3, "pinned ABI value");
static_assert(YEPTRIS_DIAG_DUPLICATE_KEY == 4, "pinned ABI value");
static_assert(YEPTRIS_DIAG_TYPE == 5, "pinned ABI value");
static_assert(YEPTRIS_DIAG_REQUIRED == 6, "pinned ABI value");
static_assert(YEPTRIS_DIAG_ENUM == 7, "pinned ABI value");
static_assert(YEPTRIS_DIAG_CONST == 8, "pinned ABI value");
static_assert(YEPTRIS_DIAG_PATTERN == 9, "pinned ABI value");
static_assert(YEPTRIS_DIAG_MINIMUM == 10, "pinned ABI value");
static_assert(YEPTRIS_DIAG_MAXIMUM == 11, "pinned ABI value");
static_assert(YEPTRIS_DIAG_EXCLUSIVE_MINIMUM == 12, "pinned ABI value");
static_assert(YEPTRIS_DIAG_EXCLUSIVE_MAXIMUM == 13, "pinned ABI value");
static_assert(YEPTRIS_DIAG_MIN_LENGTH == 14, "pinned ABI value");
static_assert(YEPTRIS_DIAG_MAX_LENGTH == 15, "pinned ABI value");
static_assert(YEPTRIS_DIAG_MIN_ITEMS == 16, "pinned ABI value");
static_assert(YEPTRIS_DIAG_MAX_ITEMS == 17, "pinned ABI value");
static_assert(YEPTRIS_DIAG_UNIQUE_ITEMS == 18, "pinned ABI value");
static_assert(YEPTRIS_DIAG_ADDITIONAL_PROPERTY == 19, "pinned ABI value");
static_assert(YEPTRIS_DIAG_ANY_OF == 20, "pinned ABI value");
static_assert(YEPTRIS_DIAG_ONE_OF == 21, "pinned ABI value");
static_assert(YEPTRIS_DIAG_NOT == 22, "pinned ABI value");
static_assert(YEPTRIS_DIAG_REF == 23, "pinned ABI value");
static_assert(YEPTRIS_DIAG_FALSE_SCHEMA == 24, "pinned ABI value");
static_assert(YEPTRIS_DIAG_DEPTH == 25, "pinned ABI value");
static_assert(YEPTRIS_DIAG_LIMIT == 26, "pinned ABI value");
static_assert(YEPTRIS_DIAG_MULTIPLE_OF == 27, "pinned ABI value (sweep head)");
static_assert(YEPTRIS_DIAG_MIN_PROPERTIES == 28, "pinned ABI value");
static_assert(YEPTRIS_DIAG_MAX_PROPERTIES == 29, "pinned ABI value");
static_assert(YEPTRIS_DIAG_CONTAINS == 30, "pinned ABI value");
static_assert(YEPTRIS_DIAG_MIN_CONTAINS == 31, "pinned ABI value");
static_assert(YEPTRIS_DIAG_MAX_CONTAINS == 32, "pinned ABI value");
static_assert(YEPTRIS_DIAG_DEPENDENT_REQUIRED == 33, "pinned ABI value (sweep tail)");
static_assert(YEPTRIS_DIAG_UNEVALUATED_PROPERTY == 34, "pinned ABI value (annotation model)");
static_assert(YEPTRIS_DIAG_UNEVALUATED_ITEM == 35, "pinned ABI value (annotation model tail)");
static_assert(YEPTRIS_DIAG_FORMAT == 36, "pinned ABI value (format-assertion vocabulary, #1996)");
static_assert(sizeof(yeptris_diagnostic) == 400, "diagnostic layout pinned");
static_assert(YEPTRIS_DIAG_PATH_MAX == 256, "diagnostic path slot pinned");
static_assert(YEPTRIS_DIAG_DETAIL_MAX == 128, "diagnostic detail slot pinned");

/* ---- The exported JSON float printer's buffer floor (#1821): bindings
 * allocate the output buffer from this number, so it is ABI like an
 * option struct's size — the printer may write less, never more. */
static_assert(YEPTRIS_D2S_JSON_MAX == 32, "the yeptris_d2s_json buffer floor is pinned");

TEST(Abi, VersionStringMatchesMacros) {
    const char* v = yeptris_version();
    ASSERT_NE(v, nullptr);
    EXPECT_STREQ(v, YEPTRIS_VERSION_STRING);

    char expected[32];
    snprintf(expected, sizeof(expected), "%d.%d.%d", YEPTRIS_VERSION_MAJOR, YEPTRIS_VERSION_MINOR,
             YEPTRIS_VERSION_PATCH);
    EXPECT_STREQ(v, expected);
}

TEST(Abi, VersionIsStableAcrossCalls) {
    const char* a = yeptris_version();
    const char* b = yeptris_version();
    EXPECT_EQ(a, b) << "version() must return static storage";
}
