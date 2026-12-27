/* json_events_suite.c — the JSON pull face over the JSONTestSuite
 * corpus (#1960): a PERMANENT differential gate, the tape_diff
 * discipline.
 *
 * For every test_parsing document:
 *  1. VERDICT PARITY — yeptris_json_pull_new's status equals
 *     yeptris_parse_json's status exactly (the route law: same
 *     accept/reject, same code); a rejection yields zero events;
 *  2. EVENT -> DOM — where both accept, the pull's events (drained
 *     through the batch cursor) rebuild a tree equal to parse_json's
 *     DOM: kinds, scalar styles, value bytes (escaped strings decoded
 *     the same way), child order, duplicate keys in place;
 *  3. MARKS — every event's line/col/end_line/end_col addresses the
 *     bytes it names in the input (plain scalars spell their value,
 *     quoted scalars sit inside their quotes, containers span their
 *     indicator, the document frames sit at the first value byte and
 *     at the end of input).
 */

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris/dom.h>
#include <yeptris/events.h>
#include <yeptris/json.h>
#include <yeptris/json_events.h>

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
    char* buf = (char*)malloc((size_t)n + 1);
    if (buf == NULL || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return buf;
}

/* ---- the event-built tree ------------------------------------------- */

typedef struct node {
    int kind; /* 0 scalar, 1 seq, 2 map (YeptrisNodeKind order) */
    int style;
    char* value;
    size_t vlen;
    struct node** kids;
    size_t n, cap;
} node;

static node* node_new(int kind, int style, const char* v, size_t n) {
    node* k = calloc(1, sizeof(*k));
    if (k == NULL) {
        return NULL;
    }
    k->kind = kind;
    k->style = style;
    if (v != NULL && n > 0) {
        k->value = malloc(n);
        if (k->value == NULL) {
            free(k);
            return NULL;
        }
        memcpy(k->value, v, n);
        k->vlen = n;
    }
    return k;
}

static int node_add(node* parent, node* kid) {
    if (parent->n == parent->cap) {
        size_t cap = parent->cap ? parent->cap * 2 : 8;
        node** nk = realloc(parent->kids, cap * sizeof(*nk));
        if (nk == NULL) {
            return -1;
        }
        parent->kids = nk;
        parent->cap = cap;
    }
    parent->kids[parent->n++] = kid;
    return 0;
}

static void node_free(node* k) {
    if (k == NULL) {
        return;
    }
    for (size_t i = 0; i < k->n; i++) {
        node_free(k->kids[i]);
    }
    free(k->kids);
    free(k->value);
    free(k);
}

/* Builds the tree from the pull's events (batch-drained): every scalar
 * and container appends to the innermost open container — a mapping's
 * children alternate key, value by parity, exactly the event order.
 * Returns the root or NULL on a structural error / OOM. */
static node* build_tree(YeptrisJsonPullParser pull, const char* name, size_t* events) {
    node* stack[512];
    int top = 0;
    node* root = NULL;
    YeptrisEvent evs[32];
    *events = 0;
    for (;;) {
        size_t n = yeptris_json_pull_next_batch(pull, evs, 32);
        for (size_t i = 0; i < n; i++) {
            const YeptrisEvent* e = &evs[i];
            (*events)++;
            if (e->type == YEPTRIS_EV_DOCUMENT_END || e->type == YEPTRIS_EV_STREAM_END) {
                continue;
            }
            if (e->type == YEPTRIS_EV_STREAM_START || e->type == YEPTRIS_EV_DOCUMENT_START) {
                continue;
            }
            if (e->type == YEPTRIS_EV_MAPPING_END || e->type == YEPTRIS_EV_SEQUENCE_END) {
                if (top == 0) {
                    fprintf(stderr, "JSON-EVENTS %s: unbalanced close\n", name);
                    node_free(root);
                    return NULL;
                }
                top--;
                continue;
            }
            node* k;
            if (e->type == YEPTRIS_EV_MAPPING_START || e->type == YEPTRIS_EV_SEQUENCE_START) {
                if (top >= 512) {
                    fprintf(stderr, "JSON-EVENTS %s: stack over the driver's bound\n", name);
                    node_free(root);
                    return NULL;
                }
                k = node_new(e->type == YEPTRIS_EV_MAPPING_START ? YEPTRIS_NODE_MAPPING
                                                                 : YEPTRIS_NODE_SEQUENCE,
                             0, NULL, 0);
            } else if (e->type == YEPTRIS_EV_SCALAR) {
                k = node_new(YEPTRIS_NODE_SCALAR, e->style, e->value, e->value_len);
            } else {
                fprintf(stderr, "JSON-EVENTS %s: unexpected event type %d\n", name, (int)e->type);
                node_free(root);
                return NULL;
            }
            if (k == NULL) {
                node_free(root);
                return NULL;
            }
            if (top > 0) {
                node* parent = stack[top - 1];
                /* a mapping's key slot must hold a scalar (the YAML model) */
                if (parent->kind == YEPTRIS_NODE_MAPPING && (parent->n % 2) == 0 &&
                    k->kind != YEPTRIS_NODE_SCALAR) {
                    fprintf(stderr, "JSON-EVENTS %s: a non-scalar mapping key\n", name);
                    node_free(root);
                    node_free(k);
                    return NULL;
                }
                if (node_add(parent, k) != 0) {
                    node_free(root);
                    node_free(k);
                    return NULL;
                }
            } else if (root == NULL) {
                root = k;
            } else {
                fprintf(stderr, "JSON-EVENTS %s: two roots\n", name);
                node_free(root);
                node_free(k);
                return NULL;
            }
            if (k->kind != YEPTRIS_NODE_SCALAR) {
                stack[top++] = k;
            }
        }
        if (n < 32) {
            break;
        }
    }
    if (top != 0) {
        fprintf(stderr, "JSON-EVENTS %s: %d frames left open\n", name, top);
        node_free(root);
        return NULL;
    }
    return root;
}

/* ---- the comparison -------------------------------------------------- */

static int cmp_tree(const node* a, YeptrisNode b, const char* name) {
    if (a->kind != (int)yeptris_node_kind(b)) {
        fprintf(stderr, "JSON-EVENTS %s: kind %d vs DOM %d\n", name, a->kind,
                (int)yeptris_node_kind(b));
        return -1;
    }
    if (a->kind == YEPTRIS_NODE_SCALAR) {
        size_t blen = 0;
        const char* bv = yeptris_node_value(b, &blen);
        if (a->style != (int)yeptris_node_style(b)) {
            fprintf(stderr, "JSON-EVENTS %s: style %d vs DOM %d\n", name, a->style,
                    (int)yeptris_node_style(b));
            return -1;
        }
        if (a->vlen != blen || (blen > 0 && memcmp(a->value, bv, blen) != 0)) {
            fprintf(stderr, "JSON-EVENTS %s: value differs (%zu vs %zu bytes)\n", name, a->vlen,
                    blen);
            return -1;
        }
        return 0;
    }
    size_t bn = yeptris_node_children(b, NULL, 0);
    if (a->n != bn) {
        fprintf(stderr, "JSON-EVENTS %s: children %zu vs DOM %zu\n", name, a->n, bn);
        return -1;
    }
    if (bn == 0) {
        return 0;
    }
    YeptrisNode* kids = malloc(bn * sizeof(*kids));
    if (kids == NULL) {
        return -1;
    }
    yeptris_node_children(b, kids, bn);
    int rc = 0;
    for (size_t i = 0; i < bn && rc == 0; i++) {
        rc = cmp_tree(a->kids[i], kids[i], name);
    }
    free(kids);
    return rc;
}

/* ---- the mark check -------------------------------------------------- */

/* line starts under the JSON break rule (\n, \r\n, lone \r) */
static size_t offset_of(const char* buf, size_t len, uint32_t line, uint32_t col) {
    size_t off = 0;
    uint32_t l = 1;
    while (l < line && off < len) {
        if (buf[off] == '\r') {
            off++;
            if (off < len && buf[off] == '\n') {
                off++;
            }
            l++;
        } else if (buf[off] == '\n') {
            off++;
            l++;
        } else {
            off++;
        }
    }
    return off + (col - 1);
}

static int check_marks(const YeptrisEvent* e, const char* buf, size_t len, size_t first_value,
                       const char* name) {
    size_t at = offset_of(buf, len, e->line, e->col);
    size_t end = offset_of(buf, len, e->end_line, e->end_col);
    if (at > len || end > len || end < at) {
        fprintf(stderr, "JSON-EVENTS %s: event %d marks out of range (%u:%u-%u:%u)\n", name,
                (int)e->type, e->line, e->col, e->end_line, e->end_col);
        return -1;
    }
    switch (e->type) {
    case YEPTRIS_EV_STREAM_START:
        return (at == 0 && end == 0) ? 0 : -1;
    case YEPTRIS_EV_DOCUMENT_START:
        return (at == first_value && end == first_value) ? 0 : -1;
    case YEPTRIS_EV_DOCUMENT_END:
    case YEPTRIS_EV_STREAM_END:
        return (at == len && end == len) ? 0 : -1;
    case YEPTRIS_EV_MAPPING_START:
    case YEPTRIS_EV_SEQUENCE_START:
        return (buf[at] == (e->type == YEPTRIS_EV_MAPPING_START ? '{' : '[') && end == at + 1 &&
                e->flow == 1)
                   ? 0
                   : -1;
    case YEPTRIS_EV_MAPPING_END:
    case YEPTRIS_EV_SEQUENCE_END:
        return (buf[at] == (e->type == YEPTRIS_EV_MAPPING_END ? '}' : ']') && end == at + 1 &&
                e->flow == 0)
                   ? 0
                   : -1;
    default: /* scalar */
        if (e->style == YEPTRIS_STYLE_PLAIN) {
            return (e->value_len == end - at &&
                    (e->value_len == 0 || memcmp(buf + at, e->value, e->value_len) == 0))
                       ? 0
                       : -1;
        }
        return (buf[at] == '"' && end >= at + 2 && buf[end - 1] == '"') ? 0 : -1;
    }
}

/* ---- the driver ------------------------------------------------------ */

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: json_events_suite <test_parsing-dir>\n");
        return 2;
    }
    DIR* d = opendir(argv[1]);
    if (d == NULL) {
        fprintf(stderr, "json_events_suite: no cases at %s (run scripts/fetch-corpora.sh)\n",
                argv[1]);
        return 2;
    }
    int cases = 0, bad = 0, accepted = 0, rejected = 0;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        size_t n = strlen(ent->d_name);
        if (n < 6 || strcmp(ent->d_name + n - 5, ".json") != 0) {
            continue;
        }
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", argv[1], ent->d_name);
        size_t len = 0;
        char* buf = slurp(path, &len);
        if (buf == NULL) {
            fprintf(stderr, "JSON-EVENTS %s: unreadable\n", ent->d_name);
            bad++;
            continue;
        }
        cases++;
        YeptrisStatus pst = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_parse_json(buf, len, &pst);
        if (doc != NULL) {
            pst = YEPTRIS_OK;
        }
        YeptrisJsonPullParser pull = yeptris_json_pull_new(buf, len);
        if (pull == NULL) {
            fprintf(stderr, "JSON-EVENTS %s: pull_new returned NULL\n", ent->d_name);
            bad++;
            free(buf);
            yeptris_document_free(doc);
            continue;
        }
        YeptrisStatus jst = yeptris_json_pull_status(pull, NULL, NULL);
        if (jst != pst) {
            fprintf(stderr, "JSON-EVENTS %s: verdict pull %d vs parse_json %d\n", ent->d_name,
                    (int)jst, (int)pst);
            bad++;
        } else if (jst != YEPTRIS_OK) {
            rejected++;
            /* a rejection yields no events */
            YeptrisEvent out[4];
            size_t got = yeptris_json_pull_next_batch(pull, out, 4);
            if (got != 0 || yeptris_json_pull_next(pull) != NULL) {
                fprintf(stderr, "JSON-EVENTS %s: events after a rejection\n", ent->d_name);
                bad++;
            }
            if (pst == YEPTRIS_ERROR_PARSE || pst == YEPTRIS_ERROR_ENCODING) {
                uint32_t line = 0, col = 0;
                yeptris_json_pull_status(pull, &line, &col);
                if (line == 0 || col == 0) {
                    fprintf(stderr, "JSON-EVENTS %s: rejection carries no position\n", ent->d_name);
                    bad++;
                }
            }
        } else {
            accepted++;
            size_t events = 0;
            node* tree = build_tree(pull, ent->d_name, &events);
            if (tree == NULL) {
                bad++;
            } else {
                YeptrisNode root = yeptris_document_root(doc, 0);
                if (root == NULL || cmp_tree(tree, root, ent->d_name) != 0) {
                    fprintf(stderr, "JSON-EVENTS %s: the event tree differs from the DOM\n",
                            ent->d_name);
                    bad++;
                }
                node_free(tree);
            }
            if (yeptris_json_pull_status(pull, NULL, NULL) != YEPTRIS_OK) {
                fprintf(stderr, "JSON-EVENTS %s: status changed during the walk\n", ent->d_name);
                bad++;
            }
            /* the marks, over a second puller (single-step path) */
            YeptrisJsonPullParser marks = yeptris_json_pull_new(buf, len);
            size_t first_value = 0;
            while (first_value < len && (buf[first_value] == ' ' || buf[first_value] == '\t' ||
                                         buf[first_value] == '\n' || buf[first_value] == '\r')) {
                first_value++;
            }
            const YeptrisEvent* e;
            while ((e = yeptris_json_pull_next(marks)) != NULL) {
                if (check_marks(e, buf, len, first_value, ent->d_name) != 0) {
                    fprintf(stderr,
                            "JSON-EVENTS %s: mark mismatch on event %d (%u:%u-%u:%u, %zu value "
                            "bytes)\n",
                            ent->d_name, (int)e->type, e->line, e->col, e->end_line, e->end_col,
                            e->value_len);
                    bad++;
                    break;
                }
            }
            yeptris_json_pull_free(marks);
        }
        yeptris_json_pull_free(pull);
        yeptris_document_free(doc);
        free(buf);
    }
    closedir(d);
    printf("json events suite: %d cases (%d accepted, %d rejected), %d bad\n", cases, accepted,
           rejected, bad);
    return bad == 0 ? 0 : 1;
}
