// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Which way up the board is held, and what that does to coordinates and pixels. "Panel"
// coordinates are fixed to the glass, 368 x 448. "Screen" coordinates are what the user sees:
// 448 x 368 when the board lies on its side.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PANEL_W 368
#define PANEL_H 448

// Named after the edge of the glass that is on top.
typedef enum { TOP_UP, LEFT_UP, BOTTOM_UP, RIGHT_UP } orientation_t;

typedef struct {
    orientation_t current, candidate;
    int64_t since_us;
} orientation_state_t;

// Feed accelerometer readings in thousandths of g: how far the top edge and the right edge
// point up. True when `current` has just changed.
// Lying flat gives no direction, so the last one stays.
bool orientation_feed(orientation_state_t *state, int64_t now, int top_mg, int right_mg);

static inline bool orientation_is_wide(orientation_t o)
{
    return o == LEFT_UP || o == RIGHT_UP;
}

void orientation_to_screen(orientation_t o, int *x, int *y);  // from panel coordinates

// Where a screen rectangle lies on the panel.
void orientation_rect_to_panel(orientation_t o, int *x, int *y, int *w, int *h);

// Turns w x h pixels as seen on the screen into the order the panel wants for that rectangle.
void orientation_turn_pixels(orientation_t o, const uint16_t *screen, int w, int h, uint16_t *panel);
