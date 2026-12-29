/* drv_yeptris.c — consensus-matrix driver: the yeptris C DOM.
 *
 * Usage: drv_yeptris <manifest> <outdir>
 * Manifest lines: <key> TAB <path>. Per input writes <outdir>/<key>.canon
 * (the canonical stream, see canon.h) on parse success, or
 * <outdir>/<key>.reject on a parse error.
 *
 * Build: cc -O2 -Isrc/include drv_yeptris.c build/src/libyeptris.a -lpthread
 */
#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris/dom.h>
#include <yeptris/parse.h>

#include "canon.h"

typedef struct {
    uint32_t* ids;
    size_t n;
    size_t cap;
} active_set;

static int active_has(const active_set* a, uint32_t id) {
    for (size_t i = 0; i < a->n; i++) {
        if (a->ids[i] == id) {
            return 1;
        }
    }
    return 0;
}

static int active_push(active_set* a, uint32_t id) {
    if (a->n == a->cap) {
        size_t cap = a->cap ? a->cap * 2 : 64;
        uint32_t* q = (uint32_t*)realloc(a->ids, cap * sizeof(uint32_t));
        if (q == NULL) {
            return -1;
        }
        a->ids = q;
        a->cap = cap;
    }
    a->ids[a->n++] = id;
    return 0;
}

static void active_pop(active_set* a) {
    if (a->n > 0) {
        a->n--;
    }
}

static int emit_node(FILE* f, YeptrisNode node, active_set* active, int from_alias);

/* Follows an alias chain (bounded) and renders its target, or C when the
 * target is an active ancestor, U when the chain has no end. */
static int emit_alias(FILE* f, YeptrisNode node, active_set* active) {
    for (int hops = 0; hops < 64; hops++) {
        YeptrisNodeKind k = yeptris_node_kind(node);
        if (k != YEPTRIS_NODE_ALIAS) {
            return emit_node(f, node, active, 1);
        }
        YeptrisNode target = yeptris_node_alias_target(node);
        if (target == NULL) {
            cs_unresolved(f);
            return 0;
        }
        if (active_has(active, yeptris_node_id(target))) {
            cs_cycle(f);
            return 0;
        }
        node = target;
    }
    cs_unresolved(f);
    return 0;
}

/* `from_alias` is 1 when the node is being rendered as an alias target:
 * the active-set check already happened, so the node is rendered even
 * though (being the same object) its id would otherwise look active. */
static int emit_node(FILE* f, YeptrisNode node, active_set* active, int from_alias) {
    (void)from_alias;
    if (node == NULL) {
        /* a null document root renders as the empty scalar */
        cs_scalar(f, "", 0);
        return 0;
    }
    switch (yeptris_node_kind(node)) {
    case YEPTRIS_NODE_SCALAR: {
        size_t n = 0;
        const char* v = yeptris_node_value(node, &n);
        cs_scalar(f, v != NULL ? v : "", v != NULL ? n : 0);
        return 0;
    }
    case YEPTRIS_NODE_SEQUENCE: {
        uint32_t id = yeptris_node_id(node);
        if (active_has(active, id)) {
            cs_cycle(f);
            return 0;
        }
        if (active_push(active, id) != 0) {
            return -1;
        }
        cs_seq_open(f);
        size_t n = yeptris_node_seq_count(node);
        for (size_t i = 0; i < n; i++) {
            YeptrisNode ch = yeptris_node_seq_at(node, i);
            if (ch != NULL && yeptris_node_kind(ch) == YEPTRIS_NODE_ALIAS) {
                if (emit_alias(f, ch, active) != 0) {
                    return -1;
                }
            } else if (emit_node(f, ch, active, 0) != 0) {
                return -1;
            }
        }
        cs_seq_close(f);
        active_pop(active);
        return 0;
    }
    case YEPTRIS_NODE_MAPPING: {
        uint32_t id = yeptris_node_id(node);
        if (active_has(active, id)) {
            cs_cycle(f);
            return 0;
        }
        if (active_push(active, id) != 0) {
            return -1;
        }
        cs_map_open(f);
        size_t n = yeptris_node_map_count(node);
        for (size_t i = 0; i < n; i++) {
            YeptrisNode k = NULL;
            YeptrisNode v = NULL;
            if (yeptris_node_map_at(node, i, &k, &v) != 0) {
                break;
            }
            if (k != NULL && yeptris_node_kind(k) == YEPTRIS_NODE_ALIAS) {
                if (emit_alias(f, k, active) != 0) {
                    return -1;
                }
            } else if (emit_node(f, k, active, 0) != 0) {
                return -1;
            }
            if (v != NULL && yeptris_node_kind(v) == YEPTRIS_NODE_ALIAS) {
                if (emit_alias(f, v, active) != 0) {
                    return -1;
                }
            } else if (emit_node(f, v, active, 0) != 0) {
                return -1;
            }
        }
        cs_map_close(f);
        active_pop(active);
        return 0;
    }
    case YEPTRIS_NODE_ALIAS:
        return emit_alias(f, node, active);
    }
    return -1;
}

static unsigned char* read_file(const char* path, size_t* out_len) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    size_t cap = 65536, n = 0;
    unsigned char* buf = (unsigned char*)malloc(cap);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    for (;;) {
        if (n == cap) {
            cap *= 2;
            unsigned char* q = (unsigned char*)realloc(buf, cap);
            if (q == NULL) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = q;
        }
        size_t got = fread(buf + n, 1, cap - n, f);
        n += got;
        if (got == 0) {
            break;
        }
    }
    fclose(f);
    *out_len = n;
    return buf;
}

static void make_path(char* out, size_t cap, const char* dir, const char* key, const char* ext) {
    snprintf(out, cap, "%s/%s%s", dir, key, ext);
}

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <manifest> <outdir>\n", argv[0]);
        return 2;
    }
    const char* manifest = argv[1];
    const char* outdir = argv[2];
    FILE* mf = fopen(manifest, "r");
    if (mf == NULL) {
        fprintf(stderr, "drv_yeptris: cannot open manifest %s\n", manifest);
        return 2;
    }
    char line[8192];
    long total = 0, accepted = 0, rejected = 0;
    active_set active;
    memset(&active, 0, sizeof(active));
    while (fgets(line, sizeof(line), mf) != NULL) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0) {
            continue;
        }
        char* tab = strchr(line, '\t');
        if (tab == NULL) {
            continue;
        }
        *tab = '\0';
        const char* key = line;
        const char* path = tab + 1;
        size_t in_len = 0;
        unsigned char* in = read_file(path, &in_len);
        if (in == NULL) {
            fprintf(stderr, "drv_yeptris: cannot read %s\n", path);
            return 2;
        }
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse((const char*)in, in_len, &st);
        char out_path[8192];
        total++;
        if (doc == NULL && st == YEPTRIS_OK) {
            /* the empty stream: a valid answer with zero documents */
            make_path(out_path, sizeof(out_path), outdir, key, ".canon");
            FILE* of = fopen(out_path, "wb");
            if (of != NULL) {
                fclose(of);
            }
            accepted++;
            free(in);
            continue;
        }
        if (doc == NULL) {
            make_path(out_path, sizeof(out_path), outdir, key, ".reject");
            FILE* of = fopen(out_path, "wb");
            if (of != NULL) {
                fclose(of);
            }
            rejected++;
            free(in);
            continue;
        }
        make_path(out_path, sizeof(out_path), outdir, key, ".canon");
        FILE* of = fopen(out_path, "wb");
        if (of == NULL) {
            fprintf(stderr, "drv_yeptris: cannot write %s\n", out_path);
            yeptris_document_free(doc);
            free(in);
            return 2;
        }
        int rc = 0;
        size_t ndocs = yeptris_document_count(doc);
        for (size_t d = 0; d < ndocs && rc == 0; d++) {
            cs_doc_open(of);
            active.n = 0;
            YeptrisNode root = yeptris_document_root(doc, d);
            rc = emit_node(of, root, &active, 0);
            cs_doc_close(of);
        }
        fclose(of);
        if (rc != 0) {
            fprintf(stderr, "drv_yeptris: emit failed for %s\n", key);
            yeptris_document_free(doc);
            free(in);
            return 2;
        }
        accepted++;
        yeptris_document_free(doc);
        free(in);
    }
    fclose(mf);
    free(active.ids);
    fprintf(stderr, "drv_yeptris: %ld inputs (%ld accept, %ld reject)\n", total, accepted,
            rejected);
    return 0;
}
