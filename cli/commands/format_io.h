/* format_io.h — the CLI's shared format glue for convert / validate / fmt:
 * the format-name table, extension inference, whole-stream reading, the
 * parse loader and the emit dispatch. CLI layer only: every operation
 * goes through the public engine API (parse.h, json.h, emit.h, cbor.h,
 * msgpack.h, toml.h). */
#ifndef YEPTRIS_CLI_FORMAT_IO_H
#define YEPTRIS_CLI_FORMAT_IO_H

#include <stddef.h>
#include <stdio.h>

#include <yeptris.h>
#include <yeptris/json.h>

/* The handled wire formats. CBOR, MessagePack and TOML compile in only
 * when the engine was built with their YEPTRIS_WITH_* option; JSON5 is
 * input-only (its parse face has no emit). */
typedef enum cli_format {
    CLI_FMT_YAML = 0,
    CLI_FMT_JSON,
    CLI_FMT_CBOR,
    CLI_FMT_MSGPACK,
    CLI_FMT_TOML,
    CLI_FMT_JSON5,
    CLI_FMT_COUNT
} cli_format;

/* Capability bits of cli_format_caps. */
#define CLI_FMT_READ 1u
#define CLI_FMT_WRITE 2u

/* Name -> format ("yaml"/"yml", "json", "cbor", "msgpack"/"mp", "toml",
 * "json5"), case-insensitive; -1 when unknown. */
int cli_format_from_name(const char* name);

/* Canonical lowercase name of a format ("yaml", "json", ...). */
const char* cli_format_name(cli_format fmt);

/* Infer the format from a path's extension, or -1 when there is none we
 * know (no extension, or another suffix). */
int cli_format_from_path(const char* path);

/* CLI_FMT_READ / CLI_FMT_WRITE bits the current build supports: CBOR,
 * MessagePack and TOML compile in only when the engine was built with
 * them (YEPTRIS_WITH_CBOR / _MSGPACK / _TOML). */
unsigned cli_format_caps(cli_format fmt);

/* Reads the whole stream into a malloc'd buffer (caller frees; always
 * non-NULL on success, even for an empty stream). *len receives the byte
 * count. NULL on allocation or read failure. */
char* cli_read_all(FILE* f, size_t* len);

/* Parses `data` as `fmt` through the public face for that format. The
 * buffer must outlive the returned document (scalar views borrow it).
 * NULL with *st == YEPTRIS_OK is an empty stream; NULL with another
 * status is a parse failure (yeptris_last_error carries the why). */
YeptrisDocument cli_load(const char* data, size_t len, cli_format fmt, YeptrisStatus* st);

/* Emit knobs for the text formats. `canonical` and `best_width` are the
 * YAML emitter's size-versioned options (they select the CBOR/MessagePack
 * canonical profile on the binary faces when those surfaces are built). */
typedef struct cli_emit_options {
    int canonical;
    int best_width; /* YAML fold column: 0 = library default, < 0 = never */
    int width_set;
} cli_emit_options;

/* Serializes `doc` as `fmt` into a malloc'd buffer (caller frees with
 * free()), *out_len receives the byte count. YAML emits the document
 * set; JSON emits the pretty 2-space shape; TOML emits the first root
 * as TOML 1.0.0 text; CBOR/MessagePack encode the first root (callers
 * gate multi-document streams before calling). NULL on failure
 * (yeptris_last_error carries the engine's reason). */
char* cli_emit(YeptrisDocument doc, cli_format fmt, const cli_emit_options* opts, size_t* out_len);

/* Prints "yeptris: <name>[:<line>:<col>]: <message>" for the engine's
 * last error. The binary faces (strict JSON, CBOR, encoding) report a
 * byte offset inside the message where the text faces carry line/col;
 * when the engine's line is 0 the offset is turned into a 1-based
 * line:col against `data` (may be NULL, then the offset is not used). */
void cli_print_error(const char* name, const char* data, size_t len);

#endif /* YEPTRIS_CLI_FORMAT_IO_H */
