// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Firmware updates pulled from the server. An image is accepted only if it is signed with the
// same key as the running one, and kept only if it proves that it works.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "scope_http.h"

// Call once at boot, before the network: notes whether the last update was undone.
void update_check_last(void);

// Call now and then from the main task. A new image is on probation until it has drawn the
// screen and heard from the server; after five minutes without that it is undone.
void update_check_probation(bool drawing, bool heard_from_server);

// Call from the network task while connected. Looks for a new image once an hour, or right
// away after update_look_now, and installs it. Does not return if it did.
void update_poll(scope_http_t *http, const char *host, uint16_t port);
void update_look_now(void);

const char *update_own_id(void);  // of the running image, as the server names images
int update_progress(void);  // percent while installing, else -1
