/* matrix.c — the three-axis conformance matrix (issue #2019).
 *
 * Reads the pinned yaml-test-suite src/ tree and scores every case on
 * three independent axes through the C core:
 *
 *   verdict  accept/reject — the suite's fail/error marker vs the
 *            engine's parse verdict (one parse, the engine entry);
 *   event    the suite's test.event tree vs the engine's event stream
 *            (the test_conformance comparison, valid cases only);
 *   json     the suite's `json` value vs the YAML-loaded value: the
 *            DOM under the 12_CORE resolver, aliases resolved, tags
 *            projected, numbers typed (cases carrying a json value;
 *            multi-document expectations are a JSON stream, one value
 *            per YAML document).
 *
 * The suite's json field inherits from the previous entry of the same
 * file when absent (YAMLTestSuite.pm's per-file cache rule) — the
 * loader (suite.c) applies it, so the JSON axis counts the same cases
 * the suite's data branch publishes.
 *
 * Modes:
 *   test_conformance_matrix [src_dir] [--baseline FILE]
 *       [--update-baseline FILE] [--report-json FILE]
 *       [--report-md FILE] [--verbose]
 *
 *   --baseline FILE        ratchet gate: every case that passed on an
 *                          axis in the baseline must still pass; a
 *                          regression exits 1, a case absent from the
 *                          baseline exits 1 (stale baseline — regenerate
 *                          it with --update-baseline). Improvements
 *                          (fail -> pass) are reported, not failed.
 *   --update-baseline FILE write the current matrix as the baseline
 *                          (same format as --report-json) after the
 *                          gate runs.
 *   --report-json FILE     write the machine-readable report.
 *   --report-md FILE       write the markdown summary.
 *
 * Exit codes: 0 ok; 1 regression / gate failure; 2 usage or I/O error;
 * 77 corpus absent (ctest SKIP_RETURN_CODE — the corpus is fetched by
 * scripts/fetch-corpora.sh).
 */

#define _POSIX_C_SOURCE 200809L /* strdup+dirent: glibc hides them under -std=c11 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris/dom.h>
#include <yeptris/json.h>
#include <yeptris/parse.h>
#include <yeptris/resolve.h>

#include "memory/allocator.h"
#include "parse/engine.h"
#include "suite.h"
#include "tree.h"

/* scripts/fetch-corpora.sh's YTS_PIN; keep the two in step. */
#define YTS_PIN "da267a5c4782e7361e82889e76c0dc7df0e1e870"

#define AXIS_NA (-1)
#define AXIS_FAIL 0
#define AXIS_PASS 1

typedef struct {
    const char* id;
    int verdict;
    int event;
    int json;
    char reason[160]; /* first failing axis's reason (verbose) */
} matrix_row;

static const char* axis_name(int a) {
    return a == AXIS_PASS ? "pass" : a == AXIS_FAIL ? "fail" : "na";
}

static int is_fail_case(const yts_case* c) {
    return (c->fail != NULL && strcmp(c->fail, "true\n") == 0) || c->error != NULL;
}

/* ---- event axis (the test_conformance comparison) ------------------- */

typedef struct {
    yts_tree tree;
    int accepted; /* 1 when the engine returned 0 */
} event_run;

static void event_run_case(const char* input, event_run* out) {
    yts_tree_init(&out->tree);
    yep_engine* eng = yep_engine_create(yep_system_allocator());
    yep_sink sink = {.on_event = yts_tree_on_event,
                     .ctx = &out->tree,
                     .on_flow_build = NULL,
                     .on_flow_commit = NULL,
                     .on_flow_rollback = NULL,
                     .on_block_pair = NULL,
                     .on_block_open = NULL,
                     .on_block_item = NULL};
    int rc = yep_engine_run(eng, input, strlen(input), &sink);
    out->accepted = (rc == 0);
    yep_engine_destroy(eng);
}

/* The test_conformance tree compare: trailing newline/space is file-format
 * noise, not data. */
static int tree_matches(const char* got, const char* expected) {
    const char* tb = got ? got : "";
    const char* et = expected ? expected : "";
    size_t tl = strlen(tb);
    size_t el = strlen(et);
    while (tl > 0 && (tb[tl - 1] == '\n' || tb[tl - 1] == ' ')) {
        tl--;
    }
    while (el > 0 && (et[el - 1] == '\n' || et[el - 1] == ' ')) {
        el--;
    }
    return tl == el && (tl == 0 || memcmp(tb, et, tl) == 0);
}

/* ---- JSON value axis ------------------------------------------------- */

/* Copies a scalar node's value bytes into a NUL-terminated buffer. Caller
 * frees. NULL for collections. */
static char* node_text(YeptrisNode n, size_t* len_out) {
    size_t len = 0;
    const char* p = yeptris_node_value(n, &len);
    if (p == NULL) {
        if (len_out != NULL) {
            *len_out = 0;
        }
        return NULL;
    }
    char* s = (char*)malloc(len + 1);
    if (s == NULL) {
        return NULL;
    }
    memcpy(s, p, len);
    s[len] = '\0';
    if (len_out != NULL) {
        *len_out = len;
    }
    return s;
}

enum { V_NULL, V_BOOL, V_NUM, V_STR, V_SEQ, V_MAP, V_OTHER };

static int value_class(YeptrisNode n) {
    switch (yeptris_node_kind(n)) {
    case YEPTRIS_NODE_SEQUENCE:
        return V_SEQ;
    case YEPTRIS_NODE_MAPPING:
        return V_MAP;
    case YEPTRIS_NODE_SCALAR:
        switch (yeptris_node_tag_id(n)) {
        case YEPTRIS_TAG_NULL:
            return V_NULL;
        case YEPTRIS_TAG_BOOL:
            return V_BOOL;
        case YEPTRIS_TAG_INT:
        case YEPTRIS_TAG_FLOAT:
            return V_NUM;
        default:
            return V_STR;
        }
    default:
        return V_OTHER;
    }
}

/* Resolves an alias chain (bounded). Returns NULL on a loop or a NULL
 * target. */
static YeptrisNode unalias(YeptrisNode n) {
    for (int i = 0; i < 64 && n != NULL; i++) {
        if (yeptris_node_kind(n) != YEPTRIS_NODE_ALIAS) {
            return n;
        }
        n = yeptris_node_alias_target(n);
    }
    return n != NULL && yeptris_node_kind(n) != YEPTRIS_NODE_ALIAS ? n : NULL;
}

/* Numeric value of a scalar with INT or FLOAT tag. Returns 1 ok. */
static int node_number(YeptrisNode n, int64_t* iv, int* is_int, double* dv) {
    YeptrisTagId tg = yeptris_node_tag_id(n);
    *is_int = 0;
    if (tg == YEPTRIS_TAG_INT) {
        int64_t v = 0;
        if (yeptris_node_int(n, &v) == YEPTRIS_OK) {
            *iv = v;
            *is_int = 1;
            *dv = (double)v;
            return 1;
        }
        char* s = node_text(n, NULL);
        if (s == NULL) {
            return 0;
        }
        *dv = strtod(s, NULL);
        free(s);
        return 1;
    }
    if (tg == YEPTRIS_TAG_FLOAT) {
        double d = 0;
        if (yeptris_node_float(n, &d) == YEPTRIS_OK) {
            *dv = d;
            return 1;
        }
        char* s = node_text(n, NULL);
        if (s == NULL) {
            return 0;
        }
        *dv = strtod(s, NULL);
        free(s);
        return 1;
    }
    return 0;
}

static int cmp_value(YeptrisNode y, YeptrisNode j, int depth);

/* The JSON string a YAML mapping key projects to. Returns a malloc'd
 * NUL-terminated buffer + length; NULL when the key is not a scalar
 * (collection keys have no JSON object spelling). */
static char* yaml_key_string(YeptrisNode key, size_t* len_out) {
    key = unalias(key);
    if (key == NULL || yeptris_node_kind(key) != YEPTRIS_NODE_SCALAR) {
        return NULL;
    }
    switch (yeptris_node_tag_id(key)) {
    case YEPTRIS_TAG_INT: {
        int64_t v = 0;
        if (yeptris_node_int(key, &v) == YEPTRIS_OK) {
            char buf[32];
            int nl = snprintf(buf, sizeof(buf), "%lld", (long long)v);
            char* s = (char*)malloc((size_t)nl + 1);
            if (s == NULL) {
                return NULL;
            }
            memcpy(s, buf, (size_t)nl + 1);
            if (len_out != NULL) {
                *len_out = (size_t)nl;
            }
            return s;
        }
        break;
    }
    case YEPTRIS_TAG_BOOL: {
        int b = 0;
        if (yeptris_node_bool(key, &b) == YEPTRIS_OK) {
            char* s = strdup(b ? "true" : "false");
            if (len_out != NULL) {
                *len_out = strlen(s);
            }
            return s;
        }
        break;
    }
    case YEPTRIS_TAG_NULL: {
        char* s = strdup("null");
        if (len_out != NULL) {
            *len_out = 4;
        }
        return s;
    }
    default:
        break;
    }
    return node_text(key, len_out);
}

static int key_bytes_equal(YeptrisNode jkey, const char* kbytes, size_t klen) {
    size_t jlen = 0;
    const char* jp = yeptris_node_value(jkey, &jlen);
    if (jp == NULL || yeptris_node_kind(jkey) != YEPTRIS_NODE_SCALAR) {
        return 0;
    }
    return jlen == klen && (klen == 0 || memcmp(jp, kbytes, klen) == 0);
}

/* Order-insensitive mapping compare: each YAML pair must match a distinct
 * JSON pair by projected key bytes and equal value. */
static int cmp_mappings(YeptrisNode y, YeptrisNode j, int depth) {
    size_t yn = yeptris_node_map_count(y);
    size_t jn = yeptris_node_map_count(j);
    if (yn != jn) {
        return 0;
    }
    if (yn == 0) {
        return 1;
    }
    if (yn > 65536) {
        return 0;
    }
    unsigned char* used = (unsigned char*)calloc(jn, 1);
    if (used == NULL) {
        return 0;
    }
    int ok = 1;
    for (size_t i = 0; i < yn && ok; i++) {
        YeptrisNode yk = NULL, yv = NULL;
        if (yeptris_node_map_at(y, i, &yk, &yv) != 0) {
            ok = 0;
            break;
        }
        size_t klen = 0;
        char* kb = yaml_key_string(yk, &klen);
        if (kb == NULL) {
            ok = 0;
            break;
        }
        int found = 0;
        for (size_t k = 0; k < jn; k++) {
            if (used[k]) {
                continue;
            }
            YeptrisNode jk = NULL, jv = NULL;
            if (yeptris_node_map_at(j, k, &jk, &jv) != 0) {
                continue;
            }
            if (!key_bytes_equal(jk, kb, klen)) {
                continue;
            }
            if (!cmp_value(yv, jv, depth + 1)) {
                continue;
            }
            used[k] = 1;
            found = 1;
            break;
        }
        free(kb);
        if (!found) {
            ok = 0;
        }
    }
    free(used);
    return ok;
}

/* The value compare: y is a YAML DOM node (alias-resolved here), j a
 * strict-JSON DOM node. */
static int cmp_value(YeptrisNode y, YeptrisNode j, int depth) {
    if (depth > 256 || y == NULL || j == NULL) {
        return 0;
    }
    y = unalias(y);
    if (y == NULL || yeptris_node_kind(j) == YEPTRIS_NODE_ALIAS) {
        return 0;
    }
    int yc = value_class(y);
    int jc = value_class(j);
    if (yc == V_SEQ) {
        if (jc != V_SEQ) {
            return 0;
        }
        size_t yn = yeptris_node_seq_count(y);
        size_t jn = yeptris_node_seq_count(j);
        if (yn != jn) {
            return 0;
        }
        for (size_t i = 0; i < yn; i++) {
            if (!cmp_value(yeptris_node_seq_at(y, i), yeptris_node_seq_at(j, i), depth + 1)) {
                return 0;
            }
        }
        return 1;
    }
    if (yc == V_MAP) {
        if (jc != V_MAP) {
            return 0;
        }
        return cmp_mappings(y, j, depth);
    }
    if (yc == V_OTHER) {
        return 0;
    }
    /* scalar: the JSON node must be a scalar */
    if (yeptris_node_kind(j) != YEPTRIS_NODE_SCALAR) {
        return 0;
    }
    if (yc != jc) {
        /* a JSON float may meet a YAML int (and vice versa): both are
         * numbers, handled together below */
        if (!(yc == V_NUM && jc == V_NUM)) {
            return 0;
        }
    }
    switch (yc) {
    case V_NULL:
        return 1;
    case V_BOOL: {
        int yb = 0, jb = 0;
        if (yeptris_node_bool(y, &yb) != YEPTRIS_OK || yeptris_node_bool(j, &jb) != YEPTRIS_OK) {
            return 0;
        }
        return yb == jb;
    }
    case V_NUM: {
        int64_t yi = 0, ji = 0;
        int yint = 0, jint = 0;
        double yd = 0, jd = 0;
        if (!node_number(y, &yi, &yint, &yd) || !node_number(j, &ji, &jint, &jd)) {
            return 0;
        }
        if (yint && jint) {
            return yi == ji;
        }
        return yd == jd;
    }
    default: { /* V_STR and any other scalar class projected as string */
        size_t yl = 0, jl = 0;
        const char* yp = yeptris_node_value(y, &yl);
        const char* jp = yeptris_node_value(j, &jl);
        if (yp == NULL || jp == NULL) {
            return 0;
        }
        return yl == jl && (yl == 0 || memcmp(yp, jp, yl) == 0);
    }
    }
}

typedef struct {
    const char* p;
    size_t len;
} jspan;

static int is_json_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* Splits a JSON stream (the suite's multi-document json field: one JSON
 * value per YAML document) into top-level value spans. Returns 1 ok. */
static int split_json_stream(const char* s, size_t n, jspan** out, size_t* count) {
    size_t cap = 8, cnt = 0;
    jspan* arr = (jspan*)malloc(cap * sizeof(jspan));
    if (arr == NULL) {
        return 0;
    }
    size_t i = 0;
    for (;;) {
        while (i < n && is_json_ws(s[i])) {
            i++;
        }
        if (i >= n) {
            break;
        }
        size_t start = i;
        char c = s[i];
        if (c == '{' || c == '[') {
            int depth = 0;
            int instr = 0;
            int esc = 0;
            int closed = 0;
            for (; i < n; i++) {
                char d = s[i];
                if (instr) {
                    if (esc) {
                        esc = 0;
                    } else if (d == '\\') {
                        esc = 1;
                    } else if (d == '"') {
                        instr = 0;
                    }
                } else if (d == '"') {
                    instr = 1;
                } else if (d == '{' || d == '[') {
                    depth++;
                } else if (d == '}' || d == ']') {
                    depth--;
                    if (depth == 0) {
                        i++;
                        closed = 1;
                        break;
                    }
                    if (depth < 0) {
                        free(arr);
                        return 0;
                    }
                }
            }
            if (!closed || depth != 0) {
                free(arr);
                return 0;
            }
        } else if (c == '"') {
            i++;
            int esc = 0;
            int closed = 0;
            for (; i < n; i++) {
                char d = s[i];
                if (esc) {
                    esc = 0;
                } else if (d == '\\') {
                    esc = 1;
                } else if (d == '"') {
                    i++;
                    closed = 1;
                    break;
                }
            }
            if (!closed) {
                free(arr);
                return 0;
            }
        } else {
            /* a top-level number / true / false / null token */
            while (i < n && !is_json_ws(s[i]) && s[i] != ',' && s[i] != ']' && s[i] != '}') {
                i++;
            }
        }
        if (cnt == cap) {
            cap *= 2;
            jspan* grown = (jspan*)realloc(arr, cap * sizeof(jspan));
            if (grown == NULL) {
                free(arr);
                return 0;
            }
            arr = grown;
        }
        arr[cnt].p = s + start;
        arr[cnt].len = i - start;
        cnt++;
    }
    *out = arr;
    *count = cnt;
    return 1;
}

/* The JSON value axis for one case. Returns 1 when the YAML-loaded value
 * equals the suite's expected JSON value(s); fills `reason` on failure. */
static int json_axis_match(const char* input, size_t ilen, const char* expected, char* reason,
                           size_t rcap) {
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument ydoc = yeptris_parse(input, ilen, &st);
    if (ydoc == NULL && st != YEPTRIS_OK) {
        snprintf(reason, rcap, "yaml parse failed (status %d)", (int)st);
        return 0;
    }
    /* NULL + OK is a valid EMPTY stream (comments/blank only): zero
     * documents, matching the suite's `json: ''` (zero JSON values). */
    size_t ydocs = ydoc != NULL ? yeptris_document_count(ydoc) : 0;
    jspan* spans = NULL;
    size_t nspans = 0;
    if (!split_json_stream(expected, strlen(expected), &spans, &nspans)) {
        yeptris_document_free(ydoc);
        snprintf(reason, rcap, "expected json stream did not split");
        return 0;
    }
    if (ydocs != nspans) {
        snprintf(reason, rcap, "document count %zu != expected json values %zu", ydocs, nspans);
        free(spans);
        yeptris_document_free(ydoc);
        return 0;
    }
    int ok = 1;
    for (size_t k = 0; k < nspans && ok; k++) {
        YeptrisStatus jst = YEPTRIS_OK;
        YeptrisDocument jdoc = yeptris_parse_json(spans[k].p, spans[k].len, &jst);
        if (jdoc == NULL) {
            snprintf(reason, rcap, "doc %zu: expected json did not parse (status %d)", k, (int)jst);
            ok = 0;
            break;
        }
        YeptrisNode yroot = yeptris_document_root(ydoc, k);
        YeptrisNode jroot = yeptris_document_root(jdoc, 0);
        if (!cmp_value(yroot, jroot, 0)) {
            snprintf(reason, rcap, "doc %zu: value mismatch", k);
            ok = 0;
        }
        yeptris_document_free(jdoc);
    }
    free(spans);
    yeptris_document_free(ydoc);
    return ok;
}

/* ---- report writing -------------------------------------------------- */

static void fprint_json_string(FILE* f, const char* s) {
    fputc('"', f);
    for (const unsigned char* p = (const unsigned char*)s; *p != '\0'; p++) {
        if (*p == '"' || *p == '\\') {
            fputc('\\', f);
            fputc((int)*p, f);
        } else if (*p < 0x20) {
            fprintf(f, "\\u%04x", (unsigned)*p);
        } else {
            fputc((int)*p, f);
        }
    }
    fputc('"', f);
}

static void count_axis(const matrix_row* rows, long n, int which, long* pass, long* fail,
                       long* na) {
    *pass = *fail = *na = 0;
    for (long i = 0; i < n; i++) {
        int a = which == 0 ? rows[i].verdict : which == 1 ? rows[i].event : rows[i].json;
        if (a == AXIS_PASS) {
            (*pass)++;
        } else if (a == AXIS_FAIL) {
            (*fail)++;
        } else {
            (*na)++;
        }
    }
}

static int write_report_json(const char* path, const matrix_row* rows, long n) {
    FILE* f = fopen(path, "w");
    if (f == NULL) {
        return 0;
    }
    long vp, vf, vn, ep, ef, en, jp, jf, jn;
    count_axis(rows, n, 0, &vp, &vf, &vn);
    count_axis(rows, n, 1, &ep, &ef, &en);
    count_axis(rows, n, 2, &jp, &jf, &jn);
    fprintf(f, "{\n");
    fprintf(f, "  \"suite\": \"yaml-test-suite\",\n");
    fprintf(f, "  \"pin\": \"%s\",\n", YTS_PIN);
    fprintf(f, "  \"cases\": %ld,\n", n);
    fprintf(f, "  \"summary\": {\n");
    fprintf(f, "    \"verdict\": {\"pass\": %ld, \"fail\": %ld, \"na\": %ld},\n", vp, vf, vn);
    fprintf(f, "    \"event\": {\"pass\": %ld, \"fail\": %ld, \"na\": %ld},\n", ep, ef, en);
    fprintf(f, "    \"json\": {\"pass\": %ld, \"fail\": %ld, \"na\": %ld}\n", jp, jf, jn);
    fprintf(f, "  },\n");
    fprintf(f, "  \"rows\": [\n");
    for (long i = 0; i < n; i++) {
        fprintf(f, "    {\"id\": ");
        fprint_json_string(f, rows[i].id);
        fprintf(f, ", \"verdict\": \"%s\", \"event\": \"%s\", \"json\": \"%s\"}%s\n",
                axis_name(rows[i].verdict), axis_name(rows[i].event), axis_name(rows[i].json),
                i + 1 < n ? "," : "");
    }
    fprintf(f, "  ]\n}\n");
    int bad = ferror(f);
    fclose(f);
    return !bad;
}

static int write_report_md(const char* path, const matrix_row* rows, long n) {
    FILE* f = fopen(path, "w");
    if (f == NULL) {
        return 0;
    }
    long vp, vf, vn, ep, ef, en, jp, jf, jn;
    count_axis(rows, n, 0, &vp, &vf, &vn);
    count_axis(rows, n, 1, &ep, &ef, &en);
    count_axis(rows, n, 2, &jp, &jf, &jn);
    fprintf(f, "# Conformance matrix — yaml-test-suite\n\n");
    fprintf(f, "Corpus pin: `%s` — %ld cases.\n\n", YTS_PIN, n);
    fprintf(f, "| axis | pass | fail | na |\n|---|---|---|---|\n");
    fprintf(f, "| verdict (accept/reject) | %ld | %ld | %ld |\n", vp, vf, vn);
    fprintf(f, "| event stream | %ld | %ld | %ld |\n", ep, ef, en);
    fprintf(f, "| JSON value | %ld | %ld | %ld |\n\n", jp, jf, jn);
    fprintf(f, "## Failing cases\n\n");
    long failures = 0;
    for (long i = 0; i < n; i++) {
        if (rows[i].verdict == AXIS_FAIL || rows[i].event == AXIS_FAIL ||
            rows[i].json == AXIS_FAIL) {
            failures++;
        }
    }
    if (failures == 0) {
        fprintf(f, "None.\n");
    } else {
        fprintf(f, "| id | verdict | event | json | reason |\n|---|---|---|---|---|\n");
        for (long i = 0; i < n; i++) {
            if (rows[i].verdict == AXIS_FAIL || rows[i].event == AXIS_FAIL ||
                rows[i].json == AXIS_FAIL) {
                fprintf(f, "| %s | %s | %s | %s | %s |\n", rows[i].id, axis_name(rows[i].verdict),
                        axis_name(rows[i].event), axis_name(rows[i].json), rows[i].reason);
            }
        }
    }
    int bad = ferror(f);
    fclose(f);
    return !bad;
}

/* ---- baseline ratchet ------------------------------------------------ */

typedef struct {
    char id[16];
    char verdict[8];
    char event[8];
    char json[8];
} base_row;

static int extract_field(const char* line, const char* key, char* out, size_t cap) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\": \"", key);
    const char* p = strstr(line, pat);
    if (p == NULL) {
        return 0;
    }
    p += strlen(pat);
    const char* e = strchr(p, '"');
    if (e == NULL) {
        return 0;
    }
    size_t len = (size_t)(e - p);
    if (len >= cap) {
        len = cap - 1;
    }
    memcpy(out, p, len);
    out[len] = '\0';
    return 1;
}

static int load_baseline(const char* path, base_row** out, long* n_out) {
    FILE* f = fopen(path, "r");
    if (f == NULL) {
        return 0;
    }
    long cap = 512, n = 0;
    base_row* rows = (base_row*)malloc((size_t)cap * sizeof(base_row));
    if (rows == NULL) {
        fclose(f);
        return 0;
    }
    char line[1024];
    while (fgets(line, sizeof(line), f) != NULL) {
        if (strstr(line, "{\"id\":") == NULL) {
            continue;
        }
        base_row r;
        memset(&r, 0, sizeof(r));
        if (!extract_field(line, "id", r.id, sizeof(r.id)) ||
            !extract_field(line, "verdict", r.verdict, sizeof(r.verdict)) ||
            !extract_field(line, "event", r.event, sizeof(r.event)) ||
            !extract_field(line, "json", r.json, sizeof(r.json))) {
            continue;
        }
        if (n == cap) {
            cap *= 2;
            base_row* grown = (base_row*)realloc(rows, (size_t)cap * sizeof(base_row));
            if (grown == NULL) {
                free(rows);
                fclose(f);
                return 0;
            }
            rows = grown;
        }
        rows[n++] = r;
    }
    fclose(f);
    *out = rows;
    *n_out = n;
    return 1;
}

typedef struct {
    long regressions;
    long improvements;
    long missing_in_baseline;
    long stale_in_baseline;
} gate_result;

static const char* base_axis(const base_row* b, int which) {
    return which == 0 ? b->verdict : which == 1 ? b->event : b->json;
}

static gate_result run_gate(const base_row* base, long bn, const matrix_row* rows, long n,
                            int verbose) {
    gate_result g = {0, 0, 0, 0};
    unsigned char* matched = (unsigned char*)calloc((size_t)(bn > 0 ? bn : 1), 1);
    for (long i = 0; i < n; i++) {
        const base_row* b = NULL;
        long bidx = -1;
        for (long k = 0; k < bn; k++) {
            if (strcmp(base[k].id, rows[i].id) == 0) {
                b = &base[k];
                bidx = k;
                break;
            }
        }
        if (b == NULL) {
            g.missing_in_baseline++;
            printf("NEW %s: absent from the baseline (regenerate with --update-baseline)\n",
                   rows[i].id);
            continue;
        }
        matched[bidx] = 1;
        for (int axis = 0; axis < 3; axis++) {
            int cur = axis == 0 ? rows[i].verdict : axis == 1 ? rows[i].event : rows[i].json;
            const char* cur_name = axis_name(cur);
            const char* base_name = base_axis(b, axis);
            if (strcmp(base_name, "pass") == 0 && cur != AXIS_PASS) {
                g.regressions++;
                printf("REGRESSION %s %s: pass -> %s\n", rows[i].id,
                       axis == 0   ? "verdict"
                       : axis == 1 ? "event"
                                   : "json",
                       cur_name);
            } else if (strcmp(base_name, "pass") != 0 && cur == AXIS_PASS) {
                g.improvements++;
                if (verbose) {
                    printf("IMPROVED %s %s: %s -> pass\n", rows[i].id,
                           axis == 0   ? "verdict"
                           : axis == 1 ? "event"
                                       : "json",
                           base_name);
                }
            }
        }
    }
    for (long k = 0; k < bn; k++) {
        if (matched[k]) {
            continue;
        }
        g.stale_in_baseline++;
        if (verbose) {
            printf("STALE %s: in the baseline, absent from the corpus\n", base[k].id);
        }
    }
    free(matched);
    return g;
}

static void usage(FILE* out) {
    fprintf(out, "usage: test_conformance_matrix [src_dir] [--baseline FILE]\n"
                 "         [--update-baseline FILE] [--report-json FILE] [--report-md FILE]\n"
                 "         [--verbose]\n");
}

int main(int argc, char** argv) {
    const char* dir = "test/conformance/data/yaml-test-suite/src";
    const char* baseline = NULL;
    const char* update = NULL;
    const char* report_json = NULL;
    const char* report_md = NULL;
    int verbose = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--baseline") == 0 && i + 1 < argc) {
            baseline = argv[++i];
        } else if (strcmp(argv[i], "--update-baseline") == 0 && i + 1 < argc) {
            update = argv[++i];
        } else if (strcmp(argv[i], "--report-json") == 0 && i + 1 < argc) {
            report_json = argv[++i];
        } else if (strcmp(argv[i], "--report-md") == 0 && i + 1 < argc) {
            report_md = argv[++i];
        } else if (strcmp(argv[i], "--verbose") == 0) {
            verbose = 1;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "conformance-matrix: unknown option '%s'\n", argv[i]);
            usage(stderr);
            return 2;
        } else {
            dir = argv[i];
        }
    }

    yts_case* cases = NULL;
    long n = yts_load(dir, &cases);
    if (n <= 0) {
        fprintf(stderr, "conformance-matrix: no cases at %s (run scripts/fetch-corpora.sh)\n", dir);
        return 77;
    }

    matrix_row* rows = (matrix_row*)calloc((size_t)n, sizeof(matrix_row));
    if (rows == NULL) {
        fprintf(stderr, "conformance-matrix: out of memory\n");
        yts_free(cases, n);
        return 2;
    }

    for (long i = 0; i < n; i++) {
        const yts_case* c = &cases[i];
        matrix_row* r = &rows[i];
        r->id = c->id;
        r->verdict = AXIS_NA;
        r->event = AXIS_NA;
        r->json = AXIS_NA;
        int fail_case = is_fail_case(c);
        char* input = yts_case_input(c);
        if (input == NULL) {
            snprintf(r->reason, sizeof(r->reason), "input preparation failed");
            r->verdict = AXIS_FAIL;
            r->event = AXIS_FAIL;
            r->json = AXIS_FAIL;
            continue;
        }
        event_run er;
        event_run_case(input, &er);
        /* verdict: the suite's fail marker vs the engine verdict */
        r->verdict = fail_case ? (er.accepted ? AXIS_FAIL : AXIS_PASS)
                               : (er.accepted ? AXIS_PASS : AXIS_FAIL);
        if (r->verdict == AXIS_FAIL) {
            snprintf(r->reason, sizeof(r->reason),
                     fail_case ? "accepted but the suite marks the input invalid"
                               : "rejected but the suite expects a valid document");
        }
        /* event: the expected tree (valid cases carrying one) */
        if (!fail_case && c->tree != NULL) {
            r->event = tree_matches(er.tree.buf, c->tree) ? AXIS_PASS : AXIS_FAIL;
            if (r->event == AXIS_FAIL && r->reason[0] == '\0') {
                snprintf(r->reason, sizeof(r->reason), "event tree mismatch");
            }
        }
        /* json: the expected value (valid cases carrying one) */
        if (!fail_case && c->json != NULL) {
            char jr[128] = "";
            /* the suite spells an empty JSON expectation `''` (an empty
             * YAML scalar): zero JSON values, one per empty document */
            const char* jexp = c->json;
            if (jexp[0] == '\'' && jexp[1] == '\'') {
                jexp = "";
            }
            if (json_axis_match(input, strlen(input), jexp, jr, sizeof(jr))) {
                r->json = AXIS_PASS;
            } else {
                r->json = AXIS_FAIL;
                if (r->reason[0] == '\0') {
                    snprintf(r->reason, sizeof(r->reason), "json: %s", jr);
                }
            }
        }
        yts_tree_free(&er.tree);
        free(input);
    }

    long vp, vf, vn, ep, ef, en, jp, jf, jn;
    count_axis(rows, n, 0, &vp, &vf, &vn);
    count_axis(rows, n, 1, &ep, &ef, &en);
    count_axis(rows, n, 2, &jp, &jf, &jn);

    if (verbose) {
        for (long i = 0; i < n; i++) {
            if (rows[i].verdict == AXIS_FAIL || rows[i].event == AXIS_FAIL ||
                rows[i].json == AXIS_FAIL) {
                printf("FAIL %s verdict=%s event=%s json=%s %s\n", rows[i].id,
                       axis_name(rows[i].verdict), axis_name(rows[i].event),
                       axis_name(rows[i].json), rows[i].reason);
            }
        }
    }

    printf("conformance-matrix: %ld cases — verdict %ld/%ld, event %ld/%ld, json %ld/%ld "
           "(%ld json cases, %ld na)\n",
           n, vp, vp + vf, ep, ep + ef, jp, jp + jf, jp + jf, jn);

    int rc = 0;
    if (baseline != NULL) {
        base_row* base = NULL;
        long bn = 0;
        if (!load_baseline(baseline, &base, &bn)) {
            fprintf(stderr, "conformance-matrix: cannot read baseline %s\n", baseline);
            free(rows);
            yts_free(cases, n);
            return 2;
        }
        gate_result g = run_gate(base, bn, rows, n, verbose);
        printf("baseline: %s — regressions %ld, improvements %ld, new %ld, stale %ld\n", baseline,
               g.regressions, g.improvements, g.missing_in_baseline, g.stale_in_baseline);
        if (g.regressions > 0 || g.missing_in_baseline > 0) {
            rc = 1;
        } else if (g.improvements > 0 && update == NULL) {
            printf("base: %ld improvement(s) — ratchet the baseline with "
                   "--update-baseline\n",
                   g.improvements);
        }
        free(base);
    }

    if (report_json != NULL && !write_report_json(report_json, rows, n)) {
        fprintf(stderr, "conformance-matrix: cannot write %s\n", report_json);
        rc = 2;
    }
    if (report_md != NULL && !write_report_md(report_md, rows, n)) {
        fprintf(stderr, "conformance-matrix: cannot write %s\n", report_md);
        rc = 2;
    }
    if (update != NULL && !write_report_json(update, rows, n)) {
        fprintf(stderr, "conformance-matrix: cannot write %s\n", update);
        rc = 2;
    }

    free(rows);
    yts_free(cases, n);
    return rc;
}
