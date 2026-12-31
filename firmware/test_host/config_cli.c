// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Reads one config.json per NUL-terminated block on stdin. For each, prints OK followed by
// the rewritten file, or ERR and the reason. Blocks in the output also end with NUL.
// With "defaults" as an argument, prints the default file.
#include <stdio.h>
#include <string.h>

#include "config.h"

int main(int argc, char **argv)
{
    static char text[CONFIG_JSON_MAX + 1], out[CONFIG_JSON_MAX + 1];
    char err[CONFIG_ERR_MAX];
    config_t config;
    if (argc > 1 && strcmp(argv[1], "defaults") == 0) {
        config_defaults(&config);
        fwrite(out, 1, config_write(&config, out, sizeof(out)), stdout);
        return 0;
    }
    size_t n = 0;
    for (int c; (c = getchar()) != EOF;) {
        text[n++] = (char)c;
        if (c == '\0') {
            if (config_parse(text, &config, err)) {
                config_write(&config, out, sizeof(out));
                printf("OK %s", out);
            } else {
                printf("ERR %s", err);
            }
            putchar('\0');
            n = 0;
        } else if (n > CONFIG_JSON_MAX) {
            return 1;
        }
    }
    return 0;
}
