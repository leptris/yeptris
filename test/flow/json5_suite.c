/* json5_suite.c — the JSON5 1.0 parse face over the official json5-tests
 * vectors (#2000). A permanent differential gate over the pinned
 * json5/json5-tests snapshot (scripts/fetch-corpora.sh):
 *
 * - `.json` and `.json5` vectors are VALID: yeptris_json5_parse must
 *   accept them, yeptris_serialize_json must emit strict JSON, and
 *   yeptris_parse_json must accept those bytes;
 * - a `.json` vector that strict JSON accepts is the plain-JSON
 *   DIFFERENTIAL: the JSON5 parse emits the same bytes as
 *   yeptris_parse_json (default and compact). (One fixture,
 *   comments/irregular-block-comment.json, carries a block comment and
 *   is not strict JSON despite its extension — the accept and
 *   emit-valid-JSON checks still apply.)
 * - `.txt` and `.js` vectors (invalid ES5 or invalid JSON5) are INVALID:
 *   yeptris_json5_parse must reject them with YEPTRIS_ERROR_PARSE, a
 *   non-empty message and 1-based line:col.
 *
 * The file list is fixed: the snapshot is pinned, so the paths are
 * checked in here (no directory-walk dependency — the suite builds and
 * runs on every platform). Exits nonzero on any failure, and 77 (a ctest
 * skip) when the corpus has not been fetched. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/json5.h>

static const char* const k_vectors[] = {
    "arrays/empty-array.json",
    "arrays/leading-comma-array.js",
    "arrays/lone-trailing-comma-array.js",
    "arrays/no-comma-array.txt",
    "arrays/regular-array.json",
    "arrays/trailing-comma-array.json5",
    "comments/block-comment-following-array-element.json5",
    "comments/block-comment-following-top-level-value.json5",
    "comments/block-comment-in-string.json",
    "comments/block-comment-preceding-top-level-value.json5",
    "comments/block-comment-with-asterisks.json5",
    "comments/inline-comment-following-array-element.json5",
    "comments/inline-comment-following-top-level-value.json5",
    "comments/inline-comment-in-string.json",
    "comments/inline-comment-preceding-top-level-value.json5",
    "comments/irregular-block-comment.json",
    "comments/top-level-block-comment.txt",
    "comments/top-level-inline-comment.txt",
    "comments/unterminated-block-comment.txt",
    "misc/empty.txt",
    "misc/npm-package.json",
    "misc/npm-package.json5",
    "misc/readme-example.json5",
    "misc/valid-whitespace.json5",
    "new-lines/comment-cr.json5",
    "new-lines/comment-crlf.json5",
    "new-lines/comment-lf.json5",
    "new-lines/escaped-cr.json5",
    "new-lines/escaped-crlf.json5",
    "new-lines/escaped-lf.json5",
    "numbers/float-leading-decimal-point.json5",
    "numbers/float-leading-zero.json",
    "numbers/float-trailing-decimal-point-with-integer-exponent.json5",
    "numbers/float-trailing-decimal-point.json5",
    "numbers/float-with-integer-exponent.json",
    "numbers/float.json",
    "numbers/hexadecimal-empty.txt",
    "numbers/hexadecimal-lowercase-letter.json5",
    "numbers/hexadecimal-uppercase-x.json5",
    "numbers/hexadecimal-with-integer-exponent.json5",
    "numbers/hexadecimal.json5",
    "numbers/infinity.json5",
    "numbers/integer-with-float-exponent.txt",
    "numbers/integer-with-hexadecimal-exponent.txt",
    "numbers/integer-with-integer-exponent.json",
    "numbers/integer-with-negative-float-exponent.txt",
    "numbers/integer-with-negative-hexadecimal-exponent.txt",
    "numbers/integer-with-negative-integer-exponent.json",
    "numbers/integer-with-negative-zero-integer-exponent.json",
    "numbers/integer-with-positive-float-exponent.txt",
    "numbers/integer-with-positive-hexadecimal-exponent.txt",
    "numbers/integer-with-positive-integer-exponent.json",
    "numbers/integer-with-positive-zero-integer-exponent.json",
    "numbers/integer-with-zero-integer-exponent.json",
    "numbers/integer.json",
    "numbers/lone-decimal-point.txt",
    "numbers/nan.json5",
    "numbers/negative-float-leading-decimal-point.json5",
    "numbers/negative-float-leading-zero.json",
    "numbers/negative-float-trailing-decimal-point.json5",
    "numbers/negative-float.json",
    "numbers/negative-hexadecimal.json5",
    "numbers/negative-infinity.json5",
    "numbers/negative-integer.json",
    "numbers/negative-noctal.js",
    "numbers/negative-octal.txt",
    "numbers/negative-zero-float-leading-decimal-point.json5",
    "numbers/negative-zero-float-trailing-decimal-point.json5",
    "numbers/negative-zero-float.json",
    "numbers/negative-zero-hexadecimal.json5",
    "numbers/negative-zero-integer.json",
    "numbers/negative-zero-octal.txt",
    "numbers/noctal-with-leading-octal-digit.js",
    "numbers/noctal.js",
    "numbers/octal.txt",
    "numbers/positive-float-leading-decimal-point.json5",
    "numbers/positive-float-leading-zero.json5",
    "numbers/positive-float-trailing-decimal-point.json5",
    "numbers/positive-float.json5",
    "numbers/positive-hexadecimal.json5",
    "numbers/positive-infinity.json5",
    "numbers/positive-integer.json5",
    "numbers/positive-noctal.js",
    "numbers/positive-octal.txt",
    "numbers/positive-zero-float-leading-decimal-point.json5",
    "numbers/positive-zero-float-trailing-decimal-point.json5",
    "numbers/positive-zero-float.json5",
    "numbers/positive-zero-hexadecimal.json5",
    "numbers/positive-zero-integer.json5",
    "numbers/positive-zero-octal.txt",
    "numbers/zero-float-leading-decimal-point.json5",
    "numbers/zero-float-trailing-decimal-point.json5",
    "numbers/zero-float.json",
    "numbers/zero-hexadecimal.json5",
    "numbers/zero-integer-with-integer-exponent.json",
    "numbers/zero-integer.json",
    "numbers/zero-octal.txt",
    "objects/duplicate-keys.json",
    "objects/empty-object.json",
    "objects/illegal-unquoted-key-number.txt",
    "objects/illegal-unquoted-key-symbol.txt",
    "objects/leading-comma-object.txt",
    "objects/lone-trailing-comma-object.txt",
    "objects/no-comma-object.txt",
    "objects/reserved-unquoted-key.json5",
    "objects/single-quoted-key.json5",
    "objects/trailing-comma-object.json5",
    "objects/unquoted-keys.json5",
    "strings/escaped-single-quoted-string.json5",
    "strings/multi-line-string.json5",
    "strings/single-quoted-string.json5",
    "strings/unescaped-multi-line-string.txt",
    "todo/unicode-escaped-unquoted-key.json5",
    "todo/unicode-unquoted-key.json5",
};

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
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    if (len != NULL) {
        *len = got;
    }
    return buf;
}

static int ends_with(const char* s, const char* suffix) {
    size_t a = strlen(s);
    size_t b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <json5-tests dir>\n", argv[0]);
        return 2;
    }
    const char* root = argv[1];
    char probe[2048];
    snprintf(probe, sizeof probe, "%s/arrays/empty-array.json", root);
    {
        FILE* pf = fopen(probe, "rb");
        if (pf == NULL) {
            fprintf(stderr, "json5-suite: corpus not found at %s (run scripts/fetch-corpora.sh)\n",
                    root);
            return 77; /* ctest SKIP_RETURN_CODE */
        }
        fclose(pf);
    }
    int vtot = 0, vok = 0, vjson = 0, itot = 0, iok = 0, bad = 0;
    const size_t nvec = sizeof(k_vectors) / sizeof(k_vectors[0]);
    for (size_t k = 0; k < nvec; k++) {
        const char* rel = k_vectors[k];
        char path[2048];
        int wn = snprintf(path, sizeof path, "%s/%s", root, rel);
        if (wn < 0 || (size_t)wn >= sizeof path) {
            fprintf(stderr, "json5-suite: PATH TOO LONG %s\n", rel);
            bad++;
            continue;
        }
        size_t len = 0;
        char* buf = slurp(path, &len);
        if (buf == NULL) {
            fprintf(stderr, "json5-suite: MISSING %s\n", rel);
            bad++;
            continue;
        }
        int is_valid = ends_with(rel, ".json") || ends_with(rel, ".json5");
        YeptrisStatus st = YEPTRIS_OK;
        YeptrisDocument doc = yeptris_json5_parse(buf, len, &st);
        if (is_valid) {
            vtot++;
            if (doc == NULL) {
                uint32_t l = 0, c = 0;
                const char* msg = yeptris_last_error(&l, &c);
                fprintf(stderr, "json5-suite: VALID REJECTED %s: %s (%u:%u)\n", rel, msg, l, c);
                bad++;
                free(buf);
                continue;
            }
            vok++;
            size_t jl = 0;
            char* jout = yeptris_serialize_json(doc, &jl);
            if (jout == NULL) {
                fprintf(stderr, "json5-suite: EMIT FAILED %s\n", rel);
                bad++;
            } else {
                YeptrisStatus jst = YEPTRIS_OK;
                YeptrisDocument jdoc = yeptris_parse_json(jout, jl, &jst);
                if (jdoc == NULL) {
                    fprintf(stderr, "json5-suite: EMITTED INVALID JSON %s: %s\n", rel,
                            yeptris_last_error(NULL, NULL));
                    bad++;
                } else {
                    vjson++;
                    yeptris_document_free(jdoc);
                }
                /* plain-JSON differential against yeptris_parse_json */
                if (ends_with(rel, ".json")) {
                    YeptrisStatus pst = YEPTRIS_OK;
                    YeptrisDocument pd = yeptris_parse_json(buf, len, &pst);
                    if (pd != NULL) {
                        size_t pa = 0, pb = 0;
                        char* ja = yeptris_serialize_json(pd, &pa);
                        char* jb = yeptris_serialize_json(doc, &pb);
                        if (ja == NULL || jb == NULL || pa != pb ||
                            (pa > 0 && memcmp(ja, jb, pa) != 0)) {
                            fprintf(stderr, "json5-suite: DIFFERENTIAL DRIFT %s (default)\n", rel);
                            bad++;
                        }
                        free(ja);
                        free(jb);
                        ja = yeptris_serialize_json_ex(pd, &pa, 1);
                        jb = yeptris_serialize_json_ex(doc, &pb, 1);
                        if (ja == NULL || jb == NULL || pa != pb ||
                            (pa > 0 && memcmp(ja, jb, pa) != 0)) {
                            fprintf(stderr, "json5-suite: DIFFERENTIAL DRIFT %s (compact)\n", rel);
                            bad++;
                        }
                        free(ja);
                        free(jb);
                        yeptris_document_free(pd);
                    }
                }
                free(jout);
            }
        } else {
            itot++;
            if (doc != NULL) {
                fprintf(stderr, "json5-suite: INVALID ACCEPTED %s\n", rel);
                bad++;
            } else {
                uint32_t l = 0, c = 0;
                const char* msg = yeptris_last_error(&l, &c);
                if (st != YEPTRIS_ERROR_PARSE) {
                    fprintf(stderr, "json5-suite: INVALID wrong status %s (%d)\n", rel, (int)st);
                    bad++;
                } else if (l < 1 || c < 1 || msg == NULL || msg[0] == 0) {
                    fprintf(stderr, "json5-suite: INVALID missing line:col %s (%u:%u)\n", rel, l,
                            c);
                    bad++;
                } else {
                    iok++;
                }
            }
        }
        yeptris_document_free(doc);
        free(buf);
    }
    printf("json5-suite: valid accepted %d/%d, valid JSON emitted %d/%d, invalid rejected %d/%d, "
           "failures %d\n",
           vok, vtot, vjson, vtot, iok, itot, bad);
    return bad == 0 ? 0 : 1;
}
