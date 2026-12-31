/* fmt.c — `yeptris fmt [--width N] [--canonical] [file]`: re-emit a YAML,
 * JSON, TOML, CBOR or MessagePack document in its own format through the
 * canonical emit path (parse -> serialize), honoring the byte-stable
 * round-trip law serialize(parse(serialize(x))) == serialize(x). The
 * format comes from the file extension; stdin (or "-") sniffs strict
 * JSON first, else YAML (binary/TOML on stdin goes through `convert
 * --from`). `--width N` sets the YAML fold column (0 = library default
 * 80, negative = never wrap) and `--canonical` selects the deterministic
 * output form — the fixed canonical YAML form, the CBOR RFC 8949
 * section 4.2.1 core deterministic encoding, or MessagePack canonical
 * map ordering; `--width` is YAML-only. JSON output is the pretty
 * 2-space shape; TOML output is the TOML 1.0.0 emit face. Argument
 * parsing and output formatting only; all work goes through the public
 * API.
 *
 * Exit codes: 0 success; 1 read/parse/emit error; 2 usage error. */

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <yeptris.h>

#include "commands.h"
#include "format_io.h"

static void fmt_usage(FILE* out) {
    fprintf(out, "usage: yeptris fmt [--width N] [--canonical] [file]\n"
                 "  Re-emits a YAML, JSON, TOML, CBOR or MessagePack document in the same\n"
                 "  format (format from the extension; stdin sniffs strict JSON, else YAML).\n"
                 "  --width N    YAML fold column (0 = default 80; negative = never wrap).\n"
                 "  --canonical  Deterministic output: YAML fixed canonical form, CBOR\n"
                 "               RFC 8949 s4.2.1 core deterministic encoding, or MessagePack\n"
                 "               canonical map ordering (--width is YAML-only; JSON output is\n"
                 "               the pretty 2-space shape; TOML output is the TOML 1.0.0 emit).\n"
                 "  Exit: 0 success, 1 read/parse/emit error, 2 usage error.\n");
}

/* Parses --width's value: a whole decimal int. Returns 1 and stores it
 * when the text is a valid int, 0 otherwise. */
static int parse_width(const char* text, int* out) {
    if (text == NULL || text[0] == '\0') {
        return 0;
    }
    errno = 0;
    char* end = NULL;
    long v = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || v < INT_MIN || v > INT_MAX) {
        return 0;
    }
    *out = (int)v;
    return 1;
}

int yeptris_cmd_fmt(int argc, char** argv) {
    const char* path = "-";
    int have_file = 0;
    int canonical = 0;
    int width = 0;
    int width_set = 0;

    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            fmt_usage(stdout);
            return 0;
        }
        if (strcmp(a, "--canonical") == 0) {
            canonical = 1;
            continue;
        }
        if (strcmp(a, "--width") == 0) {
            if (i + 1 >= argc || !parse_width(argv[i + 1], &width)) {
                fprintf(stderr, "yeptris: fmt: --width needs an integer\n");
                fmt_usage(stderr);
                return 2;
            }
            i++;
            width_set = 1;
            continue;
        }
        if (strncmp(a, "--width=", 8) == 0) {
            if (!parse_width(a + 8, &width)) {
                fprintf(stderr, "yeptris: fmt: --width needs an integer\n");
                fmt_usage(stderr);
                return 2;
            }
            width_set = 1;
            continue;
        }
        if (strcmp(a, "-") == 0 || a[0] != '-') {
            if (have_file) {
                fprintf(stderr, "yeptris: fmt: unexpected argument '%s'\n", a);
                fmt_usage(stderr);
                return 2;
            }
            path = a;
            have_file = 1;
            continue;
        }
        fprintf(stderr, "yeptris: fmt: unknown option '%s'\n", a);
        fmt_usage(stderr);
        return 2;
    }

    const char* display = strcmp(path, "-") == 0 ? "<stdin>" : path;
    int fmt = -1;
    if (have_file && strcmp(path, "-") != 0) {
        fmt = cli_format_from_path(path);
        if (fmt < 0) {
            fprintf(stderr,
                    "yeptris: fmt: cannot infer the format of '%s' from its extension "
                    "(use .yaml, .yml, .json or .toml)\n",
                    path);
            return 2;
        }
        if (fmt != CLI_FMT_YAML && fmt != CLI_FMT_JSON && fmt != CLI_FMT_TOML &&
            fmt != CLI_FMT_CBOR && fmt != CLI_FMT_MSGPACK) {
            fprintf(stderr,
                    "yeptris: fmt: %s input is not supported (fmt handles yaml, json, toml, "
                    "cbor and msgpack)\n",
                    cli_format_name((cli_format)fmt));
            return 2;
        }
        if ((cli_format_caps((cli_format)fmt) & CLI_FMT_READ) == 0) {
            fprintf(stderr, "yeptris: fmt: input format '%s' is not available in this build\n",
                    cli_format_name((cli_format)fmt));
            return 2;
        }
    }

    FILE* in = stdin;
    int close_in = 0;
    if (strcmp(path, "-") != 0) {
        in = fopen(path, "rb");
        if (in == NULL) {
            fprintf(stderr, "yeptris: fmt: cannot open '%s'\n", path);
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
        fprintf(stderr, "yeptris: fmt: %s: failed to read the input\n", display);
        return 1;
    }

    int rc = 0;
    YeptrisStatus st = YEPTRIS_OK;
    YeptrisDocument doc = NULL;
    char* out = NULL;

    if (fmt < 0) {
        /* stdin: strict JSON first (keeps the tape route), YAML otherwise */
        YeptrisDocument probe = yeptris_parse_json(input, input_len, &st);
        if (probe != NULL || st == YEPTRIS_OK) {
            yeptris_document_free(probe);
            fmt = CLI_FMT_JSON;
        } else {
            fmt = CLI_FMT_YAML;
        }
    }
    if (fmt != CLI_FMT_YAML && width_set) {
        fprintf(stderr, "yeptris: fmt: --width applies to YAML output only\n");
        free(input);
        return 2;
    }
    if (canonical && fmt != CLI_FMT_YAML && fmt != CLI_FMT_CBOR && fmt != CLI_FMT_MSGPACK) {
        fprintf(stderr, "yeptris: fmt: --canonical applies to yaml, cbor or msgpack output\n");
        free(input);
        return 2;
    }

    st = YEPTRIS_OK;
    doc = cli_load(input, input_len, (cli_format)fmt, &st);
    if (doc == NULL && st != YEPTRIS_OK) {
        cli_print_error(display, input, input_len);
        free(input);
        return 1;
    }
    if (doc != NULL) {
        cli_emit_options eo;
        memset(&eo, 0, sizeof(eo));
        eo.canonical = canonical;
        eo.best_width = width;
        eo.width_set = width_set;
        size_t out_len = 0;
        out = cli_emit(doc, (cli_format)fmt, &eo, &out_len);
        if (out == NULL) {
            cli_print_error(display, NULL, 0);
            rc = 1;
        } else {
            int write_ok = out_len == 0 || fwrite(out, 1, out_len, stdout) == out_len;
            if (write_ok && fmt == CLI_FMT_JSON) {
                write_ok = fputc('\n', stdout) != EOF;
            }
            if (!write_ok || fflush(stdout) != 0) {
                fprintf(stderr, "yeptris: fmt: failed to write the output\n");
                rc = 1;
            }
        }
    }

    free(out);
    yeptris_document_free(doc);
    free(input);
    return rc;
}
