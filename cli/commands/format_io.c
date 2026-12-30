/* format_io.c — the CLI's shared format glue (see format_io.h). */

#include "format_io.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(YEPTRIS_WITH_CBOR)
#include <yeptris/cbor.h>
#endif
#if defined(YEPTRIS_WITH_MSGPACK)
#include <yeptris/msgpack.h>
#endif
#if defined(YEPTRIS_WITH_TOML)
#include <yeptris/toml.h>
#endif

/* ASCII case-insensitive equality (portable: no strcasecmp/strnicmp). */
static int ieq(const char* a, const char* b) {
    while (*a != '\0' && *b != '\0') {
        char x = *a;
        char y = *b;
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x - 'A' + 'a');
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y - 'A' + 'a');
        }
        if (x != y) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* The format table: canonical name (the same word on the command line
 * and as a file extension) and an optional alias for both positions
 * ("" = none). One row per cli_format value, in enum order. */
static const struct {
    const char* name;
    const char* alt;
} fmt_table[CLI_FMT_COUNT] = {
    {"yaml", "yml"}, {"json", ""}, {"cbor", ""}, {"msgpack", "mp"}, {"toml", ""}, {"json5", ""},
};

static int format_matches(int i, const char* token) {
    return ieq(token, fmt_table[i].name) ||
           (fmt_table[i].alt[0] != '\0' && ieq(token, fmt_table[i].alt));
}

int cli_format_from_name(const char* name) {
    if (name == NULL || name[0] == '\0') {
        return -1;
    }
    for (int i = 0; i < CLI_FMT_COUNT; i++) {
        if (format_matches(i, name)) {
            return i;
        }
    }
    return -1;
}

const char* cli_format_name(cli_format fmt) {
    int i = (int)fmt;
    if (i < 0 || i >= CLI_FMT_COUNT) {
        return "?";
    }
    return fmt_table[i].name;
}

int cli_format_from_path(const char* path) {
    if (path == NULL) {
        return -1;
    }
    const char* slash = strrchr(path, '/');
    const char* base = slash != NULL ? slash + 1 : path;
    const char* dot = strrchr(base, '.');
    if (dot == NULL || dot[1] == '\0') {
        return -1;
    }
    const char* ext = dot + 1;
    for (int i = 0; i < CLI_FMT_COUNT; i++) {
        if (format_matches(i, ext)) {
            return i;
        }
    }
    return -1;
}

unsigned cli_format_caps(cli_format fmt) {
    switch (fmt) {
    case CLI_FMT_YAML:
        return CLI_FMT_READ | CLI_FMT_WRITE;
    case CLI_FMT_JSON:
        return CLI_FMT_READ | CLI_FMT_WRITE;
    case CLI_FMT_CBOR:
#if defined(YEPTRIS_WITH_CBOR)
        return CLI_FMT_READ | CLI_FMT_WRITE;
#else
        return 0;
#endif
    case CLI_FMT_MSGPACK:
#if defined(YEPTRIS_WITH_MSGPACK)
        return CLI_FMT_READ | CLI_FMT_WRITE;
#else
        return 0;
#endif
    case CLI_FMT_TOML:
#if defined(YEPTRIS_WITH_TOML)
        return CLI_FMT_READ | CLI_FMT_WRITE;
#else
        return 0;
#endif
    case CLI_FMT_JSON5:
        return CLI_FMT_READ;
    default:
        return 0;
    }
}

char* cli_read_all(FILE* f, size_t* len) {
    size_t cap = 4096;
    size_t used = 0;
    char* buf = malloc(cap);
    if (buf == NULL) {
        return NULL;
    }
    for (;;) {
        if (used == cap) {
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
        size_t got = fread(buf + used, 1, cap - used, f);
        used += got;
        if (got == 0) {
            if (ferror(f)) {
                free(buf);
                return NULL;
            }
            break;
        }
    }
    if (len != NULL) {
        *len = used;
    }
    return buf;
}

YeptrisDocument cli_load(const char* data, size_t len, cli_format fmt, YeptrisStatus* st) {
    if (st != NULL) {
        *st = YEPTRIS_OK;
    }
    switch (fmt) {
    case CLI_FMT_YAML:
        return yeptris_parse(data, len, st);
    case CLI_FMT_JSON:
        return yeptris_parse_json(data, len, st);
#if defined(YEPTRIS_WITH_CBOR)
    case CLI_FMT_CBOR:
        return yeptris_cbor_decode(data, len, 0, st);
#endif
#if defined(YEPTRIS_WITH_MSGPACK)
    case CLI_FMT_MSGPACK:
        return yeptris_msgpack_decode(data, len, 0, st);
#endif
#if defined(YEPTRIS_WITH_TOML)
    case CLI_FMT_TOML:
        return yeptris_toml_parse(data, len, 0, st);
#endif
    case CLI_FMT_JSON5:
        return yeptris_json5_parse(data, len, st);
    default:
        break;
    }
    if (st != NULL) {
        *st = YEPTRIS_ERROR_UNSUPPORTED;
    }
    return NULL;
}

char* cli_emit(YeptrisDocument doc, cli_format fmt, const cli_emit_options* opts, size_t* out_len) {
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (doc == NULL) {
        return NULL;
    }
    switch (fmt) {
    case CLI_FMT_YAML: {
        yeptris_emit_options eo;
        memset(&eo, 0, sizeof(eo));
        eo.size = (uint32_t)sizeof(eo);
        eo.block_fold = 1; /* the library default (Psych parity): fold at best_width */
        if (opts != NULL) {
            eo.canonical = opts->canonical;
            if (opts->width_set) {
                eo.best_width = opts->best_width;
            }
        }
        return yeptris_serialize_ex(doc, &eo, out_len);
    }
    case CLI_FMT_JSON:
        /* the fmt/convert JSON shape: pretty, two-space indent */
        return yeptris_serialize_json_pretty(doc, out_len, NULL, 0);
#if defined(YEPTRIS_WITH_CBOR)
    case CLI_FMT_CBOR: {
        uint32_t flags = (opts != NULL && opts->canonical) ? YEPTRIS_CBOR_CANONICAL : 0;
        return (char*)yeptris_cbor_encode(doc, flags, out_len);
    }
#endif
#if defined(YEPTRIS_WITH_MSGPACK)
    case CLI_FMT_MSGPACK: {
        uint32_t flags = (opts != NULL && opts->canonical) ? YEPTRIS_MSGPACK_CANONICAL : 0;
        return (char*)yeptris_msgpack_encode(doc, flags, out_len);
    }
#endif
#if defined(YEPTRIS_WITH_TOML)
    case CLI_FMT_TOML: {
        char* out = NULL;
        size_t n = 0;
        YeptrisStatus st = yeptris_toml_emit(doc, &out, &n);
        if (st != YEPTRIS_OK) {
            return NULL;
        }
        if (out_len != NULL) {
            *out_len = n;
        }
        return out;
    }
#endif
    default:
        break;
    }
    return NULL;
}

/* The byte faces put an "… byte N" offset in the message text where the
 * text faces carry line/col on the error channel. Pulls the first decimal
 * integer that follows "byte " out of `msg`. */
static int parse_byte_offset(const char* msg, size_t* out) {
    const char* p = msg != NULL ? strstr(msg, "byte ") : NULL;
    if (p == NULL) {
        return 0;
    }
    p += 5;
    if (*p < '0' || *p > '9') {
        return 0;
    }
    size_t v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (size_t)(*p - '0');
        p++;
    }
    *out = v;
    return 1;
}

static void offset_position(const char* data, size_t len, size_t off, uint32_t* line,
                            uint32_t* col) {
    if (off > len) {
        off = len;
    }
    uint32_t l = 1;
    uint32_t c = 1;
    for (size_t i = 0; i < off; i++) {
        if (data[i] == '\n') {
            l++;
            c = 1;
        } else {
            c++;
        }
    }
    *line = l;
    *col = c;
}

void cli_print_error(const char* name, const char* data, size_t len) {
    uint32_t line = 0;
    uint32_t col = 0;
    const char* msg = yeptris_last_error(&line, &col);
    if (msg == NULL) {
        msg = "";
    }
    if (line == 0 && data != NULL) {
        size_t off = 0;
        if (parse_byte_offset(msg, &off)) {
            offset_position(data, len, off, &line, &col);
        }
    }
    if (line > 0) {
        fprintf(stderr, "yeptris: %s:%u:%u: %s\n", name, line, col, msg);
    } else {
        fprintf(stderr, "yeptris: %s: %s\n", name, msg);
    }
}
