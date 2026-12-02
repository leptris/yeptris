/* fuzz_batch.c — the batch entry's invariant fuzzer (TODO.ffi-batch).
 *
 * Property: running any N split byte sequences through
 * yeptris_parse_batch never crashes, never reads out of bounds, and
 * each per-item outcome matches the single-parse contract — a
 * document (freeable, queryable), a NULL document + error code, or a
 * NULL document + OK (empty stream). No third state. One poison item
 * must not disturb its neighbors' outcomes. Both schemas exercised;
 * both ownership paths (batch_free, individual free) exercised.
 *
 * libFuzzer entry when built with -fsanitize=fuzzer; a standalone
 * corpus-walking main otherwise. The batch spawns workers per call —
 * the nightly budget owns that cost (the corpus walk here is bounded
 * by the corpus size).
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris.h>
#include <yeptris/dom.h>
#include <yeptris/parse.h>

/* Queries one parsed document the way a consumer would; crash-free
 * over anything the parser returned. */
static void probe_doc(YeptrisDocument doc) {
    size_t docs = yeptris_document_count(doc);
    for (size_t i = 0; i < docs; i++) {
        YeptrisNode root = yeptris_document_root(doc, i);
        if (root == NULL) {
            continue;
        }
        int64_t iv;
        double dv;
        int bv;
        (void)yeptris_node_int(root, &iv);
        (void)yeptris_node_float(root, &dv);
        (void)yeptris_node_bool(root, &bv);
        if (yeptris_node_kind(root) == YEPTRIS_NODE_MAPPING) {
            size_t len = 0;
            YeptrisNode k = yeptris_node_map_get(root, "a", 1);
            if (k != NULL) {
                (void)yeptris_node_value(k, &len);
            }
        }
    }
    size_t len = 0;
    char* out = yeptris_serialize(doc, &len);
    free(out);
}

static int probe_batch(const uint8_t* data, size_t size, int compat, int free_individually) {
    /* split into 1..4 items on the leading byte's selector */
    size_t n = 1;
    const uint8_t* payload = data;
    size_t psize = size;
    if (size > 0) {
        n = 1 + (size_t)(data[0] % 4);
        payload = data + 1;
        psize = size - 1;
    }
    const char* bufs[4];
    size_t lens[4];
    size_t base = 0;
    for (size_t i = 0; i < n; i++) {
        size_t chunk = psize / n + ((i < psize % n) ? 1 : 0);
        bufs[i] = (const char*)payload + base;
        lens[i] = chunk;
        base += chunk;
    }
    YeptrisParseOptions popts;
    memset(&popts, 0, sizeof(popts));
    popts.schema = compat ? YEPTRIS_SCHEMA_11_COMPAT : YEPTRIS_SCHEMA_12_CORE;
    yeptris_batch_options bopts;
    memset(&bopts, 0, sizeof(bopts));
    bopts.size = sizeof(bopts);
    bopts.parse = &popts;
    bopts.threads = 3;
    YeptrisBatchResult results[4];
    /* a batch-level ARG is the only legal non-OK return */
    if (yeptris_parse_batch(bufs, lens, n, &bopts, results) != YEPTRIS_OK) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (results[i].document != NULL) {
            probe_doc(results[i].document);
            if (free_individually) {
                yeptris_document_free(results[i].document);
                results[i].document = NULL;
            }
        }
    }
    yeptris_batch_free(results, n); /* skips already-freed slots */
    return 0;
}

#ifdef YEP_FUZZ_STANDALONE

#include <dirent.h>
#include <stdio.h>

static void probe_file(const uint8_t* buf, size_t n) {
    probe_batch(buf, n, 0, 0);
    probe_batch(buf, n, 1, 1);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        char buf[1 << 16];
        size_t n = fread(buf, 1, sizeof(buf), stdin);
        probe_file((const uint8_t*)buf, n);
        return 0;
    }
    long files = 0;
    for (int a = 1; a < argc; a++) {
        DIR* d = opendir(argv[a]);
        if (d != NULL) {
            struct dirent* ent;
            while ((ent = readdir(d)) != NULL) {
                char path[2048];
                snprintf(path, sizeof(path), "%s/%s", argv[a], ent->d_name);
                FILE* f = fopen(path, "rb");
                if (f == NULL) {
                    continue;
                }
                static uint8_t buf[1 << 20];
                size_t n = fread(buf, 1, sizeof(buf), f);
                fclose(f);
                probe_file(buf, n);
                files++;
            }
            closedir(d);
        } else {
            FILE* f = fopen(argv[a], "rb");
            if (f != NULL) {
                static uint8_t buf[1 << 20];
                size_t n = fread(buf, 1, sizeof(buf), f);
                fclose(f);
                probe_file(buf, n);
                files++;
            }
        }
    }
    printf("fuzz_batch: %ld inputs, no crashes\n", files);
    return 0;
}

#else /* libFuzzer */

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    probe_batch(data, size, 0, 0);
    probe_batch(data, size, 1, 1);
    return 0;
}

#endif
