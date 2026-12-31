// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Reads values out of the one-line, flat, escape-free JSON of /flight (docs/PROTOCOL.md)
// without building a tree.
#pragma once

#include <stdbool.h>
#include <stddef.h>

// Copies the value of `key`, cut to fit. A text comes without its quotes, a number as
// written, null as "". False if the key is not there.
bool flat_json_get(const char *json, const char *key, char *out, size_t size);
