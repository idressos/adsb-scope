// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "scope_http.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#define TIMEOUT_S 3

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

void scope_http_init(scope_http_t *http)
{
    memset(http, 0, sizeof(*http));
    http->socket = -1;
}

void scope_http_close(scope_http_t *http)
{
    if (http->socket >= 0) {
        close(http->socket);
        http->socket = -1;
    }
}

static bool failed(scope_http_t *http, const char *why)
{
    http->error = why;
    scope_http_close(http);
    return false;
}

static bool open_connection(scope_http_t *http, const char *host, uint16_t port)
{
    char service[6];
    snprintf(service, sizeof(service), "%u", port);
    const struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *address = NULL;
    if (getaddrinfo(host, service, &hints, &address) != 0 || !address) {
        return failed(http, "server name not found");
    }
    http->socket = socket(address->ai_family, address->ai_socktype, 0);
    if (http->socket < 0) {
        freeaddrinfo(address);
        return failed(http, "no socket available");
    }
    // Connect without blocking, because the default timeout is over a minute.
    fcntl(http->socket, F_SETFL, fcntl(http->socket, F_GETFL, 0) | O_NONBLOCK);
    const int started = connect(http->socket, address->ai_addr, address->ai_addrlen);
    const int reason = errno;
    freeaddrinfo(address);
    if (started != 0) {
        if (reason != EINPROGRESS) {
            return failed(http, "server unreachable");
        }
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(http->socket, &writable);
        struct timeval limit = {.tv_sec = TIMEOUT_S};
        if (select(http->socket + 1, NULL, &writable, NULL, &limit) != 1) {
            return failed(http, "server not answering");
        }
        int result = 0;
        socklen_t size = sizeof(result);
        getsockopt(http->socket, SOL_SOCKET, SO_ERROR, &result, &size);
        if (result != 0) {
            // lwIP reports a refused connection as a reset.
            return failed(http, result == ECONNREFUSED || result == ECONNRESET ? "server not running" : "server unreachable");
        }
    }
    fcntl(http->socket, F_SETFL, fcntl(http->socket, F_GETFL, 0) & ~O_NONBLOCK);
    const struct timeval limit = {.tv_sec = TIMEOUT_S};
    setsockopt(http->socket, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    setsockopt(http->socket, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
    const int on = 1;
    setsockopt(http->socket, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    http->connects++;
    return true;
}

// Copies the value of a header, or leaves `out` empty.
static void header_value(const char *headers, const char *name, char *out, size_t size)
{
    const size_t length = strlen(name);
    out[0] = '\0';
    for (const char *line = strstr(headers, "\r\n"); line; line = strstr(line, "\r\n")) {
        line += 2;
        if (strncasecmp(line, name, length) == 0 && line[length] == ':') {
            line += length + 1;
            line += strspn(line, " ");
            size_t n = strcspn(line, "\r");
            n = n < size ? n : 0;  // too long to be ours
            memcpy(out, line, n);
            out[n] = '\0';
            return;
        }
    }
}

typedef enum { ANSWERED, NO_ANSWER, BROKEN } exchange_t;

// NO_ANSWER means not one byte came back, which on a kept connection usually means that the
// server had closed it.
static exchange_t exchange(scope_http_t *http, const char *host, uint16_t port, const char *path, bool use_etag, int *status)
{
    char request[700];
    const bool ask = use_etag && http->etag[0];
    const int length = snprintf(request, sizeof(request),
        "GET %s HTTP/1.1\r\nHost: %s:%u\r\n%s%s%s\r\n", path, host, port,
        ask ? "If-None-Match: " : "", ask ? http->etag : "", ask ? "\r\n" : "");
    if (length >= (int)sizeof(request) || send(http->socket, request, length, MSG_NOSIGNAL) != length) {
        http->error = "connection lost";
        return NO_ANSWER;
    }

    size_t have = 0;
    char *end = NULL;
    while (!end) {
        if (have == sizeof(http->headers) - 1) {
            http->error = "not a scope server";
            return BROKEN;
        }
        const ssize_t n = recv(http->socket, http->headers + have, sizeof(http->headers) - 1 - have, 0);
        if (n <= 0) {
            http->error = n == 0 ? "connection lost" : "server not answering";
            return have == 0 && n == 0 ? NO_ANSWER : BROKEN;
        }
        have += n;
        http->headers[have] = '\0';
        end = strstr(http->headers, "\r\n\r\n");
    }
    if (sscanf(http->headers, "HTTP/1.%*c %d", status) != 1) {
        http->error = "not a scope server";
        return BROKEN;
    }
    end[2] = '\0';
    const char *extra = end + 4;
    size_t received = have - (size_t)(extra - http->headers);

    char value[48];
    header_value(http->headers, "Content-Length", value, sizeof(value));
    const size_t expected = *status == 304 ? 0 : strtoul(value, NULL, 10);
    if ((*status == 200 || *status == 404) && (value[0] == '\0' || expected >= sizeof(http->body))) {
        http->error = "not a scope server";
        return BROKEN;
    }
    if (*status != 200 && *status != 304 && *status != 404) {
        http->error = "server error";
        return BROKEN;
    }
    if (received > expected) {
        http->error = "not a scope server";
        return BROKEN;
    }
    memcpy(http->body, extra, received);
    while (received < expected) {
        const ssize_t n = recv(http->socket, http->body + received, expected - received, 0);
        if (n <= 0) {
            http->error = "connection lost";
            return BROKEN;
        }
        received += n;
    }
    http->body_length = received;
    http->body[received] = 0;
    if (*status == 200 && use_etag) {
        header_value(http->headers, "ETag", http->etag, sizeof(http->etag));
    }
    header_value(http->headers, "Connection", value, sizeof(value));
    if (strcasecmp(value, "close") == 0) {
        scope_http_close(http);
    }
    return ANSWERED;
}

scope_http_result_t scope_http_fetch(scope_http_t *http, const char *host, uint16_t port, const char *path, bool use_etag)
{
    http->error = NULL;
    http->new_link = false;
    for (int attempt = 0; attempt < 2; attempt++) {
        const bool reused = http->socket >= 0;
        if (!reused) {
            http->etag[0] = '\0';  // it may be a different server now
            http->new_link = true;
            if (!open_connection(http, host, port)) {
                return SCOPE_HTTP_FAILED;
            }
        }
        int status = 0;
        const exchange_t result = exchange(http, host, port, path, use_etag, &status);
        if (result == ANSWERED) {
            return status == 304 ? SCOPE_HTTP_UNCHANGED : status == 404 ? SCOPE_HTTP_NOT_FOUND : SCOPE_HTTP_BODY;
        }
        http->etag[0] = '\0';
        scope_http_close(http);
        if (!reused || result == BROKEN) {
            break;
        }
    }
    return SCOPE_HTTP_FAILED;
}
