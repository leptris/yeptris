/* fuzz_msgpack.c — MessagePack codec invariants fuzzer (#1949, the
 * item-19 discipline).
 *
 * Properties (trap = invariant violation):
 * - decode (lenient AND strict) only ever returns the status classes
 *   the decoder owns; anything else is a bug
 * - any input the lenient decode ACCEPTS must canonical-encode
 *   (MessagePack-decoded docs never carry aliases or foreign tags)
 * - decode -> canonical encode -> STRICT decode -> canonical encode is
 *   byte-stable: the second encode equals the first (tree equality
 *   through canonical bytes — the encode stability contract), and the
 *   canonical bytes always satisfy the strict input profile
 * - the SAX consumed walk and the sequence walker over the same buffer
 *   never crash, and every consumed item advances at least one byte
 * Memory safety lives under ASAN/valgrind nightlies (leaks here).
 */

#include <stdint.h>
#include <stdlib.h>

#if defined(_MSC_VER)
#define __builtin_trap() __debugbreak()
#endif
#include <string.h>

#include <yeptris.h>
#include <yeptris/msgpack.h>

static int sax_text(void* ctx, const char* s, uint32_t n, uint8_t tag_id, int is_key,
                    const char* tag, uint32_t tag_len) {
    (void)ctx;
    (void)s;
    (void)n;
    (void)tag_id;
    (void)is_key;
    (void)tag;
    (void)tag_len;
    return 1;
}
static int sax_int(void* ctx, int negative, uint64_t mag, int is_key, const char* tag,
                   uint32_t tag_len) {
    (void)ctx;
    (void)negative;
    (void)mag;
    (void)is_key;
    (void)tag;
    (void)tag_len;
    return 1;
}
static int sax_float(void* ctx, double dv, int is_key, const char* tag, uint32_t tag_len) {
    (void)ctx;
    (void)dv;
    (void)is_key;
    (void)tag;
    (void)tag_len;
    return 1;
}
static int sax_str(void* ctx, const unsigned char* p, uint32_t n, int borrowed, int is_key,
                   const char* tag, uint32_t tag_len) {
    (void)ctx;
    (void)p;
    (void)n;
    (void)borrowed;
    (void)is_key;
    (void)tag;
    (void)tag_len;
    return 1;
}
static int sax_bytes(void* ctx, const unsigned char* p, uint32_t n, int borrowed, int is_key,
                     const char* tag, uint32_t tag_len) {
    (void)ctx;
    (void)p;
    (void)n;
    (void)borrowed;
    (void)is_key;
    (void)tag;
    (void)tag_len;
    return 1;
}
static int sax_open(void* ctx, int is_map, uint64_t cap, const char* tag, uint32_t tag_len) {
    (void)ctx;
    (void)is_map;
    (void)cap;
    (void)tag;
    (void)tag_len;
    return 1;
}
static int sax_close(void* ctx, int is_map) {
    (void)ctx;
    (void)is_map;
    return 1;
}

static int seq_count_cb(void* ctx, YeptrisDocument item, size_t index) {
    (void)index;
    (*(size_t*)ctx)++;
    yeptris_document_free(item);
    return 0;
}

static int probe_one(const uint8_t* data, size_t size) {
    for (int mode = 0; mode < 2; mode++) {
        uint32_t opts = mode ? YEPTRIS_MSGPACK_STRICT : 0;
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_msgpack_decode(data, size, opts, &st);
        if (doc == NULL) {
            if (st != YEPTRIS_ERROR_PARSE && st != YEPTRIS_ERROR_DEPTH &&
                st != YEPTRIS_ERROR_ENCODING && st != YEPTRIS_ERROR_MEMORY &&
                st != YEPTRIS_ERROR_ARG) {
                __builtin_trap(); /* a status the decoder does not own */
            }
            continue;
        }
        if (st != YEPTRIS_OK) {
            __builtin_trap(); /* document + non-OK status */
        }
        size_t n1 = 0;
        uint8_t* enc = yeptris_msgpack_encode(doc, YEPTRIS_MSGPACK_CANONICAL, &n1);
        yeptris_document_free(doc);
        if (enc == NULL) {
            __builtin_trap(); /* accepted MessagePack must canonical-encode */
        }
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_msgpack_decode(enc, n1, YEPTRIS_MSGPACK_STRICT, &st2);
        if (doc2 == NULL) {
            free(enc);
            __builtin_trap(); /* canonical bytes must satisfy the strict profile */
        }
        size_t n2 = 0;
        uint8_t* enc2 = yeptris_msgpack_encode(doc2, YEPTRIS_MSGPACK_CANONICAL, &n2);
        yeptris_document_free(doc2);
        if (enc2 == NULL || n1 != n2 || memcmp(enc, enc2, n1) != 0) {
            free(enc);
            free(enc2);
            __builtin_trap(); /* canonical byte instability */
        }
        free(enc);
        free(enc2);
    }
    /* the SAX consumed walk over the same buffer */
    yeptris_msgpack_sax sax = {NULL,    sax_text,  sax_int,  sax_float,
                               sax_str, sax_bytes, sax_open, sax_close};
    size_t i = 0;
    while (i < size) {
        size_t used = 0;
        YeptrisStatus sst = YEPTRIS_OK;
        if (yeptris_msgpack_decode_sax(data + i, size - i, 0, &sax, &used, &sst) != YEPTRIS_OK) {
            break;
        }
        if (used == 0 || used > size - i) {
            __builtin_trap(); /* the walk must advance inside the input */
        }
        i += used;
    }
    size_t items = 0;
    YeptrisStatus qst = YEPTRIS_OK;
    (void)yeptris_msgpack_decode_sequence(data, size, 0, seq_count_cb, &items, &qst);
    if (items > size && size > 0) {
        __builtin_trap(); /* every item consumes at least one byte */
    }
    return 0;
}

#ifdef YEP_FUZZ_STANDALONE

#include <dirent.h>
#include <stdio.h>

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
                static uint8_t buf[1 << 22];
                size_t n = fread(buf, 1, sizeof(buf), f);
                fclose(f);
                probe_one(buf, n);
                files++;
            }
            closedir(d);
        }
    }
    printf("fuzz_msgpack: %ld inputs, no invariant violations\n", files);
    return 0;
}

#else

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    return probe_one(data, size);
}

#endif
