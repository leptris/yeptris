// test_ydoc_stream.cpp — the YAML multi-document stream face (#2032).
// Pins: the strict incremental reader (frames, per-doc spans, line ranges,
// marker flags, error taxonomy, limits, encoding gate), the incremental
// writer (byte-identical to the combined serialization, explicit '...' end
// markers, UTF-16 output, sink aborts, round-trips), and the appended
// explicit_doc_end emit option (size-versioned).
#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <yeptris.h>
#include <yeptris/docstream.h>
#include <yeptris/json.h>

namespace {

std::string node_value_str(YeptrisNode n) {
    size_t len = 0;
    const char* v = yeptris_node_value(n, &len);
    return v != nullptr ? std::string(v, len) : std::string();
}

std::string node_tag_str(YeptrisNode n) {
    size_t len = 0;
    const char* v = yeptris_node_tag(n, &len);
    return v != nullptr ? std::string(v, len) : std::string();
}

std::string node_anchor_str(YeptrisNode n) {
    size_t len = 0;
    const char* v = yeptris_node_anchor(n, &len);
    return v != nullptr ? std::string(v, len) : std::string();
}

bool node_eq_impl(YeptrisNode a, YeptrisNode b, bool compare_style) {
    if (a == nullptr || b == nullptr) {
        return a == b;
    }
    if (yeptris_node_kind(a) != yeptris_node_kind(b)) {
        return false;
    }
    if (node_value_str(a) != node_value_str(b)) {
        return false;
    }
    if (node_tag_str(a) != node_tag_str(b)) {
        return false;
    }
    if (node_anchor_str(a) != node_anchor_str(b)) {
        return false;
    }
    if (compare_style && yeptris_node_style(a) != yeptris_node_style(b)) {
        return false;
    }
    switch (yeptris_node_kind(a)) {
    case YEPTRIS_NODE_SCALAR:
        return true;
    case YEPTRIS_NODE_SEQUENCE: {
        size_t na = yeptris_node_seq_count(a);
        size_t nb = yeptris_node_seq_count(b);
        if (na != nb) {
            return false;
        }
        for (size_t i = 0; i < na; i++) {
            if (!node_eq_impl(yeptris_node_seq_at(a, i), yeptris_node_seq_at(b, i),
                              compare_style)) {
                return false;
            }
        }
        return true;
    }
    case YEPTRIS_NODE_MAPPING: {
        size_t na = yeptris_node_map_count(a);
        size_t nb = yeptris_node_map_count(b);
        if (na != nb) {
            return false;
        }
        for (size_t i = 0; i < na; i++) {
            YeptrisNode ka = nullptr, va = nullptr, kb = nullptr, vb = nullptr;
            if (yeptris_node_map_at(a, i, &ka, &va) != 0 ||
                yeptris_node_map_at(b, i, &kb, &vb) != 0) {
                return false;
            }
            if (!node_eq_impl(ka, kb, compare_style) || !node_eq_impl(va, vb, compare_style)) {
                return false;
            }
        }
        return true;
    }
    case YEPTRIS_NODE_ALIAS: {
        YeptrisNode ta = yeptris_node_alias_target(a);
        YeptrisNode tb = yeptris_node_alias_target(b);
        if (ta == nullptr || tb == nullptr) {
            return ta == tb;
        }
        if (yeptris_node_kind(ta) != yeptris_node_kind(tb)) {
            return false;
        }
        if (yeptris_node_kind(ta) == YEPTRIS_NODE_SCALAR ||
            yeptris_node_kind(ta) == YEPTRIS_NODE_ALIAS) {
            return node_value_str(ta) == node_value_str(tb);
        }
        return true;
    }
    }
    return false;
}

bool node_eq(YeptrisNode a, YeptrisNode b) {
    return node_eq_impl(a, b, true);
}

bool node_eq_loose(YeptrisNode a, YeptrisNode b) {
    return node_eq_impl(a, b, false);
}

struct ReaderWalk {
    struct Step {
        YeptrisStatus status;
        uint32_t line;
        uint32_t col;
    };
    std::vector<YeptrisDocument> docs;
    std::vector<YeptrisDocSpan> spans;
    std::vector<Step> steps;
    std::string active;

    ReaderWalk() {}
    ReaderWalk(const ReaderWalk&) = delete;
    ReaderWalk& operator=(const ReaderWalk&) = delete;
    ReaderWalk(ReaderWalk&& o) noexcept
        : docs(std::move(o.docs)), spans(std::move(o.spans)), steps(std::move(o.steps)),
          active(std::move(o.active)) {
        o.docs.clear();
    }
    ~ReaderWalk() {
        for (size_t i = 0; i < docs.size(); i++) {
            yeptris_document_free(docs[i]);
        }
    }

    std::string span_bytes(size_t i) const {
        if (i >= spans.size()) {
            return std::string();
        }
        if (spans[i].off > active.size() || spans[i].len > active.size() - spans[i].off) {
            return std::string("<oob>");
        }
        return active.substr(spans[i].off, spans[i].len);
    }
};

ReaderWalk walk_stream(const std::string& src, const YeptrisYdocOptions* opts = nullptr) {
    ReaderWalk w;
    yeptris_ydoc_reader* r = yeptris_ydoc_reader_new(src.data(), src.size(), opts);
    if (r == nullptr) {
        return w;
    }
    const char* b = nullptr;
    size_t bl = 0;
    yeptris_ydoc_reader_buffer(r, &b, &bl);
    if (b != nullptr) {
        w.active.assign(b, bl);
    }
    for (int guard = 0; guard < 20000; guard++) {
        YeptrisDocument d = nullptr;
        YeptrisDocSpan sp;
        memset(&sp, 0, sizeof(sp));
        YeptrisStatus st = yeptris_ydoc_reader_next(r, &d, &sp);
        uint32_t l = 0, c = 0;
        yeptris_ydoc_reader_status(r, &l, &c);
        w.steps.push_back(ReaderWalk::Step{st, l, c});
        if (st == YEPTRIS_OK) {
            if (d == nullptr) {
                break;
            }
            w.docs.push_back(d);
            w.spans.push_back(sp);
        } else {
            if (d != nullptr) {
                yeptris_document_free(d);
            }
        }
    }
    yeptris_ydoc_reader_free(r);
    return w;
}

void expect_matches_combined(const ReaderWalk& w, const std::string& src) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument combined = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(combined, nullptr);
    ASSERT_EQ(yeptris_document_count(combined), w.docs.size());
    for (size_t i = 0; i < w.docs.size(); i++) {
        YeptrisNode a = yeptris_document_root(w.docs[i], 0);
        YeptrisNode b = yeptris_document_root(combined, i);
        EXPECT_TRUE(node_eq(a, b)) << "document " << i;
    }
    yeptris_document_free(combined);
}

struct BufSink {
    std::string out;
    size_t calls = 0;
    size_t limit = static_cast<size_t>(-1);
    int fail_from_call = -1; /* 0-based call index that aborts */
    bool abort_now = false;
};

int collect_sink(void* ctx, const char* bytes, size_t len) {
    BufSink* s = static_cast<BufSink*>(ctx);
    s->calls++;
    if (s->abort_now) {
        return 1;
    }
    if (s->fail_from_call >= 0 && static_cast<int>(s->calls - 1) >= s->fail_from_call) {
        return 1;
    }
    if (s->out.size() + len > s->limit) {
        return 1;
    }
    s->out.append(bytes, len);
    return 0;
}

std::string emit_bytes(YeptrisDocument doc, const yeptris_emit_options* opts) {
    size_t len = 0;
    char* out = yeptris_serialize_ex(doc, opts, &len);
    if (out == nullptr) {
        return std::string();
    }
    std::string s(out, len);
    yeptris_free(out);
    return s;
}

yeptris_emit_options default_emit_opts() {
    yeptris_emit_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    return opts;
}

} // namespace

/* ---- reader: frames, spans and markers -------------------------------- */

TEST(YdocRead, SingleDocument) {
    const std::string src = "a: 1\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 1u);
    EXPECT_EQ(w.steps.size(), 2u);
    EXPECT_EQ(w.steps[0].status, YEPTRIS_OK);
    EXPECT_EQ(w.steps[0].line, 0u);
    EXPECT_EQ(w.steps[0].col, 0u);
    EXPECT_EQ(w.steps[1].status, YEPTRIS_OK);
    EXPECT_EQ(w.steps[1].line, 0u);
    EXPECT_EQ(w.steps[1].col, 0u);
    const YeptrisDocSpan& sp = w.spans[0];
    EXPECT_EQ(sp.index, 0u);
    EXPECT_EQ(sp.off, 0u);
    EXPECT_EQ(sp.len, 4u);
    EXPECT_EQ(sp.first_line, 1u);
    EXPECT_EQ(sp.last_line, 1u);
    EXPECT_EQ(sp.markers, 0u);
    EXPECT_EQ(w.span_bytes(0), "a: 1");
    EXPECT_EQ(w.active, src);
    expect_matches_combined(w, src);
}

TEST(YdocRead, SingleDocumentNoTrailingNewline) {
    const std::string src = "a: 1";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 1u);
    EXPECT_EQ(w.spans[0].off, 0u);
    EXPECT_EQ(w.spans[0].len, 4u);
    EXPECT_EQ(w.span_bytes(0), "a: 1");
    expect_matches_combined(w, src);
}

TEST(YdocRead, MultiStreamWithAndWithoutMarkers) {
    const std::string src = "a: 1\n---\nb: 2\n---\nc: 3\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 3u);
    EXPECT_EQ(w.span_bytes(0), "a: 1");
    EXPECT_EQ(w.spans[0].off, 0u);
    EXPECT_EQ(w.spans[0].len, 4u);
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 1u);
    EXPECT_EQ(w.spans[0].markers, 0u);
    EXPECT_EQ(w.spans[1].index, 1u);
    EXPECT_EQ(w.spans[1].off, 5u);
    EXPECT_EQ(w.spans[1].len, 8u);
    EXPECT_EQ(w.spans[1].first_line, 2u);
    EXPECT_EQ(w.spans[1].last_line, 3u);
    EXPECT_EQ(w.spans[1].markers, static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START));
    EXPECT_EQ(w.span_bytes(1), "---\nb: 2");
    EXPECT_EQ(w.spans[2].index, 2u);
    EXPECT_EQ(w.spans[2].off, 14u);
    EXPECT_EQ(w.spans[2].len, 8u);
    EXPECT_EQ(w.spans[2].first_line, 4u);
    EXPECT_EQ(w.spans[2].last_line, 5u);
    EXPECT_EQ(w.spans[2].markers, static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START));
    EXPECT_EQ(w.span_bytes(2), "---\nc: 3");
    expect_matches_combined(w, src);
}

TEST(YdocRead, ExplicitStartAndEndMarkers) {
    const std::string src = "---\na: 1\n...\n---\nb: 2\n...\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 2u);
    EXPECT_EQ(w.span_bytes(0), "---\na: 1\n...");
    EXPECT_EQ(w.spans[0].off, 0u);
    EXPECT_EQ(w.spans[0].len, 12u);
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 3u);
    EXPECT_EQ(w.spans[0].markers,
              static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START | YEPTRIS_DOC_MARKER_END));
    EXPECT_EQ(w.spans[1].index, 1u);
    EXPECT_EQ(w.spans[1].off, 13u);
    EXPECT_EQ(w.spans[1].len, 12u);
    EXPECT_EQ(w.spans[1].first_line, 4u);
    EXPECT_EQ(w.spans[1].last_line, 6u);
    EXPECT_EQ(w.spans[1].markers,
              static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START | YEPTRIS_DOC_MARKER_END));
    EXPECT_EQ(w.span_bytes(1), "---\nb: 2\n...");
    expect_matches_combined(w, src);

    /* implicit start + explicit end: the '...' line joins the document's
     * frame and the END flag is set without START */
    const std::string src2 = "a: 1\n...\n";
    ReaderWalk w2 = walk_stream(src2);
    ASSERT_EQ(w2.docs.size(), 1u);
    EXPECT_EQ(w2.span_bytes(0), "a: 1\n...");
    EXPECT_EQ(w2.spans[0].off, 0u);
    EXPECT_EQ(w2.spans[0].len, 8u);
    EXPECT_EQ(w2.spans[0].first_line, 1u);
    EXPECT_EQ(w2.spans[0].last_line, 2u);
    EXPECT_EQ(w2.spans[0].markers, static_cast<uint32_t>(YEPTRIS_DOC_MARKER_END));
    expect_matches_combined(w2, src2);
}

TEST(YdocRead, Directives) {
    const std::string src = "%YAML 1.2\n---\na: 1\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 1u);
    EXPECT_EQ(w.span_bytes(0), "%YAML 1.2\n---\na: 1");
    EXPECT_EQ(w.spans[0].off, 0u);
    EXPECT_EQ(w.spans[0].len, 18u);
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 3u);
    EXPECT_EQ(w.spans[0].markers,
              static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START | YEPTRIS_DOC_MARKER_DIRECTIVE));
    expect_matches_combined(w, src);
}

TEST(YdocRead, TagDirectiveIsPreservedAndFramed) {
    const std::string src = "%YAML 1.2\n---\na: 1\n...\n"
                            "%TAG !e! tag:example.com,2000:\n---\nx: !e!foo 1\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 2u);
    EXPECT_EQ(w.spans[0].markers,
              static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START | YEPTRIS_DOC_MARKER_END |
                                    YEPTRIS_DOC_MARKER_DIRECTIVE));
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 4u);
    EXPECT_EQ(w.span_bytes(0), "%YAML 1.2\n---\na: 1\n...");
    EXPECT_EQ(w.spans[1].index, 1u);
    EXPECT_EQ(w.spans[1].first_line, 5u);
    EXPECT_EQ(w.spans[1].last_line, 7u);
    EXPECT_EQ(w.spans[1].markers,
              static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START | YEPTRIS_DOC_MARKER_DIRECTIVE));
    EXPECT_EQ(w.span_bytes(1), "%TAG !e! tag:example.com,2000:\n---\nx: !e!foo 1");
    YeptrisNode root = yeptris_document_root(w.docs[1], 0);
    ASSERT_NE(root, nullptr);
    YeptrisNode x = yeptris_node_map_get(root, "x", 1);
    ASSERT_NE(x, nullptr);
    EXPECT_EQ(node_tag_str(x), "tag:example.com,2000:foo");
    EXPECT_EQ(node_value_str(x), "1");
    expect_matches_combined(w, src);
}

TEST(YdocRead, EmptyDocumentsConsumeIndexes) {
    const std::string src = "---\n---\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 2u);
    EXPECT_EQ(w.span_bytes(0), "---");
    EXPECT_EQ(w.spans[0].off, 0u);
    EXPECT_EQ(w.spans[0].len, 3u);
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 1u);
    EXPECT_EQ(w.spans[0].markers, static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START));
    EXPECT_EQ(w.span_bytes(1), "---");
    EXPECT_EQ(w.spans[1].off, 4u);
    EXPECT_EQ(w.spans[1].len, 3u);
    EXPECT_EQ(w.spans[1].first_line, 2u);
    EXPECT_EQ(w.spans[1].last_line, 2u);
    EXPECT_EQ(w.spans[1].markers, static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START));
    expect_matches_combined(w, src);

    const std::string src2 = "---\n...\n";
    ReaderWalk w2 = walk_stream(src2);
    ASSERT_EQ(w2.docs.size(), 1u);
    EXPECT_EQ(w2.span_bytes(0), "---\n...");
    EXPECT_EQ(w2.spans[0].off, 0u);
    EXPECT_EQ(w2.spans[0].len, 7u);
    EXPECT_EQ(w2.spans[0].first_line, 1u);
    EXPECT_EQ(w2.spans[0].last_line, 2u);
    EXPECT_EQ(w2.spans[0].markers,
              static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START | YEPTRIS_DOC_MARKER_END));
    expect_matches_combined(w2, src2);
}

TEST(YdocRead, CommentsOnlyStreamHasNoDocuments) {
    const std::string src = "# hi\n\n# bye\n";
    ReaderWalk w = walk_stream(src);
    EXPECT_EQ(w.docs.size(), 0u);
    ASSERT_EQ(w.steps.size(), 1u);
    EXPECT_EQ(w.steps[0].status, YEPTRIS_OK);
    EXPECT_EQ(w.steps[0].line, 0u);
    EXPECT_EQ(w.steps[0].col, 0u);
}

TEST(YdocRead, InterDocumentGapsBelongToNoFrame) {
    const std::string src = "a: 1\n\n# gap\n---\nb: 2\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 2u);
    EXPECT_EQ(w.span_bytes(0), "a: 1");
    EXPECT_EQ(w.spans[0].off, 0u);
    EXPECT_EQ(w.spans[0].len, 4u);
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 1u);
    EXPECT_EQ(w.span_bytes(1), "---\nb: 2");
    EXPECT_EQ(w.spans[1].off, 12u);
    EXPECT_EQ(w.spans[1].len, 8u);
    EXPECT_EQ(w.spans[1].first_line, 4u);
    EXPECT_EQ(w.spans[1].last_line, 5u);
    expect_matches_combined(w, src);

    /* leading comments before the first content line are excluded */
    const std::string src2 = "# lead\na: 1\n";
    ReaderWalk w2 = walk_stream(src2);
    ASSERT_EQ(w2.docs.size(), 1u);
    EXPECT_EQ(w2.span_bytes(0), "a: 1");
    EXPECT_EQ(w2.spans[0].off, 7u);
    EXPECT_EQ(w2.spans[0].len, 4u);
    EXPECT_EQ(w2.spans[0].first_line, 2u);
    EXPECT_EQ(w2.spans[0].last_line, 2u);
    expect_matches_combined(w2, src2);

    /* trailing comments after the last content line are excluded */
    const std::string src3 = "a: 1\n# tail\n";
    ReaderWalk w3 = walk_stream(src3);
    ASSERT_EQ(w3.docs.size(), 1u);
    EXPECT_EQ(w3.span_bytes(0), "a: 1");
    EXPECT_EQ(w3.spans[0].first_line, 1u);
    EXPECT_EQ(w3.spans[0].last_line, 1u);
    expect_matches_combined(w3, src3);
}

TEST(YdocRead, PreservesTagsAnchorsAliasesAndMergeKeys) {
    const std::string doc0 = "base: &base\n"
                             "  x: 1\n"
                             "ref:\n"
                             "  <<: *base\n"
                             "  y: 2\n"
                             "tagged: !!str 42\n"
                             "custom: !t [1, 2]\n"
                             "alias: *base\n";
    const std::string doc1 = "---\nseq: &s [a, b]\nagain: *s\n";
    const std::string src = doc0 + doc1;
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 2u);

    YeptrisNode root = yeptris_document_root(w.docs[0], 0);
    ASSERT_NE(root, nullptr);
    YeptrisNode base = yeptris_node_map_get(root, "base", 4);
    ASSERT_NE(base, nullptr);
    EXPECT_EQ(yeptris_node_kind(base), YEPTRIS_NODE_MAPPING);
    EXPECT_EQ(node_anchor_str(base), "base");

    /* the merge key: a plain "<<" scalar key (no tag) whose value is the
     * alias node; the engine keeps the pair in the mapping today */
    YeptrisNode ref = yeptris_node_map_get(root, "ref", 3);
    ASSERT_NE(ref, nullptr);
    EXPECT_EQ(yeptris_node_map_count(ref), 2u);
    YeptrisNode k0 = nullptr, v0 = nullptr;
    ASSERT_EQ(yeptris_node_map_at(ref, 0, &k0, &v0), 0);
    EXPECT_EQ(yeptris_node_kind(k0), YEPTRIS_NODE_SCALAR);
    EXPECT_EQ(node_value_str(k0), "<<");
    EXPECT_EQ(node_tag_str(k0), "");
    EXPECT_EQ(yeptris_node_kind(v0), YEPTRIS_NODE_ALIAS);
    EXPECT_EQ(node_value_str(v0), "base");
    YeptrisNode tgt = yeptris_node_alias_target(v0);
    ASSERT_NE(tgt, nullptr);
    EXPECT_EQ(yeptris_node_id(tgt), yeptris_node_id(base));
    YeptrisNode k1 = nullptr, v1 = nullptr;
    ASSERT_EQ(yeptris_node_map_at(ref, 1, &k1, &v1), 0);
    EXPECT_EQ(node_value_str(k1), "y");
    EXPECT_EQ(node_value_str(v1), "2");

    YeptrisNode tagged = yeptris_node_map_get(root, "tagged", 6);
    ASSERT_NE(tagged, nullptr);
    EXPECT_EQ(node_tag_str(tagged), "tag:yaml.org,2002:str");
    EXPECT_EQ(node_value_str(tagged), "42");

    YeptrisNode custom = yeptris_node_map_get(root, "custom", 6);
    ASSERT_NE(custom, nullptr);
    EXPECT_EQ(yeptris_node_kind(custom), YEPTRIS_NODE_SEQUENCE);
    EXPECT_EQ(node_tag_str(custom), "!t");
    EXPECT_EQ(yeptris_node_seq_count(custom), 2u);

    YeptrisNode alias = yeptris_node_map_get(root, "alias", 5);
    ASSERT_NE(alias, nullptr);
    EXPECT_EQ(yeptris_node_kind(alias), YEPTRIS_NODE_ALIAS);
    EXPECT_EQ(node_value_str(alias), "base");
    YeptrisNode atgt = yeptris_node_alias_target(alias);
    ASSERT_NE(atgt, nullptr);
    EXPECT_EQ(yeptris_node_id(atgt), yeptris_node_id(base));

    YeptrisNode root1 = yeptris_document_root(w.docs[1], 0);
    ASSERT_NE(root1, nullptr);
    YeptrisNode seq = yeptris_node_map_get(root1, "seq", 3);
    ASSERT_NE(seq, nullptr);
    EXPECT_EQ(node_anchor_str(seq), "s");
    YeptrisNode again = yeptris_node_map_get(root1, "again", 5);
    ASSERT_NE(again, nullptr);
    EXPECT_EQ(yeptris_node_kind(again), YEPTRIS_NODE_ALIAS);
    YeptrisNode stgt = yeptris_node_alias_target(again);
    ASSERT_NE(stgt, nullptr);
    EXPECT_EQ(yeptris_node_id(stgt), yeptris_node_id(seq));

    expect_matches_combined(w, src);
}

/* ---- reader: errors, limits, encodings -------------------------------- */

TEST(YdocRead, MalformedSecondDocumentStopsReader) {
    const std::string src = "--- ok\n--- {{{{ bad\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 1u);
    EXPECT_EQ(node_value_str(yeptris_document_root(w.docs[0], 0)), "ok");
    ASSERT_EQ(w.steps.size(), 3u);
    EXPECT_EQ(w.steps[0].status, YEPTRIS_OK);
    EXPECT_EQ(w.steps[1].status, YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(w.steps[1].line, 3u); /* the failing document's stream line */
    EXPECT_EQ(w.steps[1].col, 1u);
    EXPECT_EQ(w.steps[2].status, YEPTRIS_OK); /* strict: later calls are OK+NULL */
}

TEST(YdocRead, ErrorChannelCarriesFailingDocumentPosition) {
    const std::string src = "--- ok\n--- {{{{ bad\n";
    yeptris_ydoc_reader* r = yeptris_ydoc_reader_new(src.data(), src.size(), nullptr);
    ASSERT_NE(r, nullptr);
    YeptrisDocument d = nullptr;
    YeptrisDocSpan sp;
    ASSERT_EQ(yeptris_ydoc_reader_next(r, &d, &sp), YEPTRIS_OK);
    ASSERT_NE(d, nullptr);
    yeptris_document_free(d);

    d = nullptr;
    EXPECT_EQ(yeptris_ydoc_reader_next(r, &d, &sp), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(d, nullptr);
    uint32_t l = 0, c = 0;
    const char* msg = yeptris_last_error(&l, &c);
    EXPECT_EQ(l, 3u);
    EXPECT_EQ(c, 1u);
    EXPECT_GT(strlen(msg), 0u);
    uint32_t sl = 0, sc = 0;
    EXPECT_EQ(yeptris_ydoc_reader_status(r, &sl, &sc), YEPTRIS_ERROR_PARSE);
    EXPECT_EQ(sl, 3u);
    EXPECT_EQ(sc, 1u);

    d = nullptr;
    EXPECT_EQ(yeptris_ydoc_reader_next(r, &d, &sp), YEPTRIS_OK);
    EXPECT_EQ(d, nullptr);
    EXPECT_EQ(yeptris_ydoc_reader_status(r, &sl, &sc), YEPTRIS_OK);
    EXPECT_EQ(sl, 0u);
    EXPECT_EQ(sc, 0u);
    yeptris_ydoc_reader_free(r);
}

TEST(YdocRead, DepthFailureHonorsParseOptionsMaxDepth) {
    YeptrisParseOptions popts;
    memset(&popts, 0, sizeof(popts));
    popts.max_depth = 3;
    YeptrisYdocOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.parse = &popts;
    const std::string src = "--- ok\n--- [1, [2, [3, [4]]]]\n";
    ReaderWalk w = walk_stream(src, &opts);
    ASSERT_EQ(w.docs.size(), 1u);
    ASSERT_EQ(w.steps.size(), 3u);
    EXPECT_EQ(w.steps[1].status, YEPTRIS_ERROR_DEPTH);
    EXPECT_EQ(w.steps[1].line, 2u);
    EXPECT_GT(w.steps[1].col, 0u);
    EXPECT_EQ(w.steps[2].status, YEPTRIS_OK);

    /* without the capped parse options the same stream reads fine */
    ReaderWalk w2 = walk_stream(src);
    EXPECT_EQ(w2.docs.size(), 2u);

    /* the size-versioned gate: a caller struct that stops before the
     * parse pointer is read as the defaults (the depth cap is ignored) */
    memset(&opts, 0, sizeof(opts));
    opts.parse = &popts;
    opts.size = static_cast<uint32_t>(offsetof(YeptrisYdocOptions, parse));
    ReaderWalk w3 = walk_stream(src, &opts);
    EXPECT_EQ(w3.docs.size(), 2u);
    for (size_t i = 0; i < w3.steps.size(); i++) {
        EXPECT_EQ(w3.steps[i].status, YEPTRIS_OK);
    }
}

TEST(YdocRead, MaxDocumentsLimit) {
    const std::string src = "--- a\n--- b\n--- c\n";
    YeptrisYdocOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.max_documents = 2;
    ReaderWalk w = walk_stream(src, &opts);
    ASSERT_EQ(w.docs.size(), 2u);
    ASSERT_EQ(w.steps.size(), 4u);
    EXPECT_EQ(w.steps[0].status, YEPTRIS_OK);
    EXPECT_EQ(w.steps[1].status, YEPTRIS_OK);
    EXPECT_EQ(w.steps[2].status, YEPTRIS_ERROR_LIMIT);
    EXPECT_EQ(w.steps[2].line, 3u); /* start of the over-limit document */
    EXPECT_EQ(w.steps[2].col, 1u);
    EXPECT_EQ(w.steps[3].status, YEPTRIS_OK); /* stops after the limit */
    EXPECT_EQ(w.docs[0] != nullptr, true);
    EXPECT_EQ(node_value_str(yeptris_document_root(w.docs[0], 0)), "a");
    EXPECT_EQ(node_value_str(yeptris_document_root(w.docs[1], 0)), "b");

    /* a limit that exactly covers the stream never trips */
    opts.max_documents = 3;
    ReaderWalk w2 = walk_stream(src, &opts);
    EXPECT_EQ(w2.docs.size(), 3u);
    for (size_t i = 0; i < w2.steps.size(); i++) {
        EXPECT_EQ(w2.steps[i].status, YEPTRIS_OK);
    }

    /* the size-versioned gate: a caller struct that stops before
     * max_documents is read as unlimited */
    opts.max_documents = 1;
    opts.size = static_cast<uint32_t>(offsetof(YeptrisYdocOptions, max_documents));
    ReaderWalk w3 = walk_stream(src, &opts);
    EXPECT_EQ(w3.docs.size(), 3u);
    for (size_t i = 0; i < w3.steps.size(); i++) {
        EXPECT_EQ(w3.steps[i].status, YEPTRIS_OK);
    }

    /* reserved must be 0; negative limits are rejected */
    opts.size = sizeof(opts);
    opts.max_documents = 0;
    opts.reserved = 1;
    EXPECT_EQ(yeptris_ydoc_reader_new(src.data(), src.size(), &opts), nullptr);
    opts.reserved = 0;
    opts.max_documents = -1;
    EXPECT_EQ(yeptris_ydoc_reader_new(src.data(), src.size(), &opts), nullptr);
}

TEST(YdocRead, Utf16StreamsDecodeAndSpansIndexActiveBuffer) {
    /* "a: 1\n---\nb: 2\n" as UTF-16LE with BOM */
    static const unsigned char le[] = {0xFF, 0xFE, 'a', 0, ':', 0, ' ', 0, '1',  0,
                                       '\n', 0,    '-', 0, '-', 0, '-', 0, '\n', 0,
                                       'b',  0,    ':', 0, ' ', 0, '2', 0, '\n', 0};
    ReaderWalk w = walk_stream(std::string(reinterpret_cast<const char*>(le), sizeof(le)));
    ASSERT_EQ(w.docs.size(), 2u);
    EXPECT_EQ(w.active, "a: 1\n---\nb: 2\n");
    EXPECT_EQ(w.span_bytes(0), "a: 1");
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 1u);
    EXPECT_EQ(w.span_bytes(1), "---\nb: 2");
    EXPECT_EQ(w.spans[1].first_line, 2u);
    EXPECT_EQ(w.spans[1].last_line, 3u);

    /* UTF-16BE with BOM */
    static const unsigned char be[] = {0xFE, 0xFF, 0, 'a', 0, ':', 0, ' ', 0, '1',
                                       0,    '\n', 0, '-', 0, '-', 0, '-', 0, '\n',
                                       0,    'b',  0, ':', 0, ' ', 0, '2', 0, '\n'};
    ReaderWalk wb = walk_stream(std::string(reinterpret_cast<const char*>(be), sizeof(be)));
    ASSERT_EQ(wb.docs.size(), 2u);
    EXPECT_EQ(wb.span_bytes(0), "a: 1");
    EXPECT_EQ(wb.span_bytes(1), "---\nb: 2");
}

TEST(YdocRead, Utf8BomStreamSpansIndexActiveBuffer) {
    const std::string src = std::string("\xEF\xBB\xBF", 3) + "a: 1\n---\nb: 2\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 2u);
    EXPECT_EQ(w.active, src); /* the caller's bytes stay the active buffer */
    EXPECT_EQ(w.span_bytes(0), "a: 1");
    EXPECT_EQ(w.spans[0].off, 3u);
    EXPECT_EQ(w.spans[0].len, 4u);
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 1u);
    EXPECT_EQ(w.span_bytes(1), "---\nb: 2");
    EXPECT_EQ(w.spans[1].off, 8u);
    EXPECT_EQ(w.spans[1].len, 8u);
    EXPECT_EQ(w.spans[1].first_line, 2u);
    EXPECT_EQ(w.spans[1].last_line, 3u);
}

TEST(YdocRead, DocumentAfterExplicitEndGap) {
    const std::string src = "a: 1\n...\n# gap\n---\nb: 2\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 2u);
    EXPECT_EQ(w.span_bytes(0), "a: 1\n...");
    EXPECT_EQ(w.spans[0].len, 8u);
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 2u);
    EXPECT_EQ(w.spans[0].markers, static_cast<uint32_t>(YEPTRIS_DOC_MARKER_END));
    EXPECT_EQ(w.span_bytes(1), "---\nb: 2");
    EXPECT_EQ(w.spans[1].off, 15u);
    EXPECT_EQ(w.spans[1].len, 8u);
    EXPECT_EQ(w.spans[1].first_line, 4u);
    EXPECT_EQ(w.spans[1].last_line, 5u);
    EXPECT_EQ(w.spans[1].markers, static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START));
    expect_matches_combined(w, src);
}

TEST(YdocRead, MarkerOnlyStreamsAndInlineScalars) {
    /* a lone '...' is not a document */
    ReaderWalk only_end = walk_stream("...\n");
    EXPECT_EQ(only_end.docs.size(), 0u);
    ASSERT_EQ(only_end.steps.size(), 1u);
    EXPECT_EQ(only_end.steps[0].status, YEPTRIS_OK);

    /* scalar roots riding the marker line ('--- 42') */
    const std::string src = "--- 42\n---\n43\n";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 2u);
    EXPECT_EQ(w.span_bytes(0), "--- 42");
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 1u);
    EXPECT_EQ(w.spans[0].markers, static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START));
    EXPECT_EQ(w.span_bytes(1), "---\n43");
    EXPECT_EQ(w.spans[1].off, 7u);
    EXPECT_EQ(w.spans[1].first_line, 2u);
    EXPECT_EQ(w.spans[1].last_line, 3u);
    EXPECT_EQ(node_value_str(yeptris_document_root(w.docs[0], 0)), "42");
    EXPECT_EQ(node_value_str(yeptris_document_root(w.docs[1], 0)), "43");
    expect_matches_combined(w, src);
}

TEST(YdocRead, MalformedUtf16IsStreamFatalEncoding) {
    static const unsigned char bad[] = {0xFF, 0xFE, 'a'}; /* odd unit count */
    yeptris_ydoc_reader* r =
        yeptris_ydoc_reader_new(reinterpret_cast<const char*>(bad), sizeof(bad), nullptr);
    ASSERT_NE(r, nullptr);
    YeptrisDocument d = nullptr;
    YeptrisDocSpan sp;
    EXPECT_EQ(yeptris_ydoc_reader_next(r, &d, &sp), YEPTRIS_ERROR_ENCODING);
    EXPECT_EQ(d, nullptr);
    uint32_t l = 0, c = 0;
    EXPECT_EQ(yeptris_ydoc_reader_status(r, &l, &c), YEPTRIS_ERROR_ENCODING);
    EXPECT_EQ(l, 1u);
    EXPECT_EQ(c, 1u);
    d = nullptr;
    EXPECT_EQ(yeptris_ydoc_reader_next(r, &d, &sp), YEPTRIS_OK);
    EXPECT_EQ(d, nullptr);
    yeptris_ydoc_reader_free(r);
}

TEST(YdocRead, DocumentsOutliveTheReaderOwnedBuffer) {
    static const unsigned char in[] = {0xFF, 0xFE, 'a', 0, ':', 0, ' ', 0, '1',  0,
                                       '\n', 0,    '-', 0, '-', 0, '-', 0, '\n', 0,
                                       'b',  0,    ':', 0, ' ', 0, '2', 0, '\n', 0};
    yeptris_ydoc_reader* r =
        yeptris_ydoc_reader_new(reinterpret_cast<const char*>(in), sizeof(in), nullptr);
    ASSERT_NE(r, nullptr);
    const char* b = nullptr;
    size_t bl = 0;
    ASSERT_EQ(yeptris_ydoc_reader_buffer(r, &b, &bl), YEPTRIS_OK);
    EXPECT_NE(b, reinterpret_cast<const char*>(in));
    EXPECT_EQ(bl, 14u);
    YeptrisDocument docs[2] = {nullptr, nullptr};
    size_t n = 0;
    for (;;) {
        YeptrisDocument d = nullptr;
        YeptrisDocSpan sp;
        YeptrisStatus st = yeptris_ydoc_reader_next(r, &d, &sp);
        ASSERT_EQ(st, YEPTRIS_OK);
        if (d == nullptr) {
            break;
        }
        ASSERT_LT(n, 2u);
        EXPECT_EQ(std::string(b + sp.off, sp.len), n == 0 ? "a: 1" : "---\nb: 2");
        docs[n++] = d;
    }
    ASSERT_EQ(n, 2u);
    yeptris_ydoc_reader_free(r); /* the documents must survive this */
    for (size_t i = 0; i < n; i++) {
        size_t len = 0;
        char* out = yeptris_serialize(docs[i], &len);
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(std::string(out, len), i == 0 ? "a: 1\n" : "b: 2\n");
        yeptris_free(out);
        yeptris_document_free(docs[i]);
    }
}

TEST(YdocRead, NelBreaksNormalizeIntoTheActiveBuffer) {
    const std::string src = "a: 1\xC2\x85"
                            "---\xC2\x85"
                            "b: 2\xC2\x85";
    ReaderWalk w = walk_stream(src);
    ASSERT_EQ(w.docs.size(), 2u);
    EXPECT_NE(w.active, src);
    EXPECT_EQ(w.span_bytes(0), "a: 1");
    EXPECT_EQ(w.spans[0].first_line, 1u);
    EXPECT_EQ(w.spans[0].last_line, 1u);
    EXPECT_EQ(w.span_bytes(1), "---\nb: 2");
    EXPECT_EQ(w.spans[1].first_line, 2u);
    EXPECT_EQ(w.spans[1].last_line, 3u);
}

TEST(YdocRead, ApiArgumentsAndStatus) {
    const std::string src = "a: 1\n";
    EXPECT_EQ(yeptris_ydoc_reader_new(nullptr, 5, nullptr), nullptr);
    YeptrisDocument d = nullptr;
    EXPECT_EQ(yeptris_ydoc_reader_next(nullptr, &d, nullptr), YEPTRIS_ERROR_ARG);
    yeptris_ydoc_reader* r = yeptris_ydoc_reader_new(src.data(), src.size(), nullptr);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(yeptris_ydoc_reader_next(r, nullptr, nullptr), YEPTRIS_ERROR_ARG);
    uint32_t l = 0, c = 0;
    EXPECT_EQ(yeptris_ydoc_reader_status(nullptr, &l, &c), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_ydoc_reader_status(r, &l, &c), YEPTRIS_OK);
    EXPECT_EQ(l, 0u);
    EXPECT_EQ(c, 0u);
    const char* b = nullptr;
    size_t bl = 0;
    EXPECT_EQ(yeptris_ydoc_reader_buffer(r, &b, &bl), YEPTRIS_OK);
    EXPECT_EQ(b, src.data());
    EXPECT_EQ(bl, src.size());
    EXPECT_EQ(yeptris_ydoc_reader_buffer(nullptr, &b, &bl), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_ydoc_reader_buffer(r, nullptr, &bl), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_ydoc_reader_buffer(r, &b, nullptr), YEPTRIS_ERROR_ARG);
    /* span may be NULL; the document is still returned */
    YeptrisDocument rd = nullptr;
    EXPECT_EQ(yeptris_ydoc_reader_next(r, &rd, nullptr), YEPTRIS_OK);
    ASSERT_NE(rd, nullptr);
    yeptris_document_free(rd);
    rd = nullptr;
    EXPECT_EQ(yeptris_ydoc_reader_next(r, &rd, nullptr), YEPTRIS_OK);
    EXPECT_EQ(rd, nullptr);
    uint32_t nl = 99, nc = 99;
    EXPECT_EQ(yeptris_ydoc_reader_status(r, &nl, &nc), YEPTRIS_OK);
    EXPECT_EQ(nl, 0u);
    EXPECT_EQ(nc, 0u);
    yeptris_ydoc_reader_free(r);
    yeptris_ydoc_reader_free(nullptr);
}

TEST(YdocRead, BoundedLongStream) {
    std::string src;
    const int n = 2000;
    for (int i = 0; i < n; i++) {
        src += "---\nid: ";
        src += std::to_string(i);
        src += "\n";
    }
    auto t0 = std::chrono::steady_clock::now();
    ReaderWalk w = walk_stream(src);
    auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();
    ASSERT_EQ(w.docs.size(), static_cast<size_t>(n));
    for (size_t i = 0; i < w.docs.size(); i++) {
        EXPECT_EQ(w.spans[i].first_line, static_cast<uint32_t>(2 * i + 1));
        EXPECT_EQ(w.spans[i].last_line, static_cast<uint32_t>(2 * i + 2));
        EXPECT_EQ(w.spans[i].markers, static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START));
    }
    YeptrisNode last_root = yeptris_document_root(w.docs.back(), 0);
    YeptrisNode id = yeptris_node_map_get(last_root, "id", 2);
    ASSERT_NE(id, nullptr);
    EXPECT_EQ(node_value_str(id), "1999");
    EXPECT_LT(ms, 30000);
}

/* ---- writer ----------------------------------------------------------- */

TEST(YdocWrite, StreamMatchesCombinedSerialize) {
    const std::string src = "---\na: 1\n---\nb: 2\n---\n- x\n- y\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_EQ(st, YEPTRIS_OK);
    ASSERT_NE(doc, nullptr);
    ASSERT_EQ(yeptris_document_count(doc), 3u);
    const std::string want = emit_bytes(doc, nullptr);

    BufSink sink;
    yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(nullptr, collect_sink, &sink);
    ASSERT_NE(w, nullptr);
    for (size_t i = 0; i < 3; i++) {
        ASSERT_EQ(yeptris_ydoc_writer_document(w, doc, i), YEPTRIS_OK);
    }
    size_t total = 0;
    ASSERT_EQ(yeptris_ydoc_writer_finish(w, &total), YEPTRIS_OK);
    EXPECT_EQ(sink.out, want);
    EXPECT_EQ(total, want.size());
    /* idempotent finish */
    size_t total2 = 0;
    EXPECT_EQ(yeptris_ydoc_writer_finish(w, &total2), YEPTRIS_OK);
    EXPECT_EQ(total2, total);
    yeptris_ydoc_writer_free(w);
    yeptris_document_free(doc);
}

TEST(YdocWrite, SeparateDocumentsFormAStream) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument d0 = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_NE(d0, nullptr);
    YeptrisDocument d1 = yeptris_parse("b: 2\n", 5, &st);
    ASSERT_NE(d1, nullptr);
    BufSink sink;
    yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(nullptr, collect_sink, &sink);
    ASSERT_NE(w, nullptr);
    ASSERT_EQ(yeptris_ydoc_writer_document(w, d0, 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_ydoc_writer_document(w, d1, 0), YEPTRIS_OK);
    size_t total = 0;
    ASSERT_EQ(yeptris_ydoc_writer_finish(w, &total), YEPTRIS_OK);
    EXPECT_EQ(sink.out, "---\na: 1\n---\nb: 2\n");
    EXPECT_EQ(total, sink.out.size());
    yeptris_ydoc_writer_free(w);
    yeptris_document_free(d0);
    yeptris_document_free(d1);
}

TEST(YdocWrite, ExplicitDocEndMatchesSerializeEx) {
    const std::string src = "a: 1\n---\nb: 2\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(doc, nullptr);
    yeptris_emit_options eopts = default_emit_opts();
    eopts.explicit_doc_end = 1;
    const std::string want = emit_bytes(doc, &eopts);
    EXPECT_EQ(want, "---\na: 1\n...\n---\nb: 2\n...\n");

    YeptrisYdocWriteOptions wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.size = sizeof(wopts);
    wopts.emit = &eopts;
    BufSink sink;
    yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(&wopts, collect_sink, &sink);
    ASSERT_NE(w, nullptr);
    ASSERT_EQ(yeptris_ydoc_writer_document(w, doc, 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_ydoc_writer_document(w, doc, 1), YEPTRIS_OK);
    size_t total = 0;
    ASSERT_EQ(yeptris_ydoc_writer_finish(w, &total), YEPTRIS_OK);
    EXPECT_EQ(sink.out, want);
    EXPECT_EQ(total, want.size());

    /* a single-document doc written to a stream still opens with '---' */
    YeptrisDocument single = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_NE(single, nullptr);
    BufSink one;
    yeptris_ydoc_writer* w1 = yeptris_ydoc_writer_new(&wopts, collect_sink, &one);
    ASSERT_NE(w1, nullptr);
    ASSERT_EQ(yeptris_ydoc_writer_document(w1, single, 0), YEPTRIS_OK);
    size_t t1 = 0;
    ASSERT_EQ(yeptris_ydoc_writer_finish(w1, &t1), YEPTRIS_OK);
    EXPECT_EQ(one.out, "---\na: 1\n...\n");
    EXPECT_EQ(t1, one.out.size());
    yeptris_ydoc_writer_free(w1);
    yeptris_document_free(single);
    yeptris_ydoc_writer_free(w);
    yeptris_document_free(doc);
}

TEST(YdocWrite, CanonicalMatchesSerializeEx) {
    const std::string src = "a: 1\n---\n- x\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(doc, nullptr);
    yeptris_emit_options eopts = default_emit_opts();
    eopts.canonical = 1;
    eopts.explicit_doc_end = 1;
    const std::string want = emit_bytes(doc, &eopts);
    YeptrisYdocWriteOptions wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.size = sizeof(wopts);
    wopts.emit = &eopts;
    BufSink sink;
    yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(&wopts, collect_sink, &sink);
    ASSERT_NE(w, nullptr);
    ASSERT_EQ(yeptris_ydoc_writer_document(w, doc, 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_ydoc_writer_document(w, doc, 1), YEPTRIS_OK);
    size_t total = 0;
    ASSERT_EQ(yeptris_ydoc_writer_finish(w, &total), YEPTRIS_OK);
    EXPECT_EQ(sink.out, want);
    EXPECT_EQ(total, want.size());
    yeptris_ydoc_writer_free(w);
    yeptris_document_free(doc);
}

TEST(YdocWrite, Utf16OutputMatchesSerializeEx) {
    const std::string src = "a: 1\n---\nb: 2\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(doc, nullptr);
    const int encs[2] = {YEPTRIS_EMIT_ENCODING_UTF16LE, YEPTRIS_EMIT_ENCODING_UTF16BE};
    for (int i = 0; i < 2; i++) {
        yeptris_emit_options eopts = default_emit_opts();
        eopts.encoding = encs[i];
        const std::string want = emit_bytes(doc, &eopts);
        YeptrisYdocWriteOptions wopts;
        memset(&wopts, 0, sizeof(wopts));
        wopts.size = sizeof(wopts);
        wopts.emit = &eopts;
        BufSink sink;
        yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(&wopts, collect_sink, &sink);
        ASSERT_NE(w, nullptr);
        ASSERT_EQ(yeptris_ydoc_writer_document(w, doc, 0), YEPTRIS_OK);
        ASSERT_EQ(yeptris_ydoc_writer_document(w, doc, 1), YEPTRIS_OK);
        size_t total = 0;
        ASSERT_EQ(yeptris_ydoc_writer_finish(w, &total), YEPTRIS_OK);
        EXPECT_EQ(sink.out, want);
        EXPECT_EQ(total, want.size());
        EXPECT_GE(sink.out.size(), 2u);
        yeptris_ydoc_writer_free(w);
    }
    yeptris_document_free(doc);
}

TEST(YdocWrite, SinkAbortReturnsIoAndFreezesWriter) {
    const std::string src = "a: 1\n---\nb: 2\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(doc, nullptr);
    {
        BufSink sink;
        sink.abort_now = true;
        yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(nullptr, collect_sink, &sink);
        ASSERT_NE(w, nullptr);
        EXPECT_EQ(yeptris_ydoc_writer_document(w, doc, 0), YEPTRIS_ERROR_IO);
        size_t total = 0;
        EXPECT_EQ(yeptris_ydoc_writer_finish(w, &total), YEPTRIS_ERROR_IO);
        EXPECT_EQ(total, 0u);
        EXPECT_EQ(sink.out.size(), 0u);
        yeptris_ydoc_writer_free(w);
    }
    {
        /* the first document's chunk lands, then the sink aborts */
        const std::string first_only = "---\na: 1\n";
        BufSink sink;
        sink.limit = first_only.size();
        yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(nullptr, collect_sink, &sink);
        ASSERT_NE(w, nullptr);
        ASSERT_EQ(yeptris_ydoc_writer_document(w, doc, 0), YEPTRIS_OK);
        EXPECT_EQ(sink.out, first_only);
        EXPECT_EQ(yeptris_ydoc_writer_document(w, doc, 1), YEPTRIS_ERROR_IO);
        /* sticky failure: later document calls return the same status */
        EXPECT_EQ(yeptris_ydoc_writer_document(w, doc, 0), YEPTRIS_ERROR_IO);
        size_t total = 0;
        EXPECT_EQ(yeptris_ydoc_writer_finish(w, &total), YEPTRIS_ERROR_IO);
        EXPECT_EQ(total, first_only.size());
        yeptris_ydoc_writer_free(w);
    }
    yeptris_document_free(doc);
}

TEST(YdocWrite, ApiArgumentsAndTotal) {
    BufSink sink;
    EXPECT_EQ(yeptris_ydoc_writer_new(nullptr, nullptr, nullptr), nullptr);
    yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(nullptr, collect_sink, &sink);
    ASSERT_NE(w, nullptr);
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(yeptris_ydoc_writer_document(nullptr, doc, 0), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_ydoc_writer_document(w, nullptr, 0), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_ydoc_writer_document(w, doc, 1), YEPTRIS_ERROR_ARG);
    EXPECT_EQ(yeptris_ydoc_writer_finish(nullptr, &sink.limit), YEPTRIS_ERROR_ARG);
    ASSERT_EQ(yeptris_ydoc_writer_document(w, doc, 0), YEPTRIS_OK);
    EXPECT_EQ(yeptris_ydoc_writer_finish(w, nullptr), YEPTRIS_OK);
    EXPECT_EQ(yeptris_ydoc_writer_document(w, doc, 0), YEPTRIS_ERROR_ARG);
    yeptris_ydoc_writer_free(w);
    yeptris_ydoc_writer_free(nullptr);
    yeptris_document_free(doc);
}

TEST(YdocWrite, WriteOptionsSizeGate) {
    const std::string src = "a: 1\n---\nb: 2\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(doc, nullptr);
    yeptris_emit_options eopts = default_emit_opts();
    eopts.explicit_doc_end = 1;
    YeptrisYdocWriteOptions wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.emit = &eopts;
    wopts.size = static_cast<uint32_t>(offsetof(YeptrisYdocWriteOptions, emit));
    BufSink legacy;
    yeptris_ydoc_writer* w0 = yeptris_ydoc_writer_new(&wopts, collect_sink, &legacy);
    ASSERT_NE(w0, nullptr);
    ASSERT_EQ(yeptris_ydoc_writer_document(w0, doc, 0), YEPTRIS_OK);
    ASSERT_EQ(yeptris_ydoc_writer_document(w0, doc, 1), YEPTRIS_OK);
    ASSERT_EQ(yeptris_ydoc_writer_finish(w0, nullptr), YEPTRIS_OK);
    EXPECT_EQ(legacy.out, emit_bytes(doc, nullptr));
    yeptris_ydoc_writer_free(w0);
    yeptris_document_free(doc);
}

TEST(YdocWrite, EmptyStreamFinishEmitsBomForUtf16) {
    {
        BufSink sink;
        yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(nullptr, collect_sink, &sink);
        ASSERT_NE(w, nullptr);
        size_t total = 99;
        ASSERT_EQ(yeptris_ydoc_writer_finish(w, &total), YEPTRIS_OK);
        EXPECT_EQ(total, 0u);
        EXPECT_EQ(sink.out, "");
        yeptris_ydoc_writer_free(w);
    }
    yeptris_emit_options eopts = default_emit_opts();
    eopts.encoding = YEPTRIS_EMIT_ENCODING_UTF16LE;
    YeptrisYdocWriteOptions wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.size = sizeof(wopts);
    wopts.emit = &eopts;
    BufSink sink;
    yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(&wopts, collect_sink, &sink);
    ASSERT_NE(w, nullptr);
    size_t total = 0;
    ASSERT_EQ(yeptris_ydoc_writer_finish(w, &total), YEPTRIS_OK);
    EXPECT_EQ(total, 2u);
    ASSERT_EQ(sink.out.size(), 2u);
    EXPECT_EQ(static_cast<unsigned char>(sink.out[0]), 0xFFu);
    EXPECT_EQ(static_cast<unsigned char>(sink.out[1]), 0xFEu);
    yeptris_ydoc_writer_free(w);
}

TEST(YdocWrite, RoundTripThroughReader) {
    const std::string src = "---\na: 1\n---\n- x\n- y\n--- 7\n";
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument combined = yeptris_parse(src.data(), src.size(), &st);
    ASSERT_NE(combined, nullptr);
    yeptris_emit_options eopts = default_emit_opts();
    eopts.explicit_doc_end = 1;
    YeptrisYdocWriteOptions wopts;
    memset(&wopts, 0, sizeof(wopts));
    wopts.size = sizeof(wopts);
    wopts.emit = &eopts;
    BufSink sink;
    yeptris_ydoc_writer* w = yeptris_ydoc_writer_new(&wopts, collect_sink, &sink);
    ASSERT_NE(w, nullptr);
    for (size_t i = 0; i < yeptris_document_count(combined); i++) {
        ASSERT_EQ(yeptris_ydoc_writer_document(w, combined, i), YEPTRIS_OK);
    }
    ASSERT_EQ(yeptris_ydoc_writer_finish(w, nullptr), YEPTRIS_OK);
    yeptris_ydoc_writer_free(w);
    const std::string written = sink.out;

    ReaderWalk rw = walk_stream(written);
    ASSERT_EQ(rw.docs.size(), yeptris_document_count(combined));
    for (size_t i = 0; i < rw.docs.size(); i++) {
        EXPECT_TRUE(
            node_eq(yeptris_document_root(rw.docs[i], 0), yeptris_document_root(combined, i)))
            << "round-trip doc " << i;
        EXPECT_NE(rw.spans[i].markers & static_cast<uint32_t>(YEPTRIS_DOC_MARKER_START), 0u);
        EXPECT_NE(rw.spans[i].markers & static_cast<uint32_t>(YEPTRIS_DOC_MARKER_END), 0u);
    }
    /* the written stream is the canonical multi-doc + '...' form */
    EXPECT_EQ(written, "---\na: 1\n...\n---\n- x\n- y\n...\n---\n7\n...\n");
    yeptris_document_free(combined);
}

/* ---- explicit_doc_end emit option ------------------------------------- */

TEST(YdocEmit, ExplicitDocEndSingleAndMulti) {
    YeptrisStatus st = YEPTRIS_OK;
    yeptris_emit_options opts = default_emit_opts();
    opts.explicit_doc_end = 1;

    YeptrisDocument single = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_NE(single, nullptr);
    EXPECT_EQ(emit_bytes(single, &opts), "a: 1\n...\n");
    EXPECT_EQ(emit_bytes(single, nullptr), "a: 1\n");
    yeptris_document_free(single);

    YeptrisDocument scalar = yeptris_parse("--- 42\n", 7, &st);
    ASSERT_NE(scalar, nullptr);
    EXPECT_EQ(emit_bytes(scalar, &opts), "42\n...\n");
    yeptris_emit_options start1 = opts;
    start1.explicit_doc_start = 1;
    EXPECT_EQ(emit_bytes(scalar, &start1), "--- 42\n...\n");
    yeptris_document_free(scalar);

    YeptrisDocument multi = yeptris_parse("a: 1\n---\nb: 2\n", 14, &st);
    ASSERT_NE(multi, nullptr);
    EXPECT_EQ(emit_bytes(multi, &opts), "---\na: 1\n...\n---\nb: 2\n...\n");
    EXPECT_EQ(emit_bytes(multi, nullptr), "---\na: 1\n---\nb: 2\n");
    yeptris_document_free(multi);

    YeptrisDocument scalar_multi = yeptris_parse("--- 42\n---\n43\n", 14, &st);
    ASSERT_NE(scalar_multi, nullptr);
    EXPECT_EQ(emit_bytes(scalar_multi, &opts), "---\n42\n...\n---\n43\n...\n");
    yeptris_document_free(scalar_multi);

    /* canonical composes: every document closed with '...' and the
     * re-parse round-trips the document count */
    YeptrisDocument canon_src = yeptris_parse("a: 1\n---\nb: 2\n", 14, &st);
    ASSERT_NE(canon_src, nullptr);
    yeptris_emit_options copts = default_emit_opts();
    copts.canonical = 1;
    copts.explicit_doc_end = 1;
    const std::string cs = emit_bytes(canon_src, &copts);
    size_t dots = 0;
    for (size_t p = cs.find("...\n"); p != std::string::npos; p = cs.find("...\n", p + 4)) {
        dots++;
    }
    EXPECT_EQ(dots, 2u);
    YeptrisDocument reparsed = yeptris_parse(cs.data(), cs.size(), &st);
    ASSERT_NE(reparsed, nullptr);
    EXPECT_EQ(yeptris_document_count(reparsed), 2u);
    EXPECT_TRUE(
        node_eq_loose(yeptris_document_root(reparsed, 0), yeptris_document_root(canon_src, 0)));
    EXPECT_TRUE(
        node_eq_loose(yeptris_document_root(reparsed, 1), yeptris_document_root(canon_src, 1)));
    yeptris_document_free(reparsed);
    yeptris_document_free(canon_src);
}

TEST(YdocEmit, ExplicitDocEndAcrossSerializeEntries) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse("a: 1\n---\nb: 2\n", 14, &st);
    ASSERT_NE(doc, nullptr);
    yeptris_emit_options opts = default_emit_opts();
    opts.explicit_doc_end = 1;
    const std::string want = "---\na: 1\n...\n---\nb: 2\n...\n";

    size_t need = yeptris_serialize_into_ex(doc, &opts, nullptr, 0);
    EXPECT_EQ(need, want.size());
    std::vector<char> buf(need + 1, '\0');
    size_t wrote = yeptris_serialize_into_ex(doc, &opts, buf.data(), buf.size());
    EXPECT_EQ(wrote, want.size());
    EXPECT_EQ(std::string(buf.data(), wrote), want);

    std::vector<char> trusted(need + 8, '\0');
    size_t tw = yeptris_serialize_into_trusted(doc, &opts, trusted.data(), trusted.size());
    EXPECT_EQ(tw, want.size());
    EXPECT_EQ(std::string(trusted.data(), tw), want);

    BufSink sink;
    size_t slen = yeptris_serialize_stream(doc, &opts, collect_sink, &sink);
    EXPECT_EQ(slen, want.size());
    EXPECT_EQ(sink.out, want);
    yeptris_document_free(doc);
}

TEST(YdocEmit, ExplicitDocEndSizeVersionedGate) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_NE(doc, nullptr);
    yeptris_emit_options opts = default_emit_opts();
    opts.explicit_doc_end = 1;
    /* a caller whose struct stops before the appended field keeps the
     * legacy bytes */
    opts.size = static_cast<uint32_t>(offsetof(yeptris_emit_options, explicit_doc_end));
    EXPECT_EQ(emit_bytes(doc, &opts), "a: 1\n");
    opts.size = sizeof(opts);
    EXPECT_EQ(emit_bytes(doc, &opts), "a: 1\n...\n");
    yeptris_document_free(doc);
}

TEST(YdocEmit, JsonSerializersIgnoreExplicitDocEnd) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse("a: 1\n", 5, &st);
    ASSERT_NE(doc, nullptr);
    size_t len = 0;
    char* j = yeptris_serialize_json(doc, &len);
    ASSERT_NE(j, nullptr);
    EXPECT_EQ(std::string(j, len).find("..."), std::string::npos);
    EXPECT_EQ(std::string(j, len), "{\"a\": 1}\n");
    yeptris_free(j);
    char* jc = yeptris_serialize_json_ex(doc, &len, 1);
    ASSERT_NE(jc, nullptr);
    EXPECT_EQ(std::string(jc, len).find("..."), std::string::npos);
    EXPECT_EQ(std::string(jc, len), "{\"a\":1}\n");
    yeptris_free(jc);
    char* jp = yeptris_serialize_json_pretty(doc, &len, nullptr, 0);
    ASSERT_NE(jp, nullptr);
    EXPECT_EQ(std::string(jp, len).find("..."), std::string::npos);
    yeptris_free(jp);
    yeptris_document_free(doc);
}
