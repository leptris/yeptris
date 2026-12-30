/* validate.c — `yeptris validate --schema <schema.json> [--format FMT]
 * [file]`: validate a YAML/JSON/CBOR/MessagePack/TOML document against
 * a JSON Schema (draft 2020-12 subset) through the compiled-schema
 * face, printing the FIRST violation (instance pointer, keyword,
 * detail, line:col when known) and exiting 1 when the document is
 * invalid. `--format` selects the instance input format and is inferred
 * from the file extension when omitted (YAML for stdin); binary and
 * TOML inputs validate in their JSON image. Argument parsing and output
 * formatting only; all work goes through the public API.
 *
 * Exit codes: 0 valid; 1 invalid; 2 usage error, unreadable input,
 * schema-compile error, or an instance parse error. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris.h>
#include <yeptris/json.h>
#include <yeptris/validate.h>

#include "commands.h"
#include "format_io.h"

static void validate_usage(FILE* out) {
    fprintf(out, "usage: yeptris validate --schema <schema.json> [--format FMT] [file]\n"
                 "  Validates a document against a JSON Schema (draft 2020-12 subset).\n"
                 "  --schema FILE  the JSON Schema (required).\n"
                 "  --format FMT   instance format: yaml (default), json, cbor, msgpack, toml,\n"
                 "                 json5; inferred from the file extension when omitted.\n"
                 "                 cbor/msgpack/toml/json5 instances are validated in their JSON\n"
                 "                 image.\n"
                 "  '-' or no file reads stdin. Prints the first violation on stderr and\n"
                 "  stays silent when valid.\n"
                 "  Exit: 0 valid, 1 invalid, 2 usage/unreadable input/schema compile error.\n");
}

/* Keyword names (or family code names) by YeptrisDiagCode value; appends
 * with the enum. Mirrors validate/output.c's keyword table without the
 * JSON-pointer slash, and names the family/bookkeeping codes the output
 * face leaves at the root pointer. */
static const char* const diag_keyword_names[] = {
    "",
    "tag-mismatch",
    "key-not-string",
    "non-json-type",
    "duplicate-key",
    "type",
    "required",
    "enum",
    "const",
    "pattern",
    "minimum",
    "maximum",
    "exclusiveMinimum",
    "exclusiveMaximum",
    "minLength",
    "maxLength",
    "minItems",
    "maxItems",
    "uniqueItems",
    "additionalProperties",
    "anyOf",
    "oneOf",
    "not",
    "$ref",
    "false-schema",
    "depth",
    "limit",
    "multipleOf",
    "minProperties",
    "maxProperties",
    "contains",
    "minContains",
    "maxContains",
    "dependentRequired",
    "unevaluatedProperties",
    "unevaluatedItems",
};
YEPTRIS_CT_ASSERT(sizeof(diag_keyword_names) / sizeof(diag_keyword_names[0]) ==
                  (size_t)YEPTRIS_DIAG_UNEVALUATED_ITEM + 1);

static const char* diag_keyword(uint32_t code) {
    if (code >= sizeof(diag_keyword_names) / sizeof(diag_keyword_names[0])) {
        return "invalid";
    }
    const char* name = diag_keyword_names[code];
    return name[0] != '\0' ? name : "invalid";
}

int yeptris_cmd_validate(int argc, char** argv) {
    const char* schema_path = NULL;
    const char* fmt_arg = NULL;
    const char* path = "-";
    int have_file = 0;

    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            validate_usage(stdout);
            return 0;
        }
        if (strcmp(a, "--schema") == 0 || strcmp(a, "--format") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "yeptris: validate: %s needs a value\n", a);
                validate_usage(stderr);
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
                fprintf(stderr, "yeptris: validate: unexpected argument '%s'\n", a);
                validate_usage(stderr);
                return 2;
            }
            path = a;
            have_file = 1;
            continue;
        }
        fprintf(stderr, "yeptris: validate: unknown option '%s'\n", a);
        validate_usage(stderr);
        return 2;
    }

    if (schema_path == NULL || schema_path[0] == '\0' || strcmp(schema_path, "-") == 0) {
        fprintf(stderr, "yeptris: validate: --schema <schema.json> is required\n");
        validate_usage(stderr);
        return 2;
    }
    int fmt = -1;
    if (fmt_arg != NULL) {
        fmt = cli_format_from_name(fmt_arg);
        if (fmt < 0) {
            fprintf(stderr, "yeptris: validate: unknown format '%s'\n", fmt_arg);
            validate_usage(stderr);
            return 2;
        }
    } else {
        if (strcmp(path, "-") != 0) {
            fmt = cli_format_from_path(path);
        }
        if (fmt < 0) {
            fmt = CLI_FMT_YAML;
        }
    }
    if ((cli_format_caps((cli_format)fmt) & CLI_FMT_READ) == 0) {
        fprintf(stderr, "yeptris: validate: input format '%s' is not available in this build\n",
                cli_format_name((cli_format)fmt));
        return 2;
    }

    const char* display = strcmp(path, "-") == 0 ? "<stdin>" : path;

    /* the schema: read and compile once (a compile failure exits 2) */
    FILE* sf = fopen(schema_path, "rb");
    if (sf == NULL) {
        fprintf(stderr, "yeptris: validate: cannot open schema '%s'\n", schema_path);
        return 2;
    }
    size_t schema_len = 0;
    char* schema_bytes = cli_read_all(sf, &schema_len);
    fclose(sf);
    if (schema_bytes == NULL) {
        fprintf(stderr, "yeptris: validate: failed to read schema '%s'\n", schema_path);
        return 2;
    }
    yeptris_schema* schema = yeptris_schema_compile(schema_bytes, schema_len);
    if (schema == NULL) {
        cli_print_error(schema_path, schema_bytes, schema_len);
        free(schema_bytes);
        return 2;
    }

    /* the instance */
    FILE* in = stdin;
    int close_in = 0;
    if (strcmp(path, "-") != 0) {
        in = fopen(path, "rb");
        if (in == NULL) {
            fprintf(stderr, "yeptris: validate: cannot open '%s'\n", path);
            yeptris_schema_free(schema);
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
        fprintf(stderr, "yeptris: validate: %s: failed to read the input\n", display);
        yeptris_schema_free(schema);
        free(schema_bytes);
        return 2;
    }

    int rc = 0;
    YeptrisStatus st = YEPTRIS_OK;
    const char* vbytes = input;
    size_t vlen = input_len;
    char* vown = NULL;
    YeptrisDocument empty_probe = NULL;

    if (fmt == CLI_FMT_JSON) {
        /* --format json means RFC 8259: gate strict JSON before the YAML
         * front door accepts the same bytes, then validate in place so the
         * diagnostics keep their input line:col. */
        empty_probe = yeptris_parse_json(input, input_len, &st);
        if (empty_probe == NULL && st != YEPTRIS_OK) {
            cli_print_error(display, input, input_len);
            rc = 2;
            goto done;
        }
        yeptris_document_free(empty_probe);
        empty_probe = NULL;
    } else if (fmt != CLI_FMT_YAML) {
        /* binary/TOML instances validate in their JSON image */
        YeptrisDocument inst = cli_load(input, input_len, (cli_format)fmt, &st);
        if (inst == NULL && st != YEPTRIS_OK) {
            cli_print_error(display, input, input_len);
            rc = 2;
            goto done;
        }
        if (inst != NULL) {
            vown = yeptris_serialize_json_ex(inst, &vlen, 1);
            if (vown == NULL) {
                cli_print_error(display, input, input_len);
                yeptris_document_free(inst);
                rc = 2;
                goto done;
            }
            yeptris_document_free(inst);
            vbytes = vown;
        }
    }

    {
        yeptris_validate_report* report = NULL;
        st = yeptris_schema_validate(schema, vbytes, vlen, &report);
        if (st == YEPTRIS_OK) {
            rc = 0;
        } else if (st == YEPTRIS_ERROR_SCHEMA) {
            const yeptris_diagnostic* d =
                report != NULL ? yeptris_validate_report_at(report, 0) : NULL;
            if (d == NULL) {
                fprintf(stderr, "yeptris: validate: %s: invalid\n", display);
            } else {
                const char* kw = diag_keyword(d->code);
                const char* pstr = d->path[0] != '\0' ? d->path : "(root)";
                if (d->line > 0) {
                    fprintf(stderr, "yeptris: validate: %s:%u:%u: %s: %s: %s\n", display, d->line,
                            d->col, pstr, kw, d->detail);
                } else {
                    fprintf(stderr, "yeptris: validate: %s: %s: %s: %s\n", display, pstr, kw,
                            d->detail);
                }
            }
            rc = 1;
        } else {
            cli_print_error(display, vbytes, vlen);
            rc = 2;
        }
        if (report != NULL) {
            yeptris_validate_report_free(report);
        }
    }

done:
    yeptris_document_free(empty_probe);
    free(vown);
    free(input);
    yeptris_schema_free(schema);
    free(schema_bytes);
    return rc;
}
