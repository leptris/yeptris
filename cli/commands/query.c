/* query.c — `yeptris query <expr> [file]`: evaluate a compiled JMESPath
 * expression over a JSON or YAML document (a file, or stdin when the
 * file is omitted or "-") and print the result as compact JSON. Argument
 * parsing and output formatting only; all work goes through the public
 * API (jmespath.h). */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris.h>
#include <yeptris/json.h>

#include "commands.h"

/* Reads the whole stream into a malloc'd buffer (not NUL-terminated;
 * the caller passes the length). NULL on allocation or read failure. */
static char* query_read_all(FILE* f, size_t* out_len) {
    size_t cap = 4096;
    size_t len = 0;
    char* buf = malloc(cap);
    if (buf == NULL) {
        return NULL;
    }
    for (;;) {
        if (len == cap) {
            if (cap > SIZE_MAX / 2) {
                free(buf);
                return NULL;
            }
            cap *= 2;
            char* grown = realloc(buf, cap);
            if (grown == NULL) {
                free(buf);
                return NULL;
            }
            buf = grown;
        }
        size_t got = fread(buf + len, 1, cap - len, f);
        len += got;
        if (got == 0) {
            if (ferror(f)) {
                free(buf);
                return NULL;
            }
            break;
        }
    }
    *out_len = len;
    return buf;
}

int yeptris_cmd_query(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: yeptris query <expr> [file]\n");
        return 1;
    }
    const char* expr_text = argv[1];
    const char* path = argc == 3 ? argv[2] : "-";

    FILE* in = stdin;
    int close_in = 0;
    if (strcmp(path, "-") != 0) {
        in = fopen(path, "rb");
        if (in == NULL) {
            fprintf(stderr, "yeptris: cannot open '%s'\n", path);
            return 1;
        }
        close_in = 1;
    }
    size_t input_len = 0;
    char* input = query_read_all(in, &input_len);
    if (close_in) {
        fclose(in);
    }
    if (input == NULL) {
        fprintf(stderr, "yeptris: failed to read the input\n");
        return 1;
    }

    YeptrisStatus st = YEPTRIS_OK;
    yeptris_jmespath* expr = yeptris_jmespath_compile(expr_text, strlen(expr_text), &st);
    if (expr == NULL) {
        fprintf(stderr, "yeptris: %s\n", yeptris_last_error(NULL, NULL));
        free(input);
        return 1;
    }

    /* strict JSON first (keeps the tape route), YAML otherwise */
    YeptrisDocument doc = yeptris_parse_json(input, input_len, &st);
    if (doc == NULL) {
        doc = yeptris_parse(input, input_len, &st);
    }
    if (doc == NULL) {
        fprintf(stderr, "yeptris: %s\n", yeptris_last_error(NULL, NULL));
        yeptris_jmespath_free(expr);
        free(input);
        return 1;
    }

    yeptris_jmes_result* res = NULL;
    st = yeptris_document_jmespath_eval(doc, expr, &res);
    if (st != YEPTRIS_OK) {
        fprintf(stderr, "yeptris: %s\n", yeptris_last_error(NULL, NULL));
        yeptris_document_free(doc);
        yeptris_jmespath_free(expr);
        free(input);
        return 1;
    }

    size_t out_len = 0;
    char* out = yeptris_jmes_result_json(res, &out_len);
    if (out == NULL) {
        fprintf(stderr, "yeptris: failed to serialize the result\n");
        yeptris_jmes_result_free(res);
        yeptris_document_free(doc);
        yeptris_jmespath_free(expr);
        free(input);
        return 1;
    }
    fwrite(out, 1, out_len, stdout);
    fputc('\n', stdout);
    free(out);
    yeptris_jmes_result_free(res);
    yeptris_document_free(doc);
    yeptris_jmespath_free(expr);
    free(input);
    return 0;
}
