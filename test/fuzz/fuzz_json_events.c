/* fuzz_json_events.c — the JSON pull face's invariants (#1960; the
 * TODO.impl/19 discipline).
 *
 * Property, for ANY byte sequence:
 *  1. VERDICT PARITY (the route law) — yeptris_json_pull_status equals
 *     yeptris_parse_json's status exactly: the two faces accept and
 *     reject the same bytes with the same code;
 *  2. a rejected input yields NO events;
 *  3. an accepted input yields a balanced stream: STREAM_START /
 *     DOCUMENT_START once, every container opened and closed in order
 *     (the grammar's 255-container cap bounds the walk), scalar spans
 *     inside the input (borrowed) or outside it (the puller's decoded
 *     scratch), ending with DOCUMENT_END / STREAM_END and then NULL
 *     forever; the status stays OK;
 *  4. the batch cursor and the single-step cursor produce the SAME
 *     stream (types, styles, flags, marks, value bytes).
 * The nightly's ASan/UBSan build owns memory safety; inputs over 1 MiB
 * are skipped (the walkers are O(n); the cap bounds the corpus walk).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1 /* the standalone walker's dirent usage under strict c11 */
#endif

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris/dom.h>
#include <yeptris/events.h>
#include <yeptris/json.h>
#include <yeptris/json_events.h>

#define JEV_MAX (1u << 20)

static void trap_named(const char* site) {
    fprintf(stderr, "fuzz_json_events: TRAP %s\n", site);
    fflush(stderr);
#if defined(_MSC_VER)
    __debugbreak();
#else
    __builtin_trap();
#endif
}

/* The single-step walk: balance, framing, span provenance, the final
 * status. Returns the event count. */
static size_t walk_single(const uint8_t* data, size_t size) {
    YeptrisJsonPullParser p = yeptris_json_pull_new((const char*)data, size);
    if (p == NULL) {
        trap_named("pull_new-returned-NULL");
    }
    if (yeptris_json_pull_status(p, NULL, NULL) != YEPTRIS_OK) {
        if (yeptris_json_pull_next(p) != NULL) {
            trap_named("event-after-reject");
        }
        YeptrisEvent out[4];
        if (yeptris_json_pull_next_batch(p, out, 4) != 0) {
            trap_named("batch-after-reject");
        }
        yeptris_json_pull_free(p);
        return 0;
    }
    int depth = 0;
    int saw_doc_start = 0, saw_doc_end = 0, saw_stream_end = 0;
    size_t n = 0;
    const YeptrisEvent* e;
    while ((e = yeptris_json_pull_next(p)) != NULL) {
        if (++n > 50u * 1000u * 1000u) {
            trap_named("runaway-stream");
        }
        switch (e->type) {
        case YEPTRIS_EV_STREAM_START:
            break;
        case YEPTRIS_EV_DOCUMENT_START:
            if (saw_doc_start++ || saw_doc_end) {
                trap_named("document-framing");
            }
            break;
        case YEPTRIS_EV_DOCUMENT_END:
            if (!saw_doc_start || saw_doc_end++ || depth != 0) {
                trap_named("document-framing");
            }
            break;
        case YEPTRIS_EV_STREAM_END:
            if (!saw_doc_end || depth != 0) {
                trap_named("stream-framing");
            }
            saw_stream_end = 1;
            break;
        case YEPTRIS_EV_SEQUENCE_START:
        case YEPTRIS_EV_MAPPING_START:
            if (++depth > 255) {
                trap_named("depth-over-the-grammar-cap");
            }
            break;
        case YEPTRIS_EV_SEQUENCE_END:
        case YEPTRIS_EV_MAPPING_END:
            if (--depth < 0) {
                trap_named("unbalanced-close");
            }
            break;
        case YEPTRIS_EV_SCALAR: {
            if (e->value_len > 0 && e->value == NULL) {
                trap_named("null-value-with-length");
            }
            if (e->value != NULL) {
                const char* v = e->value;
                int inside = v >= (const char*)data && v < (const char*)data + size;
                if (e->style == YEPTRIS_STYLE_PLAIN && !inside) {
                    trap_named("plain-scalar-not-borrowed");
                }
                if (inside && (size_t)((const char*)data + size - v) < e->value_len) {
                    trap_named("borrowed-span-past-the-input");
                }
            }
            break;
        }
        default:
            trap_named("unexpected-event-type");
        }
        if (saw_stream_end) {
            break;
        }
    }
    if (yeptris_json_pull_status(p, NULL, NULL) != YEPTRIS_OK) {
        trap_named("status-changed-during-walk");
    }
    if (!saw_stream_end || yeptris_json_pull_next(p) != NULL) {
        trap_named("stream-did-not-close");
    }
    yeptris_json_pull_free(p);
    return n;
}

static int same_event(const YeptrisEvent* a, const YeptrisEvent* b) {
    return a->type == b->type && a->style == b->style && a->flow == b->flow &&
           a->explicit_marker == b->explicit_marker && a->implicit == b->implicit &&
           a->line == b->line && a->col == b->col && a->end_line == b->end_line &&
           a->end_col == b->end_col && a->value_len == b->value_len &&
           (a->value_len == 0 || memcmp(a->value, b->value, a->value_len) == 0) &&
           a->anchor_len == b->anchor_len && a->tag_len == b->tag_len;
}

/* The batch cursor must reproduce the single-step stream event for
 * event, whatever the chunk size. */
static void walk_batch(const uint8_t* data, size_t size, size_t want) {
    static const size_t chunks[] = {1, 3, 7, 64};
    for (size_t ci = 0; ci < sizeof(chunks) / sizeof(chunks[0]); ci++) {
        size_t chunk = chunks[ci];
        YeptrisJsonPullParser single = yeptris_json_pull_new((const char*)data, size);
        YeptrisJsonPullParser batch = yeptris_json_pull_new((const char*)data, size);
        if (single == NULL || batch == NULL) {
            trap_named("pull_new-returned-NULL");
        }
        YeptrisEvent* out = malloc(chunk * sizeof(*out));
        if (out == NULL) {
            trap_named("oom");
        }
        size_t n = 0;
        for (;;) {
            size_t got = yeptris_json_pull_next_batch(batch, out, chunk);
            for (size_t i = 0; i < got; i++) {
                const YeptrisEvent* s = yeptris_json_pull_next(single);
                if (s == NULL || !same_event(s, &out[i])) {
                    trap_named("batch-stream-differs");
                }
                n++;
            }
            if (got < chunk) {
                break;
            }
        }
        if (n != want || yeptris_json_pull_next(single) != NULL) {
            trap_named("batch-count-differs");
        }
        free(out);
        yeptris_json_pull_free(single);
        yeptris_json_pull_free(batch);
    }
}

static int probe_one(const uint8_t* data, size_t size) {
    if (size > JEV_MAX) {
        return 0;
    }
    YeptrisStatus pst = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_json((const char*)data, size, &pst);
    if (doc != NULL) {
        pst = YEPTRIS_OK;
    }
    YeptrisJsonPullParser p = yeptris_json_pull_new((const char*)data, size);
    if (p == NULL) {
        trap_named("pull_new-returned-NULL");
    }
    YeptrisStatus jst = yeptris_json_pull_status(p, NULL, NULL);
    yeptris_json_pull_free(p);
    if (jst != pst) {
        fprintf(stderr, "fuzz_json_events: VERDICT pull %d vs parse_json %d\n", (int)jst, (int)pst);
        trap_named("verdict-parity");
    }
    if (jst == YEPTRIS_OK) {
        size_t n = walk_single(data, size);
        walk_batch(data, size, n);
    } else {
        walk_single(data, size); /* the rejection arms */
    }
    yeptris_document_free(doc);
    return 0;
}

#ifdef YEP_FUZZ_STANDALONE
int main(int argc, char** argv) {
    long files = 0;
    static uint8_t buf[JEV_MAX];
    for (int a = 1; a < argc; a++) {
        DIR* d = opendir(argv[a]);
        if (d != NULL) {
            struct dirent* ent;
            while ((ent = readdir(d)) != NULL) {
                if (ent->d_name[0] == '.') {
                    continue;
                }
                char path[2048];
                snprintf(path, sizeof(path), "%s/%s", argv[a], ent->d_name);
                FILE* f = fopen(path, "rb");
                if (f == NULL) {
                    continue;
                }
                size_t n = fread(buf, 1, sizeof(buf), f);
                fclose(f);
                probe_one(buf, n);
                files++;
            }
            closedir(d);
        } else {
            FILE* f = fopen(argv[a], "rb");
            if (f == NULL) {
                fprintf(stderr, "fuzz_json_events: cannot read %s\n", argv[a]);
                return 2;
            }
            size_t n = fread(buf, 1, sizeof(buf), f);
            fclose(f);
            probe_one(buf, n);
            files++;
        }
    }
    printf("fuzz_json_events: %ld inputs, no invariant violations\n", files);
    return 0;
}
#else /* libFuzzer */

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    return probe_one(data, size);
}

#endif
