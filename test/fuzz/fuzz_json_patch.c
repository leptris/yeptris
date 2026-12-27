/* fuzz_json_patch.c — the JSON Pointer (RFC 6901) + JSON Patch (RFC 6902)
 * / JSON Merge Patch (RFC 7396) face (issues #1944, #1946).
 *
 * Input shape: the JSON target document, a '\n', then the patch document
 * (the same bytes feed both the RFC 6902 and the RFC 7396 faces).
 * Properties:
 *   - no crash, whatever the bytes;
 *   - a failed patch leaves the document byte-identical (the atomicity
 *     law — the serialization before must equal the serialization after);
 *   - a successful patch leaves a JSON document that serializes, re-parses
 *     as strict JSON, and re-serializes byte-stably;
 *   - the pointer face answers on the patched document (OK/NOT_FOUND/ARG
 *     only), both through the tape route and the DOM route.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
#define __builtin_trap() __debugbreak()
#endif

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/query.h>
#include <yeptris/tape.h>

static int probe_one(const uint8_t* data, size_t size) {
    const uint8_t* nl = memchr(data, '\n', size);
    if (nl == NULL) {
        return 0; /* no patch half */
    }
    const char* target = (const char*)data;
    size_t tlen = (size_t)(nl - data);
    const char* patch = (const char*)nl + 1;
    size_t plen = size - tlen - 1;

    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = yeptris_parse_json(target, tlen, &st);
    if (doc == NULL) {
        return 0;
    }
    size_t blen = 0;
    char* before = yeptris_serialize_json(doc, &blen);
    if (before == NULL) {
        yeptris_document_free(doc);
        return 0;
    }

    YeptrisStatus pst = YEPTRIS_OK;
    YeptrisStatus rc = yeptris_json_patch(doc, patch, plen, &pst);
    if (rc == YEPTRIS_OK) {
        size_t alen = 0;
        char* after = yeptris_serialize_json(doc, &alen);
        if (after == NULL) {
            __builtin_trap(); /* a patched document must still serialize */
        }
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument d2 = yeptris_parse_json(after, alen, &st2);
        if (d2 == NULL) {
            fprintf(stderr, "[fuzz_json_patch] patched output is not JSON:\n%.*s\n", (int)alen,
                    after);
            fflush(stderr);
            __builtin_trap();
        }
        size_t rlen = 0;
        char* res = yeptris_serialize_json(d2, &rlen);
        if (res != NULL && (rlen != alen || (alen > 0 && memcmp(res, after, alen) != 0))) {
            __builtin_trap(); /* the JSON image must be a fixed point */
        }
        free(res);
        yeptris_document_free(d2);

        /* the pointer route over the patched document, both legs */
        YeptrisPointerView v;
        YeptrisStatus ps = yeptris_document_at_pointer(doc, "", 0, &v);
        if (ps != YEPTRIS_OK && ps != YEPTRIS_ERROR_NOT_FOUND) {
            __builtin_trap();
        }
        yeptris_pointer_view_free(&v);
        ps = yeptris_document_at_pointer(doc, "/", 1, &v);
        if (ps != YEPTRIS_OK && ps != YEPTRIS_ERROR_NOT_FOUND && ps != YEPTRIS_ERROR_ARG) {
            __builtin_trap();
        }
        yeptris_pointer_view_free(&v);
        free(after);
    } else if (rc == YEPTRIS_ERROR_PATCH || rc == YEPTRIS_ERROR_PARSE) {
        size_t alen = 0;
        char* after = yeptris_serialize_json(doc, &alen);
        if (after == NULL || alen != blen || (blen > 0 && memcmp(after, before, blen) != 0)) {
            fprintf(stderr, "[fuzz_json_patch] a failed patch changed the document\n");
            fflush(stderr);
            __builtin_trap(); /* the atomicity law */
        }
        free(after);
    }
    free(before);

    /* the merge-patch face over the same bytes: any outcome is valid as
     * long as the document stays freeable and serializable */
    YeptrisStatus mst = YEPTRIS_OK;
    YeptrisDocument m = yeptris_parse_json(target, tlen, &mst);
    if (m != NULL) {
        YeptrisStatus mrc = yeptris_json_merge_patch(m, patch, plen, &mst);
        if (mrc == YEPTRIS_OK) {
            size_t l = 0;
            char* s = yeptris_serialize_json(m, &l);
            if (s == NULL) {
                __builtin_trap();
            }
            free(s);
        }
        yeptris_document_free(m);
    }
    yeptris_document_free(doc);
    return 0;
}

#ifdef YEP_FUZZ_STANDALONE

#include <dirent.h>

int main(int argc, char** argv) {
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
                probe_one(buf, n);
                files++;
            }
            closedir(d);
        } else {
            FILE* f = fopen(argv[a], "rb");
            if (f == NULL) {
                continue;
            }
            static uint8_t buf[1 << 20];
            size_t n = fread(buf, 1, sizeof(buf), f);
            fclose(f);
            probe_one(buf, n);
            files++;
        }
    }
    printf("fuzz_json_patch: %ld inputs, no crashes\n", files);
    return 0;
}

#else

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    return probe_one(data, size);
}

#endif
