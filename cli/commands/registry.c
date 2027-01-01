/* registry.c — the command table. Adding a command = one row here. */

#include "commands.h"

int yeptris_cmd_version(int argc, char** argv);
int yeptris_cmd_capabilities(int argc, char** argv);
int yeptris_cmd_query(int argc, char** argv);
int yeptris_cmd_convert(int argc, char** argv);
int yeptris_cmd_validate(int argc, char** argv);
int yeptris_cmd_fmt(int argc, char** argv);
int yeptris_cmd_jsonpath(int argc, char** argv);
int yeptris_cmd_cddl(int argc, char** argv);

const yeptris_command yeptris_command_table[] = {
    {"version", "yeptris version", "Print the library and CLI version.", yeptris_cmd_version},
    {"capabilities", "yeptris capabilities",
     "Print the library build's capability manifest as one line of JSON.",
     yeptris_cmd_capabilities},
    {"query", "yeptris query <expr> [file]",
     "Evaluate a JMESPath expression over a JSON or YAML file (or stdin).", yeptris_cmd_query},
    {"convert", "yeptris convert [--from FMT] [--to FMT] [--canonical] [file]",
     "Convert between yaml/json/cbor/msgpack/toml input; --canonical emits the deterministic form.",
     yeptris_cmd_convert},
    {"validate", "yeptris validate --schema <schema.json> [--format FMT] [file]",
     "Validate a document against a JSON Schema (exit 0 valid, 1 invalid, 2 usage).",
     yeptris_cmd_validate},
    {"fmt", "yeptris fmt [--width N] [--canonical] [file]",
     "Re-emit a YAML/JSON/TOML/CBOR/MessagePack document in its own format (exit 0 ok, 1 error, 2 "
     "usage).",
     yeptris_cmd_fmt},
    {"jsonpath", "yeptris jsonpath <query> [file]",
     "Evaluate an RFC 9535 JSONPath query over a JSON or YAML file (or stdin).",
     yeptris_cmd_jsonpath},
#if defined(YEPTRIS_WITH_CBOR)
    {"cddl", "yeptris cddl --schema <schema.cddl> [--format FMT] [file]",
     "Validate a CBOR document against a CDDL specification (exit 0 valid, 1 invalid, 2 usage).",
     yeptris_cmd_cddl},
#endif
};

const size_t yeptris_command_count =
    sizeof(yeptris_command_table) / sizeof(yeptris_command_table[0]);
