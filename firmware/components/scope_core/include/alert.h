// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Decides when to raise an alarm, and about what. Plain C, tested on a PC.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "scope_core.h"

// In rising order of importance.
typedef enum { ALERT_NONE, ALERT_WATCHLIST, ALERT_ORBITING, ALERT_DESCENT, ALERT_SQUAWK } alert_kind_t;

typedef struct {
    bool squawk, watchlist, rapid_descent, orbiting;
} alert_enabled_t;

typedef struct {
    alert_kind_t kind;
    uint32_t icao;
    uint16_t code;     // 7500, 7600 or 7700 for ALERT_SQUAWK
    char     name[9];
} alert_t;

#define ALERT_REMEMBERED 32

typedef struct {
    alert_t active;
    struct {
        uint32_t     icao;
        alert_kind_t kind;
        uint16_t     code;
        int64_t      seen_us;
    } handled[ALERT_REMEMBERED];  // acknowledged: not raised again while it goes on
} alert_state_t;

// True when there is a new alarm to show and sound. With an old feed nothing new is raised:
// a false emergency from delayed data is worse than none.
bool alert_update(alert_state_t *state, const scope_core_t *core, const alert_enabled_t *enabled, bool feed_is_fresh, int64_t now);

// The user has seen it.
void alert_acknowledge(alert_state_t *state, int64_t now);

const char *alert_title(const alert_t *alert);  // "EMERGENCY", "RADIO FAILURE", ...
