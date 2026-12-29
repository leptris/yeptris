/* drv_libyaml.c — consensus-matrix driver: libyaml's event stream.
 *
 * Usage: drv_libyaml <manifest> <outdir> (see canon.h for the grammar).
 * Build: cc -O2 -I<libyaml>/include drv_libyaml.c <libyaml>/build/libyaml.a
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yaml.h>

#include "canon.h"

typedef struct ynode {
    char kind; /* 'S' scalar, 'Q' seq, 'M' map, 'A' alias */
    char* text;
    size_t text_len;
    struct ynode** kids;
    size_t nkids;
    size_t cap;
    struct ynode* target; /* 'A' only: the anchor's node, NULL when unbound */
} ynode;

typedef struct {
    char* name;
    ynode* node;
} anchor_entry;

typedef struct {
    ynode** roots;
    size_t nroots;
    size_t cap;
} doc_list;

static ynode* node_new(char kind) {
    ynode* n = (ynode*)calloc(1, sizeof(ynode));
    if (n != NULL) {
        n->kind = kind;
    }
    return n;
}

static void node_free(ynode* n) {
    if (n == NULL) {
        return;
    }
    free(n->text);
    for (size_t i = 0; i < n->nkids; i++) {
        node_free(n->kids[i]);
    }
    free(n->kids);
    free(n);
}

static int node_add(ynode* parent, ynode* child) {
    if (parent->nkids == parent->cap) {
        size_t cap = parent->cap ? parent->cap * 2 : 4;
        ynode** q = (ynode**)realloc(parent->kids, cap * sizeof(ynode*));
        if (q == NULL) {
            return -1;
        }
        parent->kids = q;
        parent->cap = cap;
    }
    parent->kids[parent->nkids++] = child;
    return 0;
}

static void docs_push(doc_list* d, ynode* root) {
    if (d->nroots == d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 8;
        ynode** q = (ynode**)realloc(d->roots, cap * sizeof(ynode*));
        if (q == NULL) {
            return;
        }
        d->roots = q;
        d->cap = cap;
    }
    d->roots[d->nroots++] = root;
}

static void docs_free(doc_list* d) {
    for (size_t i = 0; i < d->nroots; i++) {
        node_free(d->roots[i]);
    }
    free(d->roots);
    d->roots = NULL;
    d->nroots = d->cap = 0;
}

typedef struct {
    anchor_entry* e;
    size_t n;
    size_t cap;
} anchor_table;

static void anchors_clear(anchor_table* t) {
    for (size_t i = 0; i < t->n; i++) {
        free(t->e[i].name);
    }
    t->n = 0;
}

static void anchors_free(anchor_table* t) {
    anchors_clear(t);
    free(t->e);
    t->e = NULL;
    t->cap = 0;
}

/* Last binding wins (3GZX). */
static void anchors_set(anchor_table* t, const char* name, ynode* node) {
    for (size_t i = 0; i < t->n; i++) {
        if (strcmp(t->e[i].name, name) == 0) {
            t->e[i].node = node;
            return;
        }
    }
    if (t->n == t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 16;
        anchor_entry* q = (anchor_entry*)realloc(t->e, cap * sizeof(anchor_entry));
        if (q == NULL) {
            return;
        }
        t->e = q;
        t->cap = cap;
    }
    t->e[t->n].name = strdup(name);
    t->e[t->n].node = node;
    t->n++;
}

static ynode* anchors_get(anchor_table* t, const char* name) {
    for (size_t i = 0; i < t->n; i++) {
        if (strcmp(t->e[i].name, name) == 0) {
            return t->e[i].node;
        }
    }
    return NULL;
}

static char* dup_bytes(const unsigned char* p, size_t n) {
    char* s = (char*)malloc(n + 1);
    if (s == NULL) {
        return NULL;
    }
    if (n > 0) {
        memcpy(s, p, n);
    }
    s[n] = '\0';
    return s;
}

typedef struct {
    ynode** v;
    size_t n;
    size_t cap;
} node_stack;

static int stack_push(node_stack* s, ynode* n) {
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 16;
        ynode** q = (ynode**)realloc(s->v, cap * sizeof(ynode*));
        if (q == NULL) {
            return -1;
        }
        s->v = q;
        s->cap = cap;
    }
    s->v[s->n++] = n;
    return 0;
}

static void attach(node_stack* st, doc_list* docs, ynode* n) {
    if (st->n > 0) {
        node_add(st->v[st->n - 1], n);
    } else {
        docs_push(docs, n);
    }
}

/* ---- rendering ------------------------------------------------------- */

typedef struct {
    ynode** v;
    size_t n;
    size_t cap;
} ptr_set;

static int ptr_set_has(const ptr_set* s, ynode* n) {
    for (size_t i = 0; i < s->n; i++) {
        if (s->v[i] == n) {
            return 1;
        }
    }
    return 0;
}

static int ptr_set_push(ptr_set* s, ynode* n) {
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 64;
        ynode** q = (ynode**)realloc(s->v, cap * sizeof(ynode*));
        if (q == NULL) {
            return -1;
        }
        s->v = q;
        s->cap = cap;
    }
    s->v[s->n++] = n;
    return 0;
}

static void emit_node(FILE* f, ynode* n, ptr_set* active);

static void emit_alias(FILE* f, ynode* n, ptr_set* active) {
    ynode* t = n->target;
    for (int hops = 0; t != NULL && t->kind == 'A' && hops < 64; hops++) {
        t = t->target;
    }
    if (t == NULL) {
        cs_unresolved(f);
        return;
    }
    if (ptr_set_has(active, t)) {
        cs_cycle(f);
        return;
    }
    emit_node(f, t, active);
}

static void emit_node(FILE* f, ynode* n, ptr_set* active) {
    if (n == NULL) {
        cs_scalar(f, "", 0);
        return;
    }
    switch (n->kind) {
    case 'S':
        cs_scalar(f, n->text != NULL ? n->text : "", n->text_len);
        break;
    case 'Q':
        cs_seq_open(f);
        ptr_set_push(active, n);
        for (size_t i = 0; i < n->nkids; i++) {
            emit_node(f, n->kids[i], active);
        }
        active->n--;
        cs_seq_close(f);
        break;
    case 'M':
        cs_map_open(f);
        ptr_set_push(active, n);
        for (size_t i = 0; i < n->nkids; i++) {
            emit_node(f, n->kids[i], active);
        }
        active->n--;
        cs_map_close(f);
        break;
    case 'A':
        emit_alias(f, n, active);
        break;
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

/* Parses one input; returns 0 on success (docs filled), -1 on error. */
static int parse_input(const unsigned char* in, size_t len, doc_list* docs) {
    yaml_parser_t p;
    if (!yaml_parser_initialize(&p)) {
        return -1;
    }
    yaml_parser_set_input_string(&p, in, len);
    anchor_table anchors = {0};
    node_stack st = {0};
    size_t doc_roots0 = 0;
    int rc = 0;
    int done = 0;
    while (!done) {
        yaml_event_t ev;
        if (!yaml_parser_parse(&p, &ev)) {
            rc = -1;
            break;
        }
        switch (ev.type) {
        case YAML_STREAM_START_EVENT:
            break;
        case YAML_STREAM_END_EVENT:
            done = 1;
            break;
        case YAML_DOCUMENT_START_EVENT:
            anchors_clear(&anchors);
            doc_roots0 = docs->nroots;
            break;
        case YAML_DOCUMENT_END_EVENT:
            if (docs->nroots == doc_roots0 && st.n == 0) {
                /* an empty document: the empty scalar */
                ynode* empty = node_new('S');
                if (empty != NULL) {
                    empty->text = dup_bytes((const unsigned char*)"", 0);
                    docs_push(docs, empty);
                }
            }
            break;
        case YAML_SCALAR_EVENT: {
            ynode* n = node_new('S');
            if (n == NULL) {
                rc = -1;
                break;
            }
            n->text_len = ev.data.scalar.length;
            n->text = dup_bytes(ev.data.scalar.value, ev.data.scalar.length);
            if (ev.data.scalar.anchor != NULL) {
                anchors_set(&anchors, (const char*)ev.data.scalar.anchor, n);
            }
            attach(&st, docs, n);
            break;
        }
        case YAML_SEQUENCE_START_EVENT: {
            ynode* n = node_new('Q');
            if (n == NULL) {
                rc = -1;
                break;
            }
            if (ev.data.sequence_start.anchor != NULL) {
                anchors_set(&anchors, (const char*)ev.data.sequence_start.anchor, n);
            }
            attach(&st, docs, n);
            if (stack_push(&st, n) != 0) {
                rc = -1;
            }
            break;
        }
        case YAML_MAPPING_START_EVENT: {
            ynode* n = node_new('M');
            if (n == NULL) {
                rc = -1;
                break;
            }
            if (ev.data.mapping_start.anchor != NULL) {
                anchors_set(&anchors, (const char*)ev.data.mapping_start.anchor, n);
            }
            attach(&st, docs, n);
            if (stack_push(&st, n) != 0) {
                rc = -1;
            }
            break;
        }
        case YAML_SEQUENCE_END_EVENT:
        case YAML_MAPPING_END_EVENT:
            if (st.n > 0) {
                st.n--;
            }
            break;
        case YAML_ALIAS_EVENT: {
            ynode* n = node_new('A');
            if (n == NULL) {
                rc = -1;
                break;
            }
            if (ev.data.alias.anchor != NULL) {
                n->target = anchors_get(&anchors, (const char*)ev.data.alias.anchor);
            }
            attach(&st, docs, n);
            break;
        }
        default:
            break;
        }
        yaml_event_delete(&ev);
        if (rc != 0) {
            break;
        }
    }
    yaml_parser_delete(&p);
    free(st.v);
    anchors_free(&anchors);
    if (rc != 0) {
        docs_free(docs);
        return -1;
    }
    /* a stream with zero documents renders as the empty stream */
    if (st.n != 0) {
        /* unbalanced event stream: libyaml should have errored */
        docs_free(docs);
        return -1;
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <manifest> <outdir>\n", argv[0]);
        return 2;
    }
    FILE* mf = fopen(argv[1], "r");
    if (mf == NULL) {
        fprintf(stderr, "drv_libyaml: cannot open manifest %s\n", argv[1]);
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
            fprintf(stderr, "drv_libyaml: cannot read %s\n", path);
            return 2;
        }
        doc_list docs = {0};
        char out_path[8192];
        total++;
        if (parse_input(in, in_len, &docs) != 0) {
            make_path(out_path, sizeof(out_path), argv[2], key, ".reject");
            FILE* of = fopen(out_path, "wb");
            if (of != NULL) {
                fclose(of);
            }
            rejected++;
            free(in);
            continue;
        }
        make_path(out_path, sizeof(out_path), argv[2], key, ".canon");
        FILE* of = fopen(out_path, "wb");
        if (of == NULL) {
            fprintf(stderr, "drv_libyaml: cannot write %s\n", out_path);
            return 2;
        }
        for (size_t d = 0; d < docs.nroots; d++) {
            cs_doc_open(of);
            active.n = 0;
            emit_node(of, docs.roots[d], &active);
            cs_doc_close(of);
        }
        fclose(of);
        accepted++;
        docs_free(&docs);
        free(in);
    }
    fclose(mf);
    free(active.v);
    fprintf(stderr, "drv_libyaml: %ld inputs (%ld accept, %ld reject)\n", total, accepted, rejected);
    return 0;
}
