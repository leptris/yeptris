// test_jsonschema_suite.cpp — the JSON-Schema-Test-Suite draft2020-12
// compliance runner (#1996).
//
// The corpus is json-schema-org/JSON-Schema-Test-Suite at the pin in
// scripts/fetch-corpora.sh (fetched into
// test/conformance/data/json-schema-test-suite; passes-as-skip when
// absent). Every case runs through the compiled JSON Schema face:
//
//  - MandatorySuite — tests/draft2020-12/*.json (1298 cases), with the
//    corpus's remotes/ tree and the vendored 2020-12 metaschemas
//    (test/conformance/jsonschema/meta/) supplied as external documents:
//    the reference cases, the metaschema self-validation and the
//    vocabulary negotiation all resolve through the caller-supplied
//    identifier space, no I/O from the library;
//  - OptionalEcmascriptRegex — optional/ecmascript-regex.json;
//  - OptionalFormatAssertion — optional/format-assertion.json (the
//    vocabulary-driven dialect switch: formats assert only when the
//    declared metaschema's $vocabulary includes format-assertion);
//  - OptionalFormat — optional/format/*.json (895 cases): the suite's
//    README runs these with format validation enabled, so the compile
//    options force format assertion (format_assertion = 1).
//
// Every suite pins its exact case count and verdict counts; the runner
// prints the per-suite summary. Raw bytes of each schema/data value
// ride the suite file's JSON span (no re-serialization: numeric shapes
// and escapes reach the validator unchanged).

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <yeptris/validate.h>

#ifndef TEST_JSONSCHEMA_SUITE_DIR
#define TEST_JSONSCHEMA_SUITE_DIR ""
#endif
#ifndef TEST_JSONSCHEMA_META_DIR
#define TEST_JSONSCHEMA_META_DIR ""
#endif

namespace {

namespace fs = std::filesystem;

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        return std::string();
    }
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// ---- the bounded JSON span scanner (raw value bytes) ----------------------

struct Span {
    const char* p = nullptr;
    size_t n = 0;
    bool ok() const {
        return p != nullptr;
    }
};

static const char* jws(const char* p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    return p;
}

static size_t jspan(const char* p, const char* end, int depth) {
    if (depth > 512) {
        return 0;
    }
    p = jws(p, end);
    if (p >= end) {
        return 0;
    }
    const char* start = p;
    if (*p == '"') {
        p++;
        while (p < end && *p != '"') {
            if (*p == '\\' && p + 1 < end) {
                p += 2;
            } else {
                p++;
            }
        }
        if (p >= end) {
            return 0;
        }
        return (size_t)(p - start) + 1;
    }
    if (*p == '[' || *p == '{') {
        int lvl = 0;
        while (p < end) {
            char b = *p;
            if (b == '"') {
                p++;
                while (p < end && *p != '"') {
                    if (*p == '\\' && p + 1 < end) {
                        p += 2;
                    } else {
                        p++;
                    }
                }
                if (p >= end) {
                    return 0;
                }
            } else if (b == '[' || b == '{') {
                if (++lvl > 512) {
                    return 0;
                }
            } else if (b == ']' || b == '}') {
                lvl--;
                if (lvl == 0) {
                    return (size_t)(p - start) + 1;
                }
                if (lvl < 0) {
                    return 0;
                }
            }
            p++;
        }
        return 0;
    }
    static const char* lits[] = {"true", "false", "null"};
    for (int i = 0; i < 3; i++) {
        size_t ll = strlen(lits[i]);
        if ((size_t)(end - p) >= ll && memcmp(p, lits[i], ll) == 0) {
            return ll;
        }
    }
    if (*p == '-' || *p == '+' || (*p >= '0' && *p <= '9')) {
        p++;
        while (p < end && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' || *p == 'E' ||
                           *p == '+' || *p == '-')) {
            p++;
        }
        return (size_t)(p - start);
    }
    return 0;
}

// Finds a top-level member's value span; ok() is false when absent.
static Span member(const Span& obj, const char* key) {
    const char* p = jws(obj.p, obj.p + obj.n);
    const char* end = obj.p + obj.n;
    if (p >= end || *p != '{') {
        return {};
    }
    p++;
    for (;;) {
        p = jws(p, end);
        if (p >= end || *p == '}') {
            return {};
        }
        if (*p != '"') {
            return {};
        }
        const char* ks = p;
        p++;
        while (p < end && *p != '"') {
            if (*p == '\\' && p + 1 < end) {
                p += 2;
            } else {
                p++;
            }
        }
        if (p >= end) {
            return {};
        }
        size_t kl = (size_t)(p - ks) - 1;
        p++;
        p = jws(p, end);
        if (p >= end || *p != ':') {
            return {};
        }
        p++;
        const char* vs = jws(p, end);
        size_t vl = jspan(vs, end, 0);
        if (vl == 0) {
            return {};
        }
        if (kl == strlen(key) && memcmp(ks + 1, key, kl) == 0) {
            return {vs, vl};
        }
        p = vs + vl;
        p = jws(p, end);
        if (p < end && *p == ',') {
            p++;
            continue;
        }
        return {};
    }
}

static std::string unquote(const Span& s) {
    if (!s.ok() || s.n < 2) {
        return std::string();
    }
    std::string out;
    const char* p = s.p + 1;
    const char* end = s.p + s.n - 1;
    while (p < end) {
        if (*p == '\\' && p + 1 < end) {
            p++;
            switch (*p) {
            case 'n':
                out.push_back('\n');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'u': {
                // keep the escape as-is for descriptions (good enough for logs)
                out += "\\u";
                break;
            }
            default:
                out.push_back(*p);
                break;
            }
            p++;
        } else {
            out.push_back(*p++);
        }
    }
    return out;
}

static std::vector<Span> array_items(const Span& arr) {
    std::vector<Span> out;
    if (!arr.ok()) {
        return out;
    }
    const char* p = jws(arr.p, arr.p + arr.n);
    const char* end = arr.p + arr.n;
    if (p >= end || *p != '[') {
        return out;
    }
    p++;
    int first = 1;
    for (;;) {
        p = jws(p, end);
        if (p >= end || *p == ']') {
            break;
        }
        if (!first) {
            if (*p != ',') {
                break;
            }
            p = jws(p + 1, end);
        }
        first = 0;
        size_t vl = jspan(p, end, 0);
        if (vl == 0) {
            break;
        }
        out.push_back({p, vl});
        p += vl;
    }
    return out;
}

// ---- the external documents ------------------------------------------------

struct Resource {
    std::string uri;
    std::string bytes;
};

static void add_meta(std::vector<Resource>& out, const std::string& name, const std::string& uri) {
    std::string bytes = read_file(fs::path(TEST_JSONSCHEMA_META_DIR) / name);
    if (!bytes.empty()) {
        out.push_back({uri, bytes});
    }
}

// The remotes/ tree maps http://localhost:1234/<relative path>, and
// the vendored 2020-12 metaschemas map their published URIs.
static std::vector<Resource> load_resources() {
    std::vector<Resource> out;
    fs::path remotes = fs::path(TEST_JSONSCHEMA_SUITE_DIR) / "remotes";
    std::error_code ec;
    if (fs::exists(remotes, ec)) {
        std::vector<fs::path> files;
        for (auto& ent : fs::recursive_directory_iterator(remotes, ec)) {
            if (ent.is_regular_file() && ent.path().extension() == ".json") {
                files.push_back(ent.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const auto& f : files) {
            fs::path rel = fs::relative(f, remotes, ec);
            std::string r = rel.generic_string();
            out.push_back({"http://localhost:1234/" + r, read_file(f)});
        }
    }
    const std::string base = "https://json-schema.org/draft/2020-12/";
    add_meta(out, "schema.json", base + "schema");
    add_meta(out, "core.json", base + "meta/core");
    add_meta(out, "applicator.json", base + "meta/applicator");
    add_meta(out, "unevaluated.json", base + "meta/unevaluated");
    add_meta(out, "validation.json", base + "meta/validation");
    add_meta(out, "meta-data.json", base + "meta/meta-data");
    add_meta(out, "format-annotation.json", base + "meta/format-annotation");
    add_meta(out, "content.json", base + "meta/content");
    return out;
}

// ---- the runner -------------------------------------------------------------

struct Stats {
    long total = 0;
    long passed = 0;
    long failed = 0;
    std::map<std::string, std::vector<std::string>> failures; // file -> messages
};

struct RunOpts {
    std::vector<Resource> resources;
    uint32_t format_assertion = 0;
};

static yeptris_schema_options make_opts(const RunOpts& opts,
                                        std::vector<yeptris_schema_resource>& view) {
    view.clear();
    view.reserve(opts.resources.size());
    for (const auto& r : opts.resources) {
        yeptris_schema_resource e;
        e.uri = r.uri.data();
        e.uri_len = (uint32_t)r.uri.size();
        e.schema = r.bytes.data();
        e.schema_len = (uint32_t)r.bytes.size();
        view.push_back(e);
    }
    yeptris_schema_options o;
    memset(&o, 0, sizeof(o));
    o.size = sizeof(o);
    o.resources = view.empty() ? nullptr : view.data();
    o.resource_count = (uint32_t)view.size();
    o.format_assertion = opts.format_assertion;
    return o;
}

static void run_file(const fs::path& path, const RunOpts& opts, Stats& stats) {
    std::string text = read_file(path);
    if (text.empty()) {
        stats.failures[path.filename().string()].push_back("unreadable file");
        stats.failed++;
        stats.total++;
        return;
    }
    Span root{text.data(), text.size()};
    std::vector<Span> groups = array_items(root);
    std::vector<yeptris_schema_resource> view;
    yeptris_schema_options o = make_opts(opts, view);
    for (const auto& g : groups) {
        Span schema = member(g, "schema");
        Span gdesc = member(g, "description");
        std::string gname = unquote(gdesc);
        std::vector<Span> tests = array_items(member(g, "tests"));
        if (!schema.ok()) {
            for (const auto& t : tests) {
                std::string tname = unquote(member(t, "description"));
                stats.total++;
                stats.failed++;
                stats.failures[path.filename().string()].push_back(gname + " :: " + tname +
                                                                   " (no schema)");
            }
            continue;
        }
        yeptris_schema* compiled = yeptris_schema_compile_ex(schema.p, schema.n, &o);
        for (const auto& t : tests) {
            Span data = member(t, "data");
            Span tdesc = member(t, "description");
            Span vspan = member(t, "valid");
            std::string tname = unquote(tdesc);
            stats.total++;
            if (!data.ok() || !vspan.ok()) {
                stats.failed++;
                stats.failures[path.filename().string()].push_back(gname + " :: " + tname +
                                                                   " (malformed test)");
                continue;
            }
            int expected = (vspan.n == 4 && memcmp(vspan.p, "true", 4) == 0);
            if (compiled == nullptr) {
                stats.failed++;
                stats.failures[path.filename().string()].push_back(gname + " :: " + tname +
                                                                   " : schema failed to compile");
                continue;
            }
            yeptris_validate_report* rep = nullptr;
            YeptrisStatus st = yeptris_schema_validate(compiled, data.p, data.n, &rep);
            int ok = 0;
            if (st == YEPTRIS_OK || st == YEPTRIS_ERROR_SCHEMA) {
                ok = (st == YEPTRIS_OK) == (expected != 0);
            }
            if (ok) {
                stats.passed++;
            } else {
                stats.failed++;
                std::string msg = gname + " :: " + tname + " : expected " +
                                  (expected ? "valid" : "invalid") + ", got ";
                msg += st == YEPTRIS_OK             ? "valid"
                       : st == YEPTRIS_ERROR_SCHEMA ? "invalid"
                                                    : "status " + std::to_string((int)st);
                if (rep != nullptr && yeptris_validate_report_count(rep) > 0) {
                    const yeptris_diagnostic* d = yeptris_validate_report_at(rep, 0);
                    msg += std::string(" (") + (d->detail[0] ? d->detail : "diag") + ")";
                }
                stats.failures[path.filename().string()].push_back(msg);
            }
            if (rep != nullptr) {
                yeptris_validate_report_free(rep);
            }
        }
        if (compiled != nullptr) {
            yeptris_schema_free(compiled);
        }
    }
}

static void report_and_pin(const char* label, const Stats& stats, long want_total, long want_pass,
                           long want_fail) {
    printf("%s: %ld cases, %ld pass, %ld fail\n", label, stats.total, stats.passed, stats.failed);
    for (const auto& kv : stats.failures) {
        printf("  %s: %zu failures\n", kv.first.c_str(), kv.second.size());
        for (size_t i = 0; i < kv.second.size() && i < 12; i++) {
            printf("    %s\n", kv.second[i].c_str());
        }
    }
    EXPECT_EQ(stats.total, want_total) << label << " case count";
    EXPECT_EQ(stats.passed, want_pass) << label << " pass count";
    EXPECT_EQ(stats.failed, want_fail) << label << " fail count";
}

static bool corpus_present() {
    std::string dir = TEST_JSONSCHEMA_SUITE_DIR;
    if (dir.empty()) {
        return false;
    }
    std::error_code ec;
    return fs::exists(fs::path(dir) / "tests" / "draft2020-12", ec);
}

static const char* kCorpusAbsent =
    "JSON-Schema-Test-Suite corpus not fetched (scripts/fetch-corpora.sh)";

// ---- the suites ---------------------------------------------------------------

TEST(JsonSchemaCorpus, MandatorySuite) {
    if (!corpus_present()) {
        GTEST_SKIP() << kCorpusAbsent;
    }
    RunOpts opts;
    opts.resources = load_resources();
    opts.format_assertion = 0;
    Stats stats;
    fs::path dir = fs::path(TEST_JSONSCHEMA_SUITE_DIR) / "tests" / "draft2020-12";
    std::vector<fs::path> files;
    for (auto& ent : fs::directory_iterator(dir)) {
        if (ent.is_regular_file() && ent.path().extension() == ".json") {
            files.push_back(ent.path());
        }
    }
    std::sort(files.begin(), files.end());
    for (const auto& f : files) {
        run_file(f, opts, stats);
    }
    report_and_pin("mandatory", stats, 1298, 1298, 0);
}

TEST(JsonSchemaCorpus, OptionalEcmascriptRegex) {
    if (!corpus_present()) {
        GTEST_SKIP() << kCorpusAbsent;
    }
    RunOpts opts;
    opts.resources = load_resources();
    opts.format_assertion = 0;
    Stats stats;
    run_file(fs::path(TEST_JSONSCHEMA_SUITE_DIR) / "tests" / "draft2020-12" / "optional" /
                 "ecmascript-regex.json",
             opts, stats);
    report_and_pin("optional/ecmascript-regex", stats, 74, 74, 0);
}

TEST(JsonSchemaCorpus, OptionalFormatAssertion) {
    if (!corpus_present()) {
        GTEST_SKIP() << kCorpusAbsent;
    }
    /* vocabulary-driven: the schemas' custom metaschemas declare the
     * format-assertion vocabulary in $vocabulary */
    RunOpts opts;
    opts.resources = load_resources();
    opts.format_assertion = 0;
    Stats stats;
    run_file(fs::path(TEST_JSONSCHEMA_SUITE_DIR) / "tests" / "draft2020-12" / "optional" /
                 "format-assertion.json",
             opts, stats);
    report_and_pin("optional/format-assertion", stats, 4, 4, 0);
}

TEST(JsonSchemaCorpus, OptionalFormat) {
    if (!corpus_present()) {
        GTEST_SKIP() << kCorpusAbsent;
    }
    /* the suite README: the optional/format section is run with format
     * validation enabled; the compile options force assertion */
    RunOpts opts;
    opts.resources = load_resources();
    opts.format_assertion = 1;
    Stats stats;
    fs::path dir =
        fs::path(TEST_JSONSCHEMA_SUITE_DIR) / "tests" / "draft2020-12" / "optional" / "format";
    std::vector<fs::path> files;
    for (auto& ent : fs::directory_iterator(dir)) {
        if (ent.is_regular_file() && ent.path().extension() == ".json") {
            files.push_back(ent.path());
        }
    }
    std::sort(files.begin(), files.end());
    for (const auto& f : files) {
        run_file(f, opts, stats);
    }
    report_and_pin("optional/format", stats, 895, 895, 0);
}

// The streaming face's verdict gate (#2021): for every group whose
// compiled schema is streamable, the streaming/early-fail route must
// reach the SAME verdict (and the same status class) as the eager
// route on every test datum. Non-streamable groups are the eager
// route's by design and are counted, not compared.
TEST(JsonSchemaCorpus, StreamDifferential) {
    if (!corpus_present()) {
        GTEST_SKIP() << kCorpusAbsent;
    }
    RunOpts opts;
    opts.resources = load_resources();
    opts.format_assertion = 0;
    std::vector<yeptris_schema_resource> view;
    yeptris_schema_options o = make_opts(opts, view);
    fs::path dir = fs::path(TEST_JSONSCHEMA_SUITE_DIR) / "tests" / "draft2020-12";
    std::vector<fs::path> files;
    for (auto& ent : fs::directory_iterator(dir)) {
        if (ent.is_regular_file() && ent.path().extension() == ".json") {
            files.push_back(ent.path());
        }
    }
    std::sort(files.begin(), files.end());
    long streamable_groups = 0, eager_groups = 0, streamed_cases = 0, mismatches = 0;
    for (const auto& f : files) {
        std::string text = read_file(f);
        if (text.empty()) {
            continue;
        }
        Span root{text.data(), text.size()};
        for (const auto& g : array_items(root)) {
            Span schema = member(g, "schema");
            if (!schema.ok()) {
                continue;
            }
            yeptris_schema* compiled = yeptris_schema_compile_ex(schema.p, schema.n, &o);
            if (compiled == nullptr) {
                continue;
            }
            int stream = yeptris_schema_streamable(compiled);
            if (stream) {
                streamable_groups++;
            } else {
                eager_groups++;
            }
            for (const auto& t : array_items(member(g, "tests"))) {
                Span data = member(t, "data");
                if (!data.ok() || !stream) {
                    continue;
                }
                streamed_cases++;
                yeptris_validate_report* er = nullptr;
                YeptrisStatus est = yeptris_schema_validate(compiled, data.p, data.n, &er);
                yeptris_validate_report_free(er);
                yeptris_validate_report* sr = nullptr;
                YeptrisStatus sst = yeptris_schema_validate_stream(compiled, data.p, data.n, &sr);
                yeptris_validate_report_free(sr);
                int e_verdict = est == YEPTRIS_OK ? 1 : (est == YEPTRIS_ERROR_SCHEMA ? 0 : -1);
                int s_verdict = sst == YEPTRIS_OK ? 1 : (sst == YEPTRIS_ERROR_SCHEMA ? 0 : -1);
                if (e_verdict < 0 || s_verdict < 0 || e_verdict != s_verdict) {
                    mismatches++;
                    if (mismatches <= 10) {
                        printf("STREAM DIFF: %s :: %s :: %s (eager %d/%d stream %d/%d)\n",
                               f.filename().string().c_str(),
                               unquote(member(g, "description")).c_str(),
                               unquote(member(t, "description")).c_str(), (int)est, e_verdict,
                               (int)sst, s_verdict);
                    }
                }
            }
            yeptris_schema_free(compiled);
        }
    }
    printf("stream differential: %ld cases over %ld streamable groups; %ld eager-only groups; "
           "%ld mismatches\n",
           streamed_cases, streamable_groups, eager_groups, mismatches);
    EXPECT_GT(streamed_cases, 0L);
    EXPECT_EQ(mismatches, 0L);
}

} // namespace
