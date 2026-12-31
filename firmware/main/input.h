// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Touch, the BOOT button and the motion sensor, as events for the renderer.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    INPUT_TAP,          // at x, y
    INPUT_SLIDE,        // sideways drag by x pixels
    INPUT_STEP_UP,
    INPUT_STEP_DOWN,
    INPUT_BUTTON,
    INPUT_BUTTON_LONG,
    INPUT_MOVED,        // the board was picked up or knocked
    INPUT_FACE_DOWN,
    INPUT_FACE_UP,
    INPUT_TURNED,       // x is the new orientation_t; later coordinates are in it
} input_type_t;

typedef struct {
    input_type_t type;
    int16_t x, y;
} input_event_t;

void input_start(void);

// When off, the picture stays upright in the normal position.
void input_set_auto_rotate(bool on);

// For the console: keep this orientation_t whatever the sensor says. -1 ends that.
void input_force_orientation(int orientation);

// False if nothing has happened. Never waits.
bool input_take(input_event_t *event);

// For the console: put an event in as if it had happened.
void input_inject(input_event_t event);

// Latest readings, for diagnostics.
typedef struct {
    int16_t  mg[3];
    uint32_t touch_errors, touch_resets;
    int16_t  last_x, last_y;
} input_status_t;
input_status_t input_status(void);
