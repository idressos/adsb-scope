// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Hands frames and details from the network task to the renderer, so that neither ever waits
// for the other.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "scope_proto.h"

typedef enum {
    LINK_NOT_SET_UP,
    LINK_JOINING,       // looking for the Wi-Fi network
    LINK_JOIN_FAILED,
    LINK_NO_SERVER,     // on the network, but the server does not answer
    LINK_UP,
} link_state_t;

typedef struct {
    _Alignas(4) uint8_t bytes[SCOPE_PROTO_MAX_FRAME];
    size_t  length;
    int64_t received_us;
    bool    new_link;
} link_frame_t;

typedef struct {
    link_state_t state;
    char     detail[48];   // for people: what is wrong
    uint32_t reconnects;   // times the link was lost and made again
    uint32_t polls, failures;
    int64_t  alive_us;     // when the server last answered
} link_status_t;

#define LINK_DETAIL_MAX 1024

typedef struct {
    uint32_t icao;
    bool     found;                      // false: the server does not know this aircraft
    char     json[LINK_DETAIL_MAX + 1];  // the body of /flight, see docs/PROTOCOL.md
} link_detail_t;

void link_init(void);

// Which aircraft the renderer wants details of (0 for none), and whether it wants anything
// at all: while the screen is off the network task stays connected but stops asking.
void link_select(uint32_t icao);
uint32_t link_selected(void);
void link_set_paused(bool paused);
bool link_paused(void);

void link_put_detail(uint32_t icao, const char *json, size_t length);  // NULL if not found
bool link_take_detail(link_detail_t *detail);                         // true if it is new

// The body of /airspace.json.
void link_put_airspace(const char *json, size_t length);
bool link_take_airspace(char json[LINK_DETAIL_MAX + 1]);  // true if it is new

// For the network task. link_back_buffer is private to it until link_publish hands it over.
link_frame_t *link_back_buffer(void);
void link_publish(void);
void link_set_state(link_state_t state, const char *detail);
void link_note_poll(bool answered, int64_t now);

// For the renderer. Returns the newest frame, or NULL if there has been none since the last
// call. It stays valid until the next call.
const link_frame_t *link_take(void);

link_status_t link_status(void);
