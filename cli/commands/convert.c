/* convert.c — `yeptris convert [--from FMT] [--to FMT] [file]`: read a
 * document in one wire format and write it in another (stdout; stdin
 * when the file is omitted or "-"). `--from` is inferred from the file
 * extension when omitted (yaml for stdin); `--to` defaults to yaml.
 * YAML/JSON/CBOR/MessagePack/TOML/JSON5 input, YAML/JSON/CBOR/MessagePack/TOML
 * output (JSON5 is parse-only; a format the engine was not built with is
 * reported instead of failing a link). Argument parsing and output formatting
 * only; all work goes through the public API.
 *
 * Exit codes: 0 success; 1 read/parse/emit error; 2 usage error or a
 * format unavailable in this build. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris.h>

#include "commands.h"
#include "format_io.h"

static void convert_usage(FILE* out) {
    fprintf(out, "usage: yeptris convert [--from FMT] [--to FMT] [--canonical] [file]\n"
                 "  Formats: yaml (default), json, cbor, msgpack, toml,\n"
                 "  json5 (input only).\n"
                 "  --from is inferred from the file extension when omitted; '-' or no file\n"
                 "  reads stdin. Output goes to stdout (JSON is the pretty 2-space shape).\n"
                 "  --canonical selects the deterministic output profile: YAML fixed\n"
                 "  canonical form, CBOR RFC 8949 section 4.2.1 core deterministic encoding,\n"
                 "  or MessagePack canonical map-key ordering (YAML/CBOR/MessagePack only).\n"
                 "  Exit: 0 success, 1 read/parse/emit error, 2 usage or unavailable format.\n");
}

int yeptris_cmd_convert(int argc, char** argv) {
    const char* from_arg = NULL;
    const char* to_arg = NULL;
    const char* path = "-";
    int have_file = 0;
    int canonical = 0;

    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            convert_usage(stdout);
            return 0;
        }
        if (strcmp(a, "--canonical") == 0) {
            canonical = 1;
            continue;
        }
        if (strcmp(a, "--from") == 0 || strcmp(a, "--to") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "yeptris: convert: %s needs a format\n", a);
                convert_usage(stderr);
                return 2;
            }
            if (strcmp(a, "--from") == 0) {
                from_arg = argv[++i];
            } else {
                to_arg = argv[++i];
            }
            continue;
        }
        if (strncmp(a, "--from=", 7) == 0) {
            from_arg = a + 7;
            continue;
        }
        if (strncmp(a, "--to=", 5) == 0) {
            to_arg = a + 5;
            continue;
        }
        if (strcmp(a, "-") == 0 || a[0] != '-') {
            if (have_file) {
                fprintf(stderr, "yeptris: convert: unexpected argument '%s'\n", a);
                convert_usage(stderr);
                return 2;
            }
            path = a;
            have_file = 1;
            continue;
        }
        fprintf(stderr, "yeptris: convert: unknown option '%s'\n", a);
        convert_usage(stderr);
        return 2;
    }

    int from = -1;
    int to = CLI_FMT_YAML;
    if (from_arg != NULL) {
        from = cli_format_from_name(from_arg);
        if (from < 0) {
            fprintf(stderr, "yeptris: convert: unknown format '%s'\n", from_arg);
            convert_usage(stderr);
            return 2;
        }
    }
    if (to_arg != NULL) {
        to = cli_format_from_name(to_arg);
        if (to < 0) {
            fprintf(stderr, "yeptris: convert: unknown format '%s'\n", to_arg);
            convert_usage(stderr);
            return 2;
        }
    }
    if (from < 0) {
        if (strcmp(path, "-") != 0) {
            from = cli_format_from_path(path);
        }
        if (from < 0) {
            from = CLI_FMT_YAML;
        }
    }

    if ((cli_format_caps((cli_format)from) & CLI_FMT_READ) == 0) {
        fprintf(stderr, "yeptris: convert: input format '%s' is not available in this build\n",
                cli_format_name((cli_format)from));
        return 2;
    }
    if ((cli_format_caps((cli_format)to) & CLI_FMT_WRITE) == 0) {
        if (to == CLI_FMT_JSON5) {
            fprintf(stderr, "yeptris: convert: json5 is parse-only (no JSON5 emit)\n");
        } else {
            fprintf(stderr, "yeptris: convert: output format '%s' is not available in this build\n",
                    cli_format_name((cli_format)to));
        }
        return 2;
    }
    if (canonical && to != CLI_FMT_YAML && to != CLI_FMT_CBOR && to != CLI_FMT_MSGPACK) {
        fprintf(stderr, "yeptris: convert: --canonical applies to yaml, cbor or msgpack output\n");
        return 2;
    }

    const char* display = strcmp(path, "-") == 0 ? "<stdin>" : path;
    FILE* in = stdin;
    int close_in = 0;
    if (strcmp(path, "-") != 0) {
        in = fopen(path, "rb");
        if (in == NULL) {
            fprintf(stderr, "yeptris: convert: cannot open '%s'\n", path);
            return 1;
        }
        close_in = 1;
    }
    size_t input_len = 0;
    char* input = cli_read_all(in, &input_len);
    if (close_in) {
        fclose(in);
    }
    if (input == NULL) {
        fprintf(stderr, "yeptris: convert: %s: failed to read the input\n", display);
        return 1;
    }

    int rc = 0;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = cli_load(input, input_len, (cli_format)from, &st);
    char* out = NULL;
    if (doc == NULL && st != YEPTRIS_OK) {
        cli_print_error(display, input, input_len);
        rc = 1;
    } else if (doc != NULL) {
        if (to != CLI_FMT_YAML && yeptris_document_count(doc) > 1) {
            fprintf(stderr,
                    "yeptris: convert: %s: %zu documents cannot be written as one %s value\n",
                    display, yeptris_document_count(doc), cli_format_name((cli_format)to));
            rc = 1;
        } else {
            size_t out_len = 0;
            cli_emit_options eo;
            memset(&eo, 0, sizeof(eo));
            eo.canonical = canonical;
            out = cli_emit(doc, (cli_format)to, &eo, &out_len);
            if (out == NULL) {
                cli_print_error(display, NULL, 0);
                rc = 1;
            } else {
                int write_ok = out_len == 0 || fwrite(out, 1, out_len, stdout) == out_len;
                if (write_ok && to == CLI_FMT_JSON) {
                    write_ok = fputc('\n', stdout) != EOF;
                }
                if (!write_ok || fflush(stdout) != 0) {
                    fprintf(stderr, "yeptris: convert: failed to write the output\n");
                    rc = 1;
                }
            }
        }
    }

    free(out);
    yeptris_document_free(doc);
    free(input);
    return rc;
}
