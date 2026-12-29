/* canon.h — the consensus-matrix canonical value serialization.
 *
 * Every implementation's driver renders the parsed document(s) through
 * this one grammar so the matrix's per-input compare is byte-exact:
 *
 *   stream  := ('D' '\n' value 'DE' '\n')*        (one block per doc)
 *   value   := 'S' <len> '\n' <len bytes> '\n'    (scalar text)
 *            | 'Q' '\n' value* 'QE' '\n'          (sequence)
 *            | 'M' '\n' value* 'ME' '\n'          (mapping k,v pairs)
 *            | 'C' '\n'                           (alias to an active
 *                                                   ancestor: a cycle)
 *            | 'U' '\n'                           (alias with no target)
 *
 * The model is the YAML representation graph's semantic content: scalar
 * text verbatim, collection shape and order, aliases resolved to their
 * target (a cycle is the C marker). Scalar styling, tags, anchors and
 * schema typing are deliberately outside the grammar — the matrix is a
 * semantics consensus, not a spelling consensus.
 */
#ifndef CONSENSUS_CANON_H
#define CONSENSUS_CANON_H

#include <stdio.h>
#include <stddef.h>

static void cs_scalar(FILE* f, const char* p, size_t n) {
    fprintf(f, "S%zu\n", n);
    if (n > 0) {
        fwrite(p, 1, n, f);
    }
    fputc('\n', f);
}

static void cs_seq_open(FILE* f) {
    fputs("Q\n", f);
}

static void cs_seq_close(FILE* f) {
    fputs("QE\n", f);
}

static void cs_map_open(FILE* f) {
    fputs("M\n", f);
}

static void cs_map_close(FILE* f) {
    fputs("ME\n", f);
}

static void cs_cycle(FILE* f) {
    fputs("C\n", f);
}

static void cs_unresolved(FILE* f) {
    fputs("U\n", f);
}

static void cs_doc_open(FILE* f) {
    fputs("D\n", f);
}

static void cs_doc_close(FILE* f) {
    fputs("DE\n", f);
}

/* A small growable byte buffer for drivers that build the canonical
 * text in memory (the language drivers' equivalents are strings). */
typedef struct cs_buf {
    char* p;
    size_t n;
    size_t cap;
} cs_buf;

static int cs_buf_reserve(cs_buf* b, size_t extra) {
    if (b->n + extra <= b->cap) {
        return 0;
    }
    size_t cap = b->cap ? b->cap * 2 : 4096;
    while (cap < b->n + extra) {
        cap *= 2;
    }
    char* q = (char*)realloc(b->p, cap);
    if (q == NULL) {
        return -1;
    }
    b->p = q;
    b->cap = cap;
    return 0;
}

static int cs_buf_write(cs_buf* b, FILE* f) {
    if (b->n > 0 && fwrite(b->p, 1, b->n, f) != b->n) {
        return -1;
    }
    return 0;
}

#endif /* CONSENSUS_CANON_H */
