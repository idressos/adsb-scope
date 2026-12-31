// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Fetches from the server over one connection that is kept open. Plain sockets and no
// allocation of its own, so it can poll once a second for years.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "scope_proto.h"

#define SCOPE_HTTP_HEADERS_MAX 768

typedef struct {
    int      socket;           // -1 when closed
    char     etag[48];
    uint32_t connects;
    const char *error;         // why the last fetch failed
    _Alignas(4) uint8_t body[SCOPE_PROTO_MAX_FRAME + 1];  // ends with a zero, for text
    size_t   body_length;
    bool     new_link;         // this answer is the first on its connection
    char     headers[SCOPE_HTTP_HEADERS_MAX];
} scope_http_t;

typedef enum { SCOPE_HTTP_BODY, SCOPE_HTTP_UNCHANGED, SCOPE_HTTP_NOT_FOUND, SCOPE_HTTP_FAILED } scope_http_result_t;

void scope_http_init(scope_http_t *http);
void scope_http_close(scope_http_t *http);

// Blocks for a few seconds at most, plus name lookup if host is not an address. With
// `use_etag` the answer may be SCOPE_HTTP_UNCHANGED; use it for one path only.
scope_http_result_t scope_http_fetch(scope_http_t *http, const char *host, uint16_t port, const char *path, bool use_etag);
