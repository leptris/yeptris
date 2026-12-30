/* fuzz_cbor.c — CBOR codec invariants fuzzer (TODO.cbor/06, the
 * item-19 discipline).
 *
 * Properties (trap = invariant violation):
 * - decode (lenient AND strict) only ever returns the status classes
 *   the decoder owns; anything else is a bug
 * - any input the lenient decode ACCEPTS must canonical-encode
 *   (CBOR-decoded docs never carry aliases or non-decimal tags)
 * - decode -> canonical encode -> decode -> canonical encode is
 *   byte-stable: the second encode equals the first (tree equality
 *   through canonical bytes — the 02 stability contract)
 * - the diagnostic face (#1998): diag(x) renders for every accepted
 *   item, parse(diag(x)) re-encodes to x's canonical form, and a
 *   canonical input round-trips through diag/parse byte-for-byte
 * - the sequence walker over the same buffer never crashes
 * Memory safety lives under ASAN/valgrind nightlies (leaks here).
 */

#include <stdint.h>
#include <stdlib.h>

#if defined(_MSC_VER)
#define __builtin_trap() __debugbreak()
#endif
#include <string.h>

#include <yeptris.h>
#include <yeptris/cbor.h>

static int seq_count_cb(void* ctx, YeptrisDocument item, size_t index) {
    (void)index;
    (*(size_t*)ctx)++;
    yeptris_document_free(item);
    return 0;
}

static int probe_one(const uint8_t* data, size_t size) {
    for (int mode = 0; mode < 2; mode++) {
        uint32_t opts = mode ? YEPTRIS_CBOR_STRICT : 0;
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_cbor_decode(data, size, opts, &st);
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
        uint8_t* enc = yeptris_cbor_encode(doc, YEPTRIS_CBOR_CANONICAL, &n1);
        yeptris_document_free(doc);
        if (enc == NULL) {
            __builtin_trap(); /* accepted CBOR must canonical-encode */
        }
        YeptrisStatus st2 = YEPTRIS_OK;
        YeptrisDocument doc2 = yeptris_cbor_decode(enc, n1, 0, &st2);
        if (doc2 == NULL) {
            free(enc);
            __builtin_trap(); /* encode(decode(x)) must re-decode */
        }
        size_t n2 = 0;
        uint8_t* enc2 = yeptris_cbor_encode(doc2, YEPTRIS_CBOR_CANONICAL, &n2);
        yeptris_document_free(doc2);
        if (enc2 == NULL || n1 != n2 || memcmp(enc, enc2, n1) != 0) {
            free(enc);
            free(enc2);
            __builtin_trap(); /* canonical byte instability */
        }
        /* the diagnostic face (#1998): an accepted item renders,
         * parse(diag(x)) re-encodes to x's canonical form, and a
         * canonical input round-trips byte-for-byte */
        size_t dlen = 0;
        YeptrisStatus dst = YEPTRIS_OK;
        char* dtxt = yeptris_cbor_diag(data, size, 0, &dlen, &dst);
        if (dtxt == NULL || dst != YEPTRIS_OK) {
            free(enc);
            free(enc2);
            __builtin_trap(); /* accepted CBOR must render diagnostically */
        }
        size_t plen = 0;
        char* pbytes = yeptris_cbor_diag_parse(dtxt, dlen, 0, &plen, &dst);
        free(dtxt);
        YeptrisStatus st3 = YEPTRIS_OK;
        YeptrisDocument doc3 = pbytes != NULL ? yeptris_cbor_decode(pbytes, plen, 0, &st3) : NULL;
        size_t n3 = 0;
        uint8_t* enc3 =
            doc3 != NULL ? yeptris_cbor_encode(doc3, YEPTRIS_CBOR_CANONICAL, &n3) : NULL;
        if (doc3 != NULL) {
            yeptris_document_free(doc3); /* doc3 borrows pbytes until freed */
        }
        free(pbytes);
        if (enc3 == NULL || n1 != n3 || memcmp(enc, enc3, n1) != 0) {
            free(enc);
            free(enc2);
            free(enc3);
            __builtin_trap(); /* parse(diag(x)) must re-encode to x canonically */
        }
        size_t cdlen = 0;
        char* ctxt = yeptris_cbor_diag(enc, n1, 0, &cdlen, &dst);
        size_t cplen = 0;
        char* cbytes = ctxt != NULL ? yeptris_cbor_diag_parse(ctxt, cdlen, 0, &cplen, &dst) : NULL;
        free(ctxt);
        if (cbytes == NULL || cplen != n1 || memcmp(cbytes, enc, n1) != 0) {
            free(enc);
            free(enc2);
            free(enc3);
            free(cbytes);
            __builtin_trap(); /* canonical input must round-trip byte-for-byte */
        }
        free(cbytes);
        free(enc3);
        free(enc);
        free(enc2);
    }
    size_t items = 0;
    YeptrisStatus sst = YEPTRIS_OK;
    (void)yeptris_cbor_decode_sequence(data, size, 0, seq_count_cb, &items, &sst);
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
    printf("fuzz_cbor: %ld inputs, no invariant violations\n", files);
    return 0;
}

#else

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    return probe_one(data, size);
}

#endif
