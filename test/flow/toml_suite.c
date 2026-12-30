/* toml_suite.c — the TOML 1.0.0 parse + emit face over BurntSushi's toml-test
 * vectors (#1950 parse, #1997 emit). A permanent differential gate:
 *
 * For every `.toml` entry in tests/files-toml-1.0.0:
 *  1. VERDICT — valid/ entries must parse, invalid/ entries must reject
 *     (and a rejection carries 1-based line:col diagnostics);
 *  2. VALUE PARITY — each valid document's DOM is compared against the
 *     sibling `.json` expected tree (toml-test's tagged encoding:
 *     scalars as {"type": ..., "value": ...}, tables as objects,
 *     arrays as arrays). Comparisons: strings/bools/integers by
 *     bytes; floats numerically; the four date/time kinds by tag kind
 *     and normalized text (T separator, uppercase Z, trailing
 *     fractional zeros trimmed); table keys and array lengths exactly.
 *  3. EMIT ROUND-TRIP — each valid document is emitted as TOML 1.0.0
 *     (yeptris_toml_emit), the emitted text must parse, the re-parsed
 *     tree must equal the original (tree_eq: node kinds, scalar text +
 *     tag id + tag text, array order, table key sets), and a second
 *     emit of the re-parsed document must be byte-identical to the
 *     first (the emit idempotence law).
 *
 * The list file also names `.json`/`.multi` companions; only `.toml`
 * inputs are exercised here. Exits nonzero on any failure, and 77 (a
 * ctest skip) when the corpus has not been fetched. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/toml.h>

#include "doc.h"
#include "dom/dom.h"

static char* slurp(const char* path, size_t* len) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) {
        fclose(f);
        return NULL;
    }
    char* buf = malloc((size_t)n + 1);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    if (len != NULL) {
        *len = got;
    }
    return buf;
}

static int veq(yep_view v, const char* s) {
    size_t n = strlen(s);
    return (size_t)v.len == n && (n == 0 || memcmp(v.p, s, n) == 0);
}

static yep_view nview(const yep_dom* d, uint32_t id) {
    return yep_dom_view(d, d->nodes[id].value);
}

static yep_view tagview(const yep_dom* d, uint32_t id) {
    return yep_dom_view(d, d->nodes[id].tag);
}

static uint32_t map_get(const yep_dom* d, uint32_t map, const char* key, size_t klen) {
    if (map >= d->ncount || d->nodes[map].kind != YEP_DOM_MAPPING) {
        return UINT32_MAX;
    }
    uint32_t c = d->nodes[map].first_child;
    while (c != UINT32_MAX) {
        yep_view kv = nview(d, c);
        if ((size_t)kv.len == klen && (klen == 0 || memcmp(kv.p, key, klen) == 0)) {
            return d->nodes[c].next_sibling;
        }
        uint32_t v = d->nodes[c].next_sibling;
        if (v == UINT32_MAX) {
            break;
        }
        c = d->nodes[v].next_sibling;
    }
    return UINT32_MAX;
}

/* toml-test's tagged scalar: {"type": "...", "value": "..."} (exactly
 * two pairs, both string scalars). Returns 1 and the views when it is
 * one. */
static int exp_scalar(const yep_dom* d, uint32_t id, yep_view* type, yep_view* val) {
    if (d->nodes[id].kind != YEP_DOM_MAPPING || d->nodes[id].count != 4) {
        return 0;
    }
    uint32_t tv = map_get(d, id, "type", 4);
    uint32_t vv = map_get(d, id, "value", 5);
    if (tv == UINT32_MAX || vv == UINT32_MAX) {
        return 0;
    }
    if (d->nodes[tv].kind != YEP_DOM_SCALAR || d->nodes[vv].kind != YEP_DOM_SCALAR) {
        return 0;
    }
    *type = nview(d, tv);
    *val = nview(d, vv);
    return 1;
}

static int float_eq(yep_view a, yep_view b) {
    char sa[64], sb[64];
    if (a.len >= sizeof sa || b.len >= sizeof sb) {
        return 0;
    }
    memcpy(sa, a.p, a.len);
    sa[a.len] = 0;
    memcpy(sb, b.p, b.len);
    sb[b.len] = 0;
    double da = strtod(sa, NULL);
    double db = strtod(sb, NULL);
    if (da != da && db != db) {
        return 1; /* NaN equals NaN for the vector check */
    }
    return da == db;
}

/* Canonicalizes a TOML date/time text for comparison: T separator and
 * uppercase Z, fractional-second trailing zeros trimmed (toml-test's
 * expected .600 vs source .6). Returns the length, or 0 on overflow. */
static size_t norm_dt(yep_view v, char* out, size_t cap) {
    if ((size_t)v.len + 1 > cap) {
        return 0;
    }
    memcpy(out, v.p, v.len);
    size_t n = v.len;
    out[n] = 0;
    if (n > 10 && (out[10] == ' ' || out[10] == 't')) {
        out[10] = 'T';
    }
    if (n > 0 && out[n - 1] == 'z') {
        out[n - 1] = 'Z';
    }
    /* trim trailing zeros in a fractional-seconds run */
    size_t dot = 0;
    int found = 0;
    for (size_t k = 0; k < n; k++) {
        if (out[k] == '.') {
            dot = k;
            found = 1;
            break;
        }
    }
    if (found) {
        size_t fend = dot + 1;
        while (fend < n && out[fend] >= '0' && out[fend] <= '9') {
            fend++;
        }
        if (fend > dot + 1) {
            size_t keep = fend;
            while (keep > dot + 1 && out[keep - 1] == '0') {
                keep--;
            }
            if (keep == dot + 1) {
                keep = dot; /* fraction vanished: drop the dot */
            }
            size_t tail = n - fend;
            memmove(out + keep, out + fend, tail);
            n = keep + tail;
            out[n] = 0;
        }
    }
    return n;
}

static int dt_kind_tag(yep_view type, const char** tag) {
    if (veq(type, "datetime")) {
        *tag = "toml:offset-datetime";
        return 1;
    }
    if (veq(type, "datetime-local")) {
        *tag = "toml:local-datetime";
        return 1;
    }
    if (veq(type, "date-local")) {
        *tag = "toml:local-date";
        return 1;
    }
    if (veq(type, "time-local")) {
        *tag = "toml:local-time";
        return 1;
    }
    return 0;
}

static int compare_val(const yep_dom* td, uint32_t tn, const yep_dom* ed, uint32_t en,
                       const char* path, int depth, char* err, size_t errcap);

static int compare_table(const yep_dom* td, uint32_t tn, const yep_dom* ed, uint32_t en,
                         const char* path, int depth, char* err, size_t errcap) {
    if (td->nodes[tn].kind != YEP_DOM_MAPPING || ed->nodes[en].kind != YEP_DOM_MAPPING) {
        snprintf(err, errcap, "%s: expected table, got kind %d/%d", path, (int)td->nodes[tn].kind,
                 (int)ed->nodes[en].kind);
        return 0;
    }
    if (td->nodes[tn].count != ed->nodes[en].count) {
        snprintf(err, errcap, "%s: table size %u != expected %u", path, td->nodes[tn].count,
                 ed->nodes[en].count);
        return 0;
    }
    uint32_t ec = ed->nodes[en].first_child;
    while (ec != UINT32_MAX) {
        uint32_t ev = ed->nodes[ec].next_sibling;
        if (ev == UINT32_MAX) {
            snprintf(err, errcap, "%s: expected chain unbalanced", path);
            return 0;
        }
        yep_view kv = nview(ed, ec);
        uint32_t tm = map_get(td, tn, kv.p, kv.len);
        if (tm == UINT32_MAX) {
            char keybuf[80];
            size_t kn = (size_t)kv.len < sizeof keybuf - 1 ? (size_t)kv.len : sizeof keybuf - 1;
            memcpy(keybuf, kv.p, kn);
            keybuf[kn] = 0;
            snprintf(err, errcap, "%s: missing key '%s'", path, keybuf);
            return 0;
        }
        char sub[512];
        size_t pn =
            (size_t)snprintf(sub, sizeof sub, "%.*s.%.*s", (int)(path[0] ? strlen(path) : 0), path,
                             (int)((size_t)kv.len < 64 ? (size_t)kv.len : 64), kv.p);
        (void)pn;
        if (!compare_val(td, tm, ed, ev, sub, depth + 1, err, errcap)) {
            return 0;
        }
        ec = ed->nodes[ev].next_sibling;
    }
    return 1;
}

static int compare_val(const yep_dom* td, uint32_t tn, const yep_dom* ed, uint32_t en,
                       const char* path, int depth, char* err, size_t errcap) {
    if (depth > 128) {
        snprintf(err, errcap, "%s: nesting too deep", path);
        return 0;
    }
    yep_view type, val;
    if (exp_scalar(ed, en, &type, &val)) {
        if (td->nodes[tn].kind != YEP_DOM_SCALAR) {
            snprintf(err, errcap, "%s: expected scalar kind, got node kind %d", path,
                     (int)td->nodes[tn].kind);
            return 0;
        }
        const yep_dnode* t = &td->nodes[tn];
        yep_view tv = nview(td, tn);
        if (veq(type, "string")) {
            if (t->tag_id != 0 || (size_t)tv.len != (size_t)val.len ||
                (val.len > 0 && memcmp(tv.p, val.p, val.len) != 0)) {
                snprintf(err, errcap, "%s: string mismatch", path);
                return 0;
            }
            return 1;
        }
        if (veq(type, "integer")) {
            if (t->tag_id != YEPTRIS_TAG_INT || (size_t)tv.len != (size_t)val.len ||
                (val.len > 0 && memcmp(tv.p, val.p, val.len) != 0)) {
                snprintf(err, errcap, "%s: integer mismatch (tag %u)", path, (unsigned)t->tag_id);
                return 0;
            }
            return 1;
        }
        if (veq(type, "float")) {
            if (t->tag_id != YEPTRIS_TAG_FLOAT || !float_eq(tv, val)) {
                snprintf(err, errcap, "%s: float mismatch", path);
                return 0;
            }
            return 1;
        }
        if (veq(type, "bool")) {
            if (t->tag_id != YEPTRIS_TAG_BOOL || (size_t)tv.len != (size_t)val.len ||
                (val.len > 0 && memcmp(tv.p, val.p, val.len) != 0)) {
                snprintf(err, errcap, "%s: bool mismatch", path);
                return 0;
            }
            return 1;
        }
        const char* want_tag = NULL;
        if (dt_kind_tag(type, &want_tag)) {
            yep_view tg = tagview(td, tn);
            if (t->tag_id != YEPTRIS_TAG_TIMESTAMP || !veq(tg, want_tag)) {
                snprintf(err, errcap, "%s: datetime tag mismatch (tag_id %u)", path,
                         (unsigned)t->tag_id);
                return 0;
            }
            char a[128], b[128];
            size_t an = norm_dt(tv, a, sizeof a);
            size_t bn = norm_dt(val, b, sizeof b);
            if (an != bn || (an > 0 && memcmp(a, b, an) != 0)) {
                snprintf(err, errcap, "%s: datetime mismatch '%.*s' vs '%.*s'", path, (int)an, a,
                         (int)bn, b);
                return 0;
            }
            return 1;
        }
        snprintf(err, errcap, "%s: unknown expected scalar type", path);
        return 0;
    }
    if (ed->nodes[en].kind == YEP_DOM_MAPPING) {
        return compare_table(td, tn, ed, en, path, depth, err, errcap);
    }
    if (ed->nodes[en].kind == YEP_DOM_SEQUENCE) {
        if (td->nodes[tn].kind != YEP_DOM_SEQUENCE) {
            snprintf(err, errcap, "%s: expected array, got node kind %d", path,
                     (int)td->nodes[tn].kind);
            return 0;
        }
        if (td->nodes[tn].count != ed->nodes[en].count) {
            snprintf(err, errcap, "%s: array length %u != expected %u", path, td->nodes[tn].count,
                     ed->nodes[en].count);
            return 0;
        }
        uint32_t tc = td->nodes[tn].first_child;
        uint32_t ec = ed->nodes[en].first_child;
        size_t i = 0;
        while (ec != UINT32_MAX) {
            if (tc == UINT32_MAX) {
                snprintf(err, errcap, "%s: array child chain short", path);
                return 0;
            }
            char sub[512];
            snprintf(sub, sizeof sub, "%s[%zu]", path, i);
            if (!compare_val(td, tc, ed, ec, sub, depth + 1, err, errcap)) {
                return 0;
            }
            tc = td->nodes[tc].next_sibling;
            ec = ed->nodes[ec].next_sibling;
            i++;
        }
        return 1;
    }
    snprintf(err, errcap, "%s: unexpected expected-node kind %d", path, (int)ed->nodes[en].kind);
    return 0;
}

/* ---- emit round-trip: tree equality + idempotence ------------------- */

/* Finds `key` in mapping `map` of `d`; returns 1 and the value id. */
static int map_pair_val(const yep_dom* d, uint32_t map, yep_view key, uint32_t* out) {
    uint32_t c = d->nodes[map].first_child;
    while (c != UINT32_MAX) {
        yep_view kv = nview(d, c);
        uint32_t v = d->nodes[c].next_sibling;
        if (v == UINT32_MAX) {
            return 0;
        }
        if ((size_t)kv.len == (size_t)key.len &&
            (key.len == 0 || memcmp(kv.p, key.p, key.len) == 0)) {
            *out = v;
            return 1;
        }
        c = d->nodes[v].next_sibling;
    }
    return 0;
}

/* Semantic tree equality between two parse-face DOMs: node kind, scalar
 * value bytes + tag id + tag text, array order, table key sets (map key
 * order is not semantically meaningful in TOML; values are compared in
 * place). */
static int tree_eq(const yep_dom* a, uint32_t an, const yep_dom* b, uint32_t bn, const char* path,
                   int depth, char* err, size_t errcap) {
    if (depth > 128) {
        snprintf(err, errcap, "%s: nesting too deep", path);
        return 0;
    }
    const yep_dnode* na = &a->nodes[an];
    const yep_dnode* nb = &b->nodes[bn];
    if (na->kind != nb->kind) {
        snprintf(err, errcap, "%s: node kind %d != %d", path, (int)na->kind, (int)nb->kind);
        return 0;
    }
    if (na->kind == YEP_DOM_SCALAR) {
        if (na->tag_id != nb->tag_id) {
            snprintf(err, errcap, "%s: tag id %u != %u", path, (unsigned)na->tag_id,
                     (unsigned)nb->tag_id);
            return 0;
        }
        yep_view va = nview(a, an);
        yep_view vb = nview(b, bn);
        if ((size_t)va.len != (size_t)vb.len || (va.len > 0 && memcmp(va.p, vb.p, va.len) != 0)) {
            snprintf(err, errcap, "%s: value '%.*s' != '%.*s'", path,
                     (int)(va.len < 48 ? va.len : 48), va.len > 0 ? va.p : "",
                     (int)(vb.len < 48 ? vb.len : 48), vb.len > 0 ? vb.p : "");
            return 0;
        }
        yep_view ta = tagview(a, an);
        yep_view tb = tagview(b, bn);
        if ((size_t)ta.len != (size_t)tb.len || (ta.len > 0 && memcmp(ta.p, tb.p, ta.len) != 0)) {
            snprintf(err, errcap, "%s: tag text '%.*s' != '%.*s'", path, (int)ta.len,
                     ta.len > 0 ? ta.p : "", (int)tb.len, tb.len > 0 ? tb.p : "");
            return 0;
        }
        return 1;
    }
    if (na->kind == YEP_DOM_SEQUENCE) {
        if (na->count != nb->count) {
            snprintf(err, errcap, "%s: array length %u != %u", path, (unsigned)na->count,
                     (unsigned)nb->count);
            return 0;
        }
        uint32_t ca = na->first_child;
        uint32_t cb = nb->first_child;
        for (uint32_t i = 0; i < na->count; i++) {
            if (ca == UINT32_MAX || cb == UINT32_MAX) {
                snprintf(err, errcap, "%s: array child chain short", path);
                return 0;
            }
            char sub[512];
            snprintf(sub, sizeof sub, "%s[%u]", path, (unsigned)i);
            if (!tree_eq(a, ca, b, cb, sub, depth + 1, err, errcap)) {
                return 0;
            }
            ca = a->nodes[ca].next_sibling;
            cb = b->nodes[cb].next_sibling;
        }
        return 1;
    }
    if (na->kind == YEP_DOM_MAPPING) {
        if (na->count != nb->count) {
            snprintf(err, errcap, "%s: table size %u != %u", path, (unsigned)na->count,
                     (unsigned)nb->count);
            return 0;
        }
        uint32_t ca = na->first_child;
        while (ca != UINT32_MAX) {
            yep_view kv = nview(a, ca);
            uint32_t va = a->nodes[ca].next_sibling;
            if (va == UINT32_MAX) {
                snprintf(err, errcap, "%s: mapping chain short", path);
                return 0;
            }
            uint32_t vb = UINT32_MAX;
            if (!map_pair_val(b, bn, kv, &vb)) {
                snprintf(err, errcap, "%s: missing key '%.*s'", path,
                         (int)(kv.len < 48 ? kv.len : 48), kv.len > 0 ? kv.p : "");
                return 0;
            }
            char sub[512];
            snprintf(sub, sizeof sub, "%s.%.*s", path, (int)(kv.len < 64 ? kv.len : 64),
                     kv.len > 0 ? kv.p : "");
            if (!tree_eq(a, va, b, vb, sub, depth + 1, err, errcap)) {
                return 0;
            }
            ca = a->nodes[va].next_sibling;
        }
        return 1;
    }
    snprintf(err, errcap, "%s: unexpected node kind %d", path, (int)na->kind);
    return 0;
}

/* Emits `doc`, parses the emitted text back, checks the semantic tree
 * equality and the second-emit byte idempotence. Returns 1 on success. */
static int check_emit(YeptrisDocument doc, const char* line) {
    char* out = NULL;
    size_t olen = 0;
    YeptrisStatus est = yeptris_toml_emit(doc, &out, &olen);
    if (est != YEPTRIS_OK || out == NULL || out[olen] != '\0') {
        fprintf(stderr, "toml-suite: EMIT FAILED %s (status %d)\n", line, (int)est);
        free(out);
        return 0;
    }
    YeptrisStatus pst = YEPTRIS_OK;
    YeptrisDocument doc2 = yeptris_toml_parse(out, olen, 0, &pst);
    if (doc2 == NULL) {
        uint32_t l = 0, c = 0;
        const char* msg = yeptris_last_error(&l, &c);
        fprintf(stderr, "toml-suite: EMIT UNPARSEABLE %s: %s (%u:%u)\n  emitted: %s\n", line,
                msg != NULL ? msg : "", l, c, out);
        free(out);
        return 0;
    }
    yep_dom* d1 = yep_doc_dom((yeptris_document*)doc);
    yep_dom* d2 = yep_doc_dom((yeptris_document*)doc2);
    int ok = 1;
    if (d1 == NULL || d2 == NULL || d1->dcount != 1 || d2->dcount != 1) {
        fprintf(stderr, "toml-suite: EMIT DOM unavailable %s\n", line);
        ok = 0;
    } else {
        char err[1024];
        err[0] = 0;
        if (!tree_eq(d1, d1->docs[0], d2, d2->docs[0], "$", 0, err, sizeof err)) {
            fprintf(stderr, "toml-suite: EMIT ROUNDTRIP MISMATCH %s: %s\n  emitted: %s\n", line,
                    err, out);
            ok = 0;
        } else {
            char* out2 = NULL;
            size_t olen2 = 0;
            YeptrisStatus est2 = yeptris_toml_emit(doc2, &out2, &olen2);
            if (est2 != YEPTRIS_OK || out2 == NULL || olen2 != olen ||
                (olen > 0 && memcmp(out2, out, olen) != 0)) {
                fprintf(stderr,
                        "toml-suite: EMIT NOT IDEMPOTENT %s (%zu vs %zu bytes)\n  first: %s\n  "
                        "second: %s\n",
                        line, olen, olen2, out, out2 != NULL ? out2 : "(null)");
                ok = 0;
            }
            free(out2);
        }
    }
    yeptris_document_free(doc2);
    free(out);
    return ok;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <toml-test/tests dir>\n", argv[0]);
        return 2;
    }
    const char* root = argv[1];
    char listpath[2048];
    snprintf(listpath, sizeof listpath, "%s/files-toml-1.0.0", root);
    FILE* lf = fopen(listpath, "r");
    if (lf == NULL) {
        fprintf(stderr, "toml-suite: cannot open %s (run scripts/fetch-corpora.sh)\n", listpath);
        return 77; /* ctest SKIP_RETURN_CODE */
    }
    char line[2048];
    int vtot = 0, vok = 0, vmatch = 0, rtrips = 0, itot = 0, iok = 0, bad = 0;
    while (fgets(line, sizeof line, lf) != NULL) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
            line[--n] = 0;
        }
        if (n < 5 || strcmp(line + n - 5, ".toml") != 0) {
            continue;
        }
        char path[4096];
        snprintf(path, sizeof path, "%s/%s", root, line);
        size_t len = 0;
        char* buf = slurp(path, &len);
        if (buf == NULL) {
            fprintf(stderr, "toml-suite: MISSING %s\n", line);
            bad++;
            continue;
        }
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_toml_parse(buf, len, 0, &st);
        int is_valid = strncmp(line, "valid/", 6) == 0;
        if (is_valid) {
            vtot++;
            if (doc == NULL) {
                uint32_t l = 0, c = 0;
                const char* msg = yeptris_last_error(&l, &c);
                fprintf(stderr, "toml-suite: VALID REJECTED %s: %s (%u:%u)\n", line, msg, l, c);
                bad++;
            } else {
                vok++;
                char jpath[4096];
                snprintf(jpath, sizeof jpath, "%s/%s", root, line);
                size_t jl = strlen(jpath);
                if (jl < 5 || jl - 5 + 6 > sizeof jpath) {
                    fprintf(stderr, "toml-suite: expected path too long %s\n", line);
                    bad++;
                    goto next_entry;
                }
                memcpy(jpath + jl - 5, ".json", 6);
                size_t jlen = 0;
                char* jbuf = slurp(jpath, &jlen);
                if (jbuf == NULL) {
                    fprintf(stderr, "toml-suite: missing expected %s\n", jpath);
                    bad++;
                } else {
                    YeptrisStatus jst = YEPTRIS_OK;
                    YeptrisDocument jdoc = yeptris_parse_json(jbuf, jlen, &jst);
                    if (jdoc == NULL) {
                        fprintf(stderr, "toml-suite: expected JSON unreadable %s\n", line);
                        bad++;
                    } else {
                        yeptris_document* tdoc = (yeptris_document*)doc;
                        yeptris_document* edoc = (yeptris_document*)jdoc;
                        yep_dom* tdom = yep_doc_dom(tdoc);
                        yep_dom* edom = yep_doc_dom(edoc);
                        if (tdom == NULL || edom == NULL || tdom->dcount != 1 ||
                            edom->dcount != 1) {
                            fprintf(stderr, "toml-suite: document roots unavailable %s\n", line);
                            bad++;
                        } else {
                            char err[1024];
                            err[0] = 0;
                            if (compare_val(tdom, tdom->docs[0], edom, edom->docs[0], "$", 0, err,
                                            sizeof err)) {
                                vmatch++;
                            } else {
                                fprintf(stderr, "toml-suite: VALUE MISMATCH %s: %s\n", line, err);
                                bad++;
                            }
                        }
                        yeptris_document_free(jdoc);
                    }
                    free(jbuf);
                }
                if (check_emit(doc, line)) {
                    rtrips++;
                } else {
                    bad++;
                }
            }
        } else {
            itot++;
            if (doc == NULL) {
                uint32_t l = 0, c = 0;
                const char* msg = yeptris_last_error(&l, &c);
                if (st != YEPTRIS_ERROR_PARSE && st != YEPTRIS_ERROR_ENCODING &&
                    st != YEPTRIS_ERROR_DEPTH && st != YEPTRIS_ERROR_MEMORY) {
                    fprintf(stderr, "toml-suite: INVALID wrong status %s (%d)\n", line, (int)st);
                    bad++;
                } else if (l < 1 || c < 1 || msg == NULL || msg[0] == 0) {
                    fprintf(stderr, "toml-suite: INVALID missing line:col %s (%u:%u)\n", line, l,
                            c);
                    bad++;
                } else {
                    iok++;
                }
            } else {
                fprintf(stderr, "toml-suite: INVALID ACCEPTED %s\n", line);
                bad++;
            }
        }
    next_entry:
        if (doc != NULL) {
            yeptris_document_free(doc);
        }
        free(buf);
    }
    fclose(lf);
    printf("toml-suite: valid parsed %d/%d, values matched %d/%d, invalid rejected %d/%d, "
           "emit round-trips %d/%d, failures %d\n",
           vok, vtot, vmatch, vtot, iok, itot, rtrips, vtot, bad);
    return bad == 0 ? 0 : 1;
}
