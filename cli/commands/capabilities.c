/* capabilities.c — `yeptris capabilities`: print the build manifest (JSON). */

#include <stdio.h>

#include <yeptris.h>

#include "commands.h"

int yeptris_cmd_capabilities(int argc, char** argv) {
    (void)argc;
    (void)argv;
    printf("%s\n", yeptris_capabilities_json());
    return 0;
}
