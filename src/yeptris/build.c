/* build.c — the public from-scratch construction API (TODO.impl/11
 * phase 3). Thin: argument checking + handle wrapping over the dom
 * mutation primitives. The emitter and every query API work on
 * synthesized documents unchanged — same nodes, same invariants. */

#include <stdio.h>
#include <string.h>

#include <yeptris.h>

#include "common/error.h"
#include "common/simd_text.h"
#include "doc.h"
#include "dom/dom.h"
#include "encoding/encoding.h"
#include "memory/allocator.h"
#include "resolve/resolver.h"

static yeptris_document* doc_of(YeptrisDocument handle) {
    return (yeptris_document*)handle;
}

static yeptris_node* node_of(YeptrisNode handle) {
    return (yeptris_node*)handle;
}

/* ---- the encoding gate (issue #1882) ------------------------------------
 *
 * The builder is the system boundary: the bytes handed to it are host
 * input, and until now they went straight into a document that yeptris
 * itself refused to read back — an overlong form, a lone continuation
 * byte, a truncated sequence, a surrogate, a code point above U+10FFFF
 * or a raw FE/FF serialized RAW (plain, or inside the quotes), and the
 * re-parse died at status 4. YAML 1.2.2 §5.1 requires a processor to
 * "only produce characters in this printable subset", with "characters
 * outside this set presented using escape sequences" — and §5.2 defines
 * every character as a code point written as one or more bytes of the
 * stream's encoding. A byte sequence that spells no code point is not a
 * character at all: there is nothing to print and nothing to escape, so
 * the only answer is to refuse it here, where the caller still has it.
 *
 * ONE validator: yep_utf8_validate is the parser front-end's own check
 * (parse.c's gate, the tape walk's span face, the CBOR decoder's text
 * strings) — the same rule applied at the other boundary. Well-formedness
 * ALONE: the charset half (c-printable) is the emitter's business, and a
 * well-formed but non-printable code point is legal input that rides out
 * as an escape (#1877 — DEL and the C1 controls are why this must not
 * call yep_printable_validate).
 *
 * The reason lands on the error channel with the offending byte offset,
 * the same shape the parse route writes for the same bytes.
 *
 * Content only: scalar values and mapping keys, the bytes the emitter must
 * spell back inside the document. A TAG is not content — the emitter writes
 * it in the verbatim form and percent-escapes what is not a URI byte
 * (`!<a%FFb>`), so an ill-formed tag round-trips and is left alone (the
 * bulk builder's TAG slice rides that path, and pinning its acceptance is
 * part of the matrix). Props with no quoting syntax — an ANCHOR name — are
 * a different hole: they are written raw and the document does not
 * re-parse, but that is yeptris_node_set_anchor's boundary, not the
 * builder's value/key contract this issue states.
 *
 * The gate's ASCII fast path is not a second validator: a span with no high
 * byte is well-formed by construction (every byte below 0x80 is a one-byte
 * sequence), so it answers from a SWAR sweep and never calls the DFA. That
 * is the difference between in-band and out-of-band on the bulk builder's
 * million-slice shapes (json-users: 1,000,005 entries over a 3.9 MB blob,
 * all ASCII — 1M calls at ~6 ns each was +5% CPU on the whole lane, 8/8
 * pairs). The verdict for any span that DOES carry a high byte stays
 * yep_utf8_validate's, unchanged. Same gate shape as the validator's own
 * START-state ASCII run and scan/'s fact sweeps. */
static inline int build_span_ascii(const unsigned char* p, size_t len) {
    size_t k = 0;
    while (k + 8 <= len) {
        uint64_t w;
        memcpy(&w, p + k, 8);
        if ((w & 0x8080808080808080ull) != 0) {
            return 0;
        }
        k += 8;
    }
    for (; k < len; k++) {
        if ((p[k] & 0x80u) != 0) {
            return 0;
        }
    }
    return 1;
}

static int build_utf8_ok(const unsigned char* p, size_t len, size_t base) {
    if (build_span_ascii(p, len)) {
        return 1;
    }
    size_t at = 0;
    if (yep_utf8_validate(p, len, &at)) {
        return 1;
    }
    yep_error_set(yep_error_tls(), YEP_ERR_ENCODING, 0, 0, base + at,
                  "ill-formed UTF-8 at byte %zu in a value handed to the builder", base + at);
    return 0;
}

YEPTRIS_API YeptrisDocument yeptris_document_new(void) {
    const yep_allocator* sys = yep_system_allocator();
    yep_dom* dom = yep_dom_create(sys);
    if (dom == NULL) {
        return NULL;
    }
    yeptris_document* doc = yep_alloc(sys, sizeof(yeptris_document));
    if (doc == NULL) {
        yep_dom_destroy(dom);
        return NULL;
    }
    yep_mutex_init(&doc->lazy_mu);
    memset(doc, 0, sizeof(*doc));
    doc->dom = dom;
    doc->sys = sys;
    return (YeptrisDocument)doc;
}

/* An empty document whose plain scalars type through the given
 * schema's resolver (yeptris_document_new rides the core-12 default).
 * The CBOR/dump faces create compat-11 documents so a host String the
 * tree builder kept plain ("1e0" — Psych's dot-required float law)
 * stays a text string instead of resolving as a float (#293's shape). */
YEPTRIS_API YeptrisDocument yeptris_document_new_schema(YeptrisSchema schema) {
    YeptrisDocument doc = yeptris_document_new();
    if (doc != NULL) {
        yeptris_document* d = (yeptris_document*)doc;
        d->dom->resolver =
            schema == YEPTRIS_SCHEMA_11_COMPAT ? yep_resolver_compat11() : yep_resolver_core12();
    }
    return doc;
}

YEPTRIS_API int yeptris_document_set_root(YeptrisDocument handle, YeptrisNode root) {
    yeptris_document* doc = doc_of(handle);
    yeptris_node* n = node_of(root);
    if (doc == NULL || n == NULL || n->doc != doc) {
        return YEPTRIS_ERROR_PARSE;
    }
    int rc = yep_mut_add_root(doc->dom, n->id);
    return rc == 0 ? YEPTRIS_OK
                   : (rc == -1 ? YEPTRIS_ERROR_MEMORY
                               : (rc == -3 ? YEPTRIS_ERROR_DEPTH : YEPTRIS_ERROR_ARG));
}

YEPTRIS_API YeptrisNode yeptris_node_new_mapping(YeptrisDocument handle) {
    yeptris_document* doc = doc_of(handle);
    if (doc == NULL) {
        return NULL;
    }
    uint32_t id = yep_mut_map(doc->dom, 0);
    return id == UINT32_MAX ? NULL : (YeptrisNode)yep_handle_new(doc, id);
}

YEPTRIS_API YeptrisNode yeptris_node_new_sequence(YeptrisDocument handle) {
    yeptris_document* doc = doc_of(handle);
    if (doc == NULL) {
        return NULL;
    }
    uint32_t id = yep_mut_seq(doc->dom, 0);
    return id == UINT32_MAX ? NULL : (YeptrisNode)yep_handle_new(doc, id);
}

/* Memory: the value is copied into the document (nothing is borrowed
 * from the caller). Plain style types the copy through the resolver,
 * quoted styles force string — identical to parse-time typing.
 *
 * Returns NULL when the handle is NULL, the style is out of range, or
 * (#1882) the value is not well-formed UTF-8 — whatever style was
 * requested, because no style can spell bytes that are not characters.
 * The error channel carries the offending byte. */
YEPTRIS_API YeptrisNode yeptris_node_new_scalar(YeptrisDocument handle, const char* value,
                                                size_t len, YeptrisScalarStyle style) {
    yeptris_document* doc = doc_of(handle);
    if (doc == NULL || (value == NULL && len > 0)) {
        return NULL;
    }
    /* the encoding gate runs BEFORE the style check: an ill-formed value
     * is refused whatever style was asked for (the check is one pass over
     * the caller's span, ahead of the copy — a rejected value is never
     * copied) */
    if (!build_utf8_ok((const unsigned char*)value, len, 0)) {
        return NULL;
    }
    if (style < YEPTRIS_STYLE_PLAIN || style > YEPTRIS_STYLE_FOLDED) {
        return NULL;
    }
    uint32_t id = yep_mut_scalar(doc->dom, value, len, (uint8_t)style);
    return id == UINT32_MAX ? NULL : (YeptrisNode)yep_handle_new(doc, id);
}

static int mut_status(int rc) {
    switch (rc) {
    case 0:
    case 1: /* map_set replaced — success for the caller */
        return YEPTRIS_OK;
    case -1:
        return YEPTRIS_ERROR_MEMORY;
    case -3:
        return YEPTRIS_ERROR_DEPTH;
    default: /* -2 duplicate key, -4 double-attach */
        return YEPTRIS_ERROR_PARSE;
    }
}

static int same_doc(YeptrisNode parent, YeptrisNode child) {
    yeptris_node* p = node_of(parent);
    yeptris_node* c = node_of(child);
    return p != NULL && c != NULL && p->doc == c->doc;
}

YEPTRIS_API int yeptris_node_map_add(YeptrisNode handle, const char* key, size_t key_len,
                                     YeptrisNode value) {
    yeptris_node* m = node_of(handle);
    if (m == NULL || key == NULL || !same_doc(handle, value)) {
        return YEPTRIS_ERROR_ARG;
    }
    /* #1882: a key is content the emitter must spell back — refuse the
     * bytes the parser would refuse, before anything is linked */
    if (!build_utf8_ok((const unsigned char*)key, key_len, 0)) {
        return YEPTRIS_ERROR_ARG;
    }
    return mut_status(yep_mut_map_add(m->doc->dom, m->id, key, key_len, node_of(value)->id));
}

/* Replace-or-add (json-c semantics): an existing key keeps its
 * position and swaps the value; a new key appends. */
YEPTRIS_API int yeptris_node_map_set(YeptrisNode handle, const char* key, size_t key_len,
                                     YeptrisNode value) {
    yeptris_node* m = node_of(handle);
    if (m == NULL || key == NULL || !same_doc(handle, value)) {
        return YEPTRIS_ERROR_ARG;
    }
    if (!build_utf8_ok((const unsigned char*)key, key_len, 0)) {
        return YEPTRIS_ERROR_ARG; /* #1882: the same gate as map_add */
    }
    return mut_status(yep_mut_map_set(m->doc->dom, m->id, key, key_len, node_of(value)->id));
}

YEPTRIS_API int yeptris_node_seq_add(YeptrisNode handle, YeptrisNode value) {
    yeptris_node* s = node_of(handle);
    if (s == NULL || !same_doc(handle, value)) {
        return YEPTRIS_ERROR_ARG;
    }
    return mut_status(yep_mut_seq_add(s->doc->dom, s->id, node_of(value)->id));
}

YEPTRIS_API int yeptris_node_seq_set(YeptrisNode handle, size_t index, YeptrisNode value) {
    yeptris_node* s = node_of(handle);
    if (s == NULL || !same_doc(handle, value)) {
        return YEPTRIS_ERROR_ARG;
    }
    return mut_status(yep_mut_seq_set(s->doc->dom, s->id, (uint32_t)index, node_of(value)->id));
}

YEPTRIS_API int yeptris_node_seq_del(YeptrisNode handle, size_t index) {
    yeptris_node* s = node_of(handle);
    if (s == NULL) {
        return YEPTRIS_ERROR_ARG;
    }
    return yep_mut_seq_del(s->doc->dom, s->id, (uint32_t)index) == 0 ? YEPTRIS_OK
                                                                     : YEPTRIS_ERROR_PARSE;
}

/* The removed subtree stays document-owned (arena lifetime); its
 * handle remains valid but unreachable from the root. */
YEPTRIS_API int yeptris_node_set_anchor(YeptrisNode handle, const char* name, size_t len) {
    yeptris_node* n = node_of(handle);
    if (n == NULL || name == NULL) {
        return YEPTRIS_ERROR_ARG;
    }
    return yep_mut_set_anchor(n->doc->dom, n->id, name, len) == 0 ? YEPTRIS_OK : YEPTRIS_ERROR_ARG;
}

YEPTRIS_API int yeptris_node_set_tag(YeptrisNode handle, const char* tag, size_t len) {
    yeptris_node* n = node_of(handle);
    if (n == NULL || tag == NULL) {
        return YEPTRIS_ERROR_ARG;
    }
    return yep_mut_set_tag(n->doc->dom, n->id, tag, len) == 0 ? YEPTRIS_OK : YEPTRIS_ERROR_ARG;
}

YEPTRIS_API YeptrisNode yeptris_node_new_alias(YeptrisDocument handle, YeptrisNode target,
                                               const char* name, size_t len) {
    yeptris_document* doc = doc_of(handle);
    yeptris_node* t = node_of(target);
    if (doc == NULL || t == NULL || t->doc != doc || name == NULL) {
        return NULL;
    }
    uint32_t id = yep_mut_new_alias(doc->dom, t->id, name, len);
    return id == UINT32_MAX ? NULL : (YeptrisNode)yep_handle_new(doc, id);
}

YEPTRIS_API int yeptris_node_map_add_node(YeptrisNode handle, YeptrisNode key, YeptrisNode value) {
    yeptris_node* m = node_of(handle);
    if (m == NULL || !same_doc(handle, key) || !same_doc(handle, value)) {
        return YEPTRIS_ERROR_ARG;
    }
    return mut_status(
        yep_mut_map_add_node(m->doc->dom, m->id, node_of(key)->id, node_of(value)->id));
}

YEPTRIS_API int yeptris_node_map_del(YeptrisNode handle, const char* key, size_t key_len) {
    yeptris_node* m = node_of(handle);
    if (m == NULL || key == NULL) {
        return YEPTRIS_ERROR_ARG;
    }
    return yep_mut_map_del(m->doc->dom, m->id, key, key_len) == 0 ? YEPTRIS_OK
                                                                  : YEPTRIS_ERROR_PARSE;
}

/* ---- bulk build --------------------------------------------------------
 *
 * One call, one tree: entries walk in document order (the same shape
 * as the event stream), pairing and linking ride the mutation
 * primitives unchanged — dup checks, depth caps, and per-link depth
 * fixups all come along for free (DRY with the public builder). */
YEPTRIS_API YeptrisStatus yeptris_document_build(YeptrisDocument handle,
                                                 const YeptrisBuildEntry* entries, size_t count,
                                                 const char* blob, size_t blob_len) {
    yeptris_document* doc = doc_of(handle);
    if (doc == NULL || (entries == NULL && count != 0) || (blob == NULL && blob_len != 0)) {
        return YEPTRIS_ERROR_ARG;
    }
    struct frame {
        uint32_t id;
        uint8_t is_map;
        uint8_t key_pending;
    };
    if (count > (SIZE_MAX / 2) / sizeof(struct frame)) {
        return YEPTRIS_ERROR_ARG;
    }
    struct frame* st = yep_alloc(doc->dom->sys, (count + 1) * sizeof(*st));
    if (st == NULL) {
        return YEPTRIS_ERROR_MEMORY;
    }
    /* The blob-level fact of the encoding gate (#1882): a blob whose every
     * byte is gate-safe ASCII cannot hold an ill-formed slice — one kernel
     * pass answers for ALL of them, so the dump face's million-slice shapes
     * pay a predictable branch per entry instead of a sweep (json-users:
     * 1,000,005 entries over a 3.9 MB all-ASCII blob). A blob that does
     * carry a high byte keeps the per-slice gate, which is the precise
     * answer — this only short-circuits a case that cannot be wrong. */
    const int blob_clean = blob_len > 0 && yep_text_active()->gate_scan(blob, blob_len) == 0;
    int depth = 0;
    uint32_t root = UINT32_MAX;
    uint32_t root_closed = 0;
    uint32_t root_tagged = 0;          /* one trailing TAG on the closed root (#168) */
    uint32_t pending_key = UINT32_MAX; /* map frame's buffered key */
    uint32_t last_id = UINT32_MAX;     /* TAG applies here (#300) */
    YeptrisStatus rc = YEPTRIS_OK;
    for (size_t i = 0; i < count && rc == YEPTRIS_OK; i++) {
        const YeptrisBuildEntry* e = &entries[i];
        /* A closed SCALAR root admits exactly one trailing TAG —
         * psych's binary root is `--- !binary |-` (#168); everything
         * after (more ops, a second tag) still rejects */
        if (root_closed && !(e->op == YEPTRIS_BUILD_TAG && !root_tagged && last_id == root)) {
            rc = YEPTRIS_ERROR_PARSE; /* the document ended; more entries */
            break;
        }
        if (e->off > blob_len || e->len > blob_len - e->off) {
            rc = YEPTRIS_ERROR_PARSE; /* slice out of range */
            break;
        }
        uint32_t id = UINT32_MAX; /* set by every arm that reaches the place; MSVC wants the init */
        switch (e->op) {
        case YEPTRIS_BUILD_SCALAR: {
            /* #1882: the slice is content the emitter must spell back —
             * the encoding gate runs before the copy, so a rejected build
             * never places the node (and the root still links only on
             * success: the document is exactly as it was) */
            if (!blob_clean &&
                !build_utf8_ok((const unsigned char*)blob + e->off, e->len, e->off)) {
                rc = YEPTRIS_ERROR_ENCODING;
                break;
            }
            id = yep_mut_scalar(doc->dom, blob + e->off, e->len, e->style);
            if (id == UINT32_MAX) {
                rc = YEPTRIS_ERROR_MEMORY;
                break;
            }
            break;
        }
        case YEPTRIS_BUILD_SEQ:
            id = yep_mut_seq(doc->dom, 0);
            if (id == UINT32_MAX) {
                rc = YEPTRIS_ERROR_MEMORY;
                break;
            }
            break;
        case YEPTRIS_BUILD_MAP:
            id = yep_mut_map(doc->dom, 0);
            if (id == UINT32_MAX) {
                rc = YEPTRIS_ERROR_MEMORY;
                break;
            }
            break;
        case YEPTRIS_BUILD_END:
            if (depth == 0) {
                rc = YEPTRIS_ERROR_PARSE; /* END with nothing open */
                break;
            }
            depth--;
            if (depth == 0) {
                root_closed = 1; /* the root just completed */
            }
            if (st[depth].is_map && st[depth].key_pending) {
                st[depth].key_pending = 0; /* a closed container was the value */
            }
            continue;
        case YEPTRIS_BUILD_TAG:
            /* #300: apply an explicit tag to the last-placed node —
             * the bulk ABI otherwise cannot express tags. Placed
             * immediately after the entry it tags. */
            if (last_id == UINT32_MAX) {
                rc = YEPTRIS_ERROR_PARSE; /* TAG with nothing placed */
                break;
            }
            if (yep_mut_set_tag(doc->dom, last_id, blob + e->off, e->len) != 0) {
                rc = YEPTRIS_ERROR_MEMORY;
                break;
            }
            root_tagged = root_closed;
            continue;
        default:
            rc = YEPTRIS_ERROR_PARSE; /* unknown op */
            break;
        }
        if (rc != YEPTRIS_OK) {
            break;
        }
        last_id = id; /* TAG entries target this (#300) */
        /* place the fresh node */
        if (depth == 0) {
            if (root != UINT32_MAX) {
                rc = YEPTRIS_ERROR_PARSE; /* two roots */
                break;
            }
            root = id; /* a single scalar root needs no END */
            root_closed = (e->op != YEPTRIS_BUILD_SEQ && e->op != YEPTRIS_BUILD_MAP) ? 1 : 0;
            if (!root_closed) {
                st[depth].id = id;
                st[depth].is_map = (e->op == YEPTRIS_BUILD_MAP);
                st[depth].key_pending = 0;
                depth = 1;
            }
            continue;
        }
        struct frame* top = &st[depth - 1];
        if (top->is_map) {
            if (!top->key_pending) {
                top->key_pending = 1;
                pending_key = id;
                continue;
            }
            /* the check-free pairing twin: document-order entries
             * from a host mapping cannot duplicate, and map_add's
             * linear dup scan is O(n^2) on wide maps */
            int mrc = yep_mut_map_append(doc->dom, top->id, pending_key, id);
            if (mrc == 0) {
                top->key_pending = 0;
                pending_key = UINT32_MAX;
            } else {
                rc = (mrc == -3) ? YEPTRIS_ERROR_DEPTH
                                 : (mrc == -1 ? YEPTRIS_ERROR_ARG : YEPTRIS_ERROR_MEMORY);
            }
        } else {
            int src_ = yep_mut_seq_add(doc->dom, top->id, id);
            if (src_ != 0) {
                rc = (src_ == -3) ? YEPTRIS_ERROR_DEPTH
                                  : (src_ == -1 ? YEPTRIS_ERROR_ARG : YEPTRIS_ERROR_MEMORY);
            }
        }
        if (rc == YEPTRIS_OK && (e->op == YEPTRIS_BUILD_SEQ || e->op == YEPTRIS_BUILD_MAP)) {
            if ((size_t)depth >= (size_t)YEP_DOM_MAX_DEPTH) {
                rc = YEPTRIS_ERROR_DEPTH;
                break;
            }
            st[depth].id = id;
            st[depth].is_map = (e->op == YEPTRIS_BUILD_MAP);
            st[depth].key_pending = 0;
            depth++;
        }
    }
    if (rc == YEPTRIS_OK) {
        if (depth > 1 || (depth == 1)) {
            rc = YEPTRIS_ERROR_PARSE; /* an unclosed container */
        } else if (root == UINT32_MAX) {
            rc = YEPTRIS_ERROR_PARSE; /* no root */
        } else if (pending_key != UINT32_MAX) {
            rc = YEPTRIS_ERROR_PARSE; /* a key without its value */
        } else {
            int arc = yep_mut_add_root(doc->dom, root);
            if (arc == 0) {
                rc = YEPTRIS_OK;
            } else if (arc == -4) {
                rc = YEPTRIS_ERROR_PARSE;
            } else if (arc == -3) {
                rc = YEPTRIS_ERROR_DEPTH;
            } else if (arc == -1) {
                rc = YEPTRIS_ERROR_MEMORY;
            } else {
                rc = YEPTRIS_ERROR_ARG;
            }
        }
    }
    yep_free(doc->dom->sys, st);
    return rc;
}
