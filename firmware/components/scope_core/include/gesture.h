// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Turns raw touch samples and button levels into what the user meant. Plain C, tested on a PC.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    GESTURE_NONE,
    GESTURE_TAP,          // at x, y
    GESTURE_SLIDE,        // a sideways drag moved by x pixels since the last one
    GESTURE_STEP_UP,      // one for every GESTURE_STEP_PX of a vertical drag
    GESTURE_STEP_DOWN,
} gesture_type_t;

#define GESTURE_STEP_PX 32

typedef struct {
    gesture_type_t type;
    int16_t x, y;
} gesture_t;

typedef struct {
    bool    down;
    uint8_t mode;               // undecided, horizontal or vertical
    int16_t start_x, start_y;
    int16_t anchor_x, anchor_y;
    int16_t farthest;
    int64_t down_us, last_us;   // when the touch began and was last seen
} gesture_state_t;

// Call for every sample, touched or not. At most one gesture comes out per call.
gesture_t gesture_feed(gesture_state_t *state, int64_t now, bool touching, int x, int y);

typedef enum { BUTTON_NONE, BUTTON_SHORT, BUTTON_LONG } button_event_t;

typedef struct {
    bool    pressed, reported;
    int64_t since_us;
} button_state_t;

// A long press is reported while still held, a short one on release.
button_event_t button_feed(button_state_t *state, int64_t now, bool pressed);
