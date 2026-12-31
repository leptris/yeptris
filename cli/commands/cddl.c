/* cddl.c — `yeptris cddl --schema <schema.cddl> [--format FMT] [file]`:
 * validate a CBOR document (or a YAML/JSON/MessagePack/TOML/JSON5
 * document converted to its CBOR image) against a CDDL specification
 * (RFC 8610 / RFC 9682 grammar, #2018) through the public cddl face,
 * printing the first violation (instance pointer, detail, byte offset)
 * and exiting 1 when the document does not match. `--format` selects
 * the instance input format and is inferred from the file extension
 * when omitted (CBOR for stdin). Argument parsing and output formatting
 * only; all work goes through the public API.
 *
 * Exit codes: 0 valid; 1 invalid; 2 usage error, unreadable input,
 * schema compile error, or an instance parse error. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris.h>

#include "commands.h"
#include "format_io.h"

#if defined(YEPTRIS_WITH_CBOR)
#include <yeptris/cbor.h>
#include <yeptris/cddl.h>

static void cddl_usage(FILE* out) {
    fprintf(out, "usage: yeptris cddl --schema <schema.cddl> [--format FMT] [file]\n"
                 "  Validates a CBOR document against a CDDL specification.\n"
                 "  --schema FILE  the CDDL specification (required).\n"
                 "  --format FMT   instance format: cbor (default), yaml, json, msgpack,\n"
                 "                 toml, json5; inferred from the file extension when omitted.\n"
                 "                 Non-CBOR inputs are converted to their CBOR image first.\n"
                 "  '-' or no file reads stdin. Prints the first violation on stderr and\n"
                 "  stays silent when valid.\n"
                 "  Exit: 0 valid, 1 invalid, 2 usage/unreadable input/schema compile error.\n");
}

int yeptris_cmd_cddl(int argc, char** argv) {
    const char* schema_path = NULL;
    const char* fmt_arg = NULL;
    const char* path = "-";
    int have_file = 0;

    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            cddl_usage(stdout);
            return 0;
        }
        if (strcmp(a, "--schema") == 0 || strcmp(a, "--format") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "yeptris: cddl: %s needs a value\n", a);
                cddl_usage(stderr);
                return 2;
            }
            if (strcmp(a, "--schema") == 0) {
                schema_path = argv[++i];
            } else {
                fmt_arg = argv[++i];
            }
            continue;
        }
        if (strncmp(a, "--schema=", 9) == 0) {
            schema_path = a + 9;
            continue;
        }
        if (strncmp(a, "--format=", 9) == 0) {
            fmt_arg = a + 9;
            continue;
        }
        if (strcmp(a, "-") == 0 || a[0] != '-') {
            if (have_file) {
                fprintf(stderr, "yeptris: cddl: unexpected argument '%s'\n", a);
                cddl_usage(stderr);
                return 2;
            }
            path = a;
            have_file = 1;
            continue;
        }
        fprintf(stderr, "yeptris: cddl: unknown option '%s'\n", a);
        cddl_usage(stderr);
        return 2;
    }

    if (schema_path == NULL || schema_path[0] == '\0' || strcmp(schema_path, "-") == 0) {
        fprintf(stderr, "yeptris: cddl: --schema <schema.cddl> is required\n");
        cddl_usage(stderr);
        return 2;
    }
    int fmt = -1;
    if (fmt_arg != NULL) {
        fmt = cli_format_from_name(fmt_arg);
        if (fmt < 0) {
            fprintf(stderr, "yeptris: cddl: unknown format '%s'\n", fmt_arg);
            cddl_usage(stderr);
            return 2;
        }
    } else {
        if (strcmp(path, "-") != 0) {
            fmt = cli_format_from_path(path);
        }
        if (fmt < 0) {
            fmt = CLI_FMT_CBOR;
        }
    }
    if ((cli_format_caps((cli_format)fmt) & CLI_FMT_READ) == 0) {
        fprintf(stderr, "yeptris: cddl: input format '%s' is not available in this build\n",
                cli_format_name((cli_format)fmt));
        return 2;
    }

    const char* display = strcmp(path, "-") == 0 ? "<stdin>" : path;

    FILE* sf = fopen(schema_path, "rb");
    if (sf == NULL) {
        fprintf(stderr, "yeptris: cddl: cannot open schema '%s'\n", schema_path);
        return 2;
    }
    size_t schema_len = 0;
    char* schema_bytes = cli_read_all(sf, &schema_len);
    fclose(sf);
    if (schema_bytes == NULL) {
        fprintf(stderr, "yeptris: cddl: failed to read schema '%s'\n", schema_path);
        return 2;
    }
    YeptrisStatus cst = YEPTRIS_OK;
    yeptris_cddl* schema = yeptris_cddl_compile(schema_bytes, schema_len, 0, &cst);
    if (schema == NULL) {
        cli_print_error(schema_path, schema_bytes, schema_len);
        free(schema_bytes);
        return 2;
    }

    FILE* in = stdin;
    int close_in = 0;
    if (strcmp(path, "-") != 0) {
        in = fopen(path, "rb");
        if (in == NULL) {
            fprintf(stderr, "yeptris: cddl: cannot open '%s'\n", path);
            yeptris_cddl_free(schema);
            free(schema_bytes);
            return 2;
        }
        close_in = 1;
    }
    size_t input_len = 0;
    char* input = cli_read_all(in, &input_len);
    if (close_in) {
        fclose(in);
    }
    if (input == NULL) {
        fprintf(stderr, "yeptris: cddl: %s: failed to read the input\n", display);
        yeptris_cddl_free(schema);
        free(schema_bytes);
        return 2;
    }

    int rc = 0;
    const void* cbor = input;
    size_t cbor_len = input_len;
    char* cowned = NULL;
    if (fmt != CLI_FMT_CBOR) {
        YeptrisStatus pst = YEPTRIS_OK;
        YeptrisDocument doc = cli_load(input, input_len, (cli_format)fmt, &pst);
        if (doc == NULL) {
            if (pst != YEPTRIS_OK) {
                cli_print_error(display, input, input_len);
            } else {
                fprintf(stderr, "yeptris: cddl: %s: empty input\n", display);
            }
            free(input);
            yeptris_cddl_free(schema);
            free(schema_bytes);
            return 2;
        }
        size_t cn = 0;
        cowned = (char*)yeptris_cbor_encode(doc, 0, &cn);
        yeptris_document_free(doc);
        if (cowned == NULL) {
            cli_print_error(display, input, input_len);
            free(input);
            yeptris_cddl_free(schema);
            free(schema_bytes);
            return 2;
        }
        cbor = cowned;
        cbor_len = cn;
    }

    yeptris_cddl_diag diag;
    memset(&diag, 0, sizeof(diag));
    YeptrisStatus vst = yeptris_cddl_validate(schema, cbor, cbor_len, &diag);
    if (vst == YEPTRIS_OK) {
        rc = 0;
    } else if (vst == YEPTRIS_ERROR_SCHEMA) {
        const char* pstr = diag.path[0] != '\0' ? diag.path : "$";
        fprintf(stderr, "yeptris: cddl: %s: %s: %s (byte %u)\n", display, pstr, diag.detail,
                diag.offset);
        rc = 1;
    } else if (vst == YEPTRIS_ERROR_PARSE || vst == YEPTRIS_ERROR_ENCODING ||
               vst == YEPTRIS_ERROR_DEPTH) {
        cli_print_error(display, (const char*)cbor, cbor_len);
        rc = 2;
    } else {
        cli_print_error(display, (const char*)cbor, cbor_len);
        rc = 2;
    }

    free(cowned);
    free(input);
    yeptris_cddl_free(schema);
    free(schema_bytes);
    return rc;
}

#else /* !YEPTRIS_WITH_CBOR */

int yeptris_cmd_cddl(int argc, char** argv) {
    (void)argc;
    (void)argv;
    return 2;
}

#endif /* YEPTRIS_WITH_CBOR */
