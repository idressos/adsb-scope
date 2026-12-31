// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "flat_json.h"

#include <string.h>

bool flat_json_get(const char *json, const char *key, char *out, size_t size)
{
    const size_t key_length = strlen(key);
    out[0] = '\0';
    const char *p = json;
    // Step from one "key":value pair to the next, so that text inside a value is never
    // taken for a key.
    while ((p = strchr(p, '"'))) {
        const char *name = p + 1;
        const char *name_end = strchr(name, '"');
        if (!name_end || name_end[1] != ':') {
            return false;
        }
        const char *value = name_end + 2;
        const bool text = *value == '"';
        value += text;
        const size_t length = strcspn(value, text ? "\"" : ",}");
        if (value[length] == '\0') {
            return false;
        }
        if ((size_t)(name_end - name) == key_length && memcmp(name, key, key_length) == 0) {
            if (!text && strncmp(value, "null", 4) == 0) {
                return true;
            }
            const size_t n = length < size - 1 ? length : size - 1;
            memcpy(out, value, n);
            out[n] = '\0';
            return true;
        }
        p = value + length + text;
    }
    return false;
}
