// The link to the server. Whichever transport is in use (Wi-Fi now, BLE later) puts frames
// in here and the renderer takes them out; neither knows the other.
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

void link_init(void);

// For the transport. link_back_buffer is private to it until link_publish hands it over.
link_frame_t *link_back_buffer(void);
void link_publish(void);
void link_set_state(link_state_t state, const char *detail);
void link_note_poll(bool answered, int64_t now);

// For the renderer. Returns the newest frame, or NULL if there has been none since the last
// call. It stays valid until the next call.
const link_frame_t *link_take(void);

link_status_t link_status(void);
