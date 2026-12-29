/* drv_libfyaml.c — consensus-matrix driver: libfyaml's document tree.
 *
 * Usage: drv_libfyaml <manifest> <outdir> (see canon.h).
 * Build: cc -O2 -I<libfyaml>/include drv_libfyaml.c <libfyaml>/build/libfyaml.a
 */
/* (no _POSIX_C_SOURCE: it hides macOS's BYTE_ORDER macros from
 * libfyaml-endian.h — the header's #error names the conflict) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>

#include "canon.h"

typedef struct {
    const void** v;
    size_t n;
    size_t cap;
} ptr_set;

static int set_has(const ptr_set* s, const void* p) {
    for (size_t i = 0; i < s->n; i++) {
        if (s->v[i] == p) {
            return 1;
        }
    }
    return 0;
}

static int set_push(ptr_set* s, const void* p) {
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 64;
        const void** q = (const void**)realloc(s->v, cap * sizeof(void*));
        if (q == NULL) {
            return -1;
        }
        s->v = q;
        s->cap = cap;
    }
    s->v[s->n++] = p;
    return 0;
}

static void emit_node(FILE* f, struct fy_node* n, ptr_set* active);

static void emit_alias(FILE* f, struct fy_node* n, ptr_set* active) {
    struct fy_node* t = fy_node_dereference(n);
    for (int hops = 0; t != NULL && fy_node_is_alias(t) && hops < 64; hops++) {
        t = fy_node_dereference(t);
    }
    if (t == NULL) {
        cs_unresolved(f);
        return;
    }
    if (set_has(active, t)) {
        cs_cycle(f);
        return;
    }
    emit_node(f, t, active);
}

static void emit_node(FILE* f, struct fy_node* n, ptr_set* active) {
    if (n == NULL) {
        cs_scalar(f, "", 0);
        return;
    }
    if (fy_node_is_alias(n)) {
        emit_alias(f, n, active);
        return;
    }
    switch (fy_node_get_type(n)) {
    case FYNT_SCALAR: {
        size_t len = 0;
        const char* p = fy_node_get_scalar(n, &len);
        cs_scalar(f, p != NULL ? p : "", p != NULL ? len : 0);
        break;
    }
    case FYNT_SEQUENCE: {
        if (set_has(active, n)) {
            cs_cycle(f);
            return;
        }
        set_push(active, n);
        cs_seq_open(f);
        void* prev = NULL;
        struct fy_node* ch;
        while ((ch = fy_node_sequence_iterate(n, &prev)) != NULL) {
            emit_node(f, ch, active);
        }
        cs_seq_close(f);
        active->n--;
        break;
    }
    case FYNT_MAPPING: {
        if (set_has(active, n)) {
            cs_cycle(f);
            return;
        }
        set_push(active, n);
        cs_map_open(f);
        void* prev = NULL;
        struct fy_node_pair* p;
        while ((p = fy_node_mapping_iterate(n, &prev)) != NULL) {
            emit_node(f, fy_node_pair_key(p), active);
            emit_node(f, fy_node_pair_value(p), active);
        }
        cs_map_close(f);
        active->n--;
        break;
    }
    default:
        cs_unresolved(f);
        break;
    }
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

static int process_input(const unsigned char* in, size_t len, const char* out_path, ptr_set* active) {
    struct fy_parse_cfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.flags = FYPCF_QUIET;
    struct fy_parser* fyp = fy_parser_create(&cfg);
    if (fyp == NULL) {
        return -1;
    }
    if (fy_parser_set_string(fyp, (const char*)in, len) != 0) {
        fy_parser_destroy(fyp);
        return -1;
    }
    FILE* of = fopen(out_path, "wb");
    if (of == NULL) {
        fy_parser_destroy(fyp);
        return -1;
    }
    int ok = 1;
    for (;;) {
        struct fy_document* fyd = fy_parse_load_document(fyp);
        if (fyd == NULL) {
            break;
        }
        cs_doc_open(of);
        active->n = 0;
        emit_node(of, fy_document_root(fyd), active);
        cs_doc_close(of);
        fy_parse_document_destroy(fyp, fyd);
    }
    if (fy_parser_get_stream_error(fyp)) {
        ok = 0;
    }
    fclose(of);
    fy_parser_destroy(fyp);
    return ok ? 0 : -1;
}

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <manifest> <outdir>\n", argv[0]);
        return 2;
    }
    FILE* mf = fopen(argv[1], "r");
    if (mf == NULL) {
        fprintf(stderr, "drv_libfyaml: cannot open manifest %s\n", argv[1]);
        return 2;
    }
    char line[8192];
    long total = 0, accepted = 0, rejected = 0;
    ptr_set active = {0};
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
            fprintf(stderr, "drv_libfyaml: cannot read %s\n", path);
            return 2;
        }
        char canon_path[8192], tmp_path[8200], rej_path[8192];
        make_path(canon_path, sizeof(canon_path), argv[2], key, ".canon");
        make_path(tmp_path, sizeof(tmp_path), argv[2], key, ".canon.tmp");
        make_path(rej_path, sizeof(rej_path), argv[2], key, ".reject");
        total++;
        if (process_input(in, in_len, tmp_path, &active) == 0) {
            if (rename(tmp_path, canon_path) != 0) {
                fprintf(stderr, "drv_libfyaml: cannot rename %s\n", tmp_path);
                return 2;
            }
            accepted++;
        } else {
            remove(tmp_path);
            FILE* rf = fopen(rej_path, "wb");
            if (rf != NULL) {
                fclose(rf);
            }
            rejected++;
        }
        free(in);
    }
    fclose(mf);
    free(active.v);
    fprintf(stderr, "drv_libfyaml: %ld inputs (%ld accept, %ld reject)\n", total, accepted,
            rejected);
    return 0;
}
