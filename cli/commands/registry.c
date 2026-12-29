/* registry.c — the command table. Adding a command = one row here. */

#include "commands.h"

int yeptris_cmd_version(int argc, char** argv);
int yeptris_cmd_query(int argc, char** argv);
int yeptris_cmd_jsonpath(int argc, char** argv);

const yeptris_command yeptris_command_table[] = {
    {"version", "yeptris version", "Print the library and CLI version.", yeptris_cmd_version},
    {"query", "yeptris query <expr> [file]",
     "Evaluate a JMESPath expression over a JSON or YAML file (or stdin).", yeptris_cmd_query},
    {"jsonpath", "yeptris jsonpath <query> [file]",
     "Evaluate an RFC 9535 JSONPath query over a JSON or YAML file (or stdin).",
     yeptris_cmd_jsonpath},
};

const size_t yeptris_command_count =
    sizeof(yeptris_command_table) / sizeof(yeptris_command_table[0]);
