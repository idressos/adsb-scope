// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "orientation.h"

#include <stdlib.h>

#define TILT_MG   450     // how far an edge must be raised, about 27 degrees
#define MARGIN_MG 200     // and how much more than the edge beside it
#define HOLD_US   400000

bool orientation_feed(orientation_state_t *s, int64_t now, int top_mg, int right_mg)
{
    orientation_t seen = s->current;
    if (abs(top_mg) > TILT_MG && abs(top_mg) > abs(right_mg) + MARGIN_MG) {
        seen = top_mg > 0 ? TOP_UP : BOTTOM_UP;
    } else if (abs(right_mg) > TILT_MG && abs(right_mg) > abs(top_mg) + MARGIN_MG) {
        seen = right_mg > 0 ? RIGHT_UP : LEFT_UP;
    }
    if (seen == s->current || seen != s->candidate) {
        s->candidate = seen;
        s->since_us = now;
        return false;
    }
    if (now - s->since_us < HOLD_US) {
        return false;
    }
    s->current = seen;
    return true;
}

void orientation_to_screen(orientation_t o, int *x, int *y)
{
    const int px = *x, py = *y;
    switch (o) {
    case TOP_UP:
        break;
    case LEFT_UP:
        *x = PANEL_H - 1 - py;
        *y = px;
        break;
    case BOTTOM_UP:
        *x = PANEL_W - 1 - px;
        *y = PANEL_H - 1 - py;
        break;
    case RIGHT_UP:
        *x = py;
        *y = PANEL_W - 1 - px;
        break;
    }
}

void orientation_rect_to_panel(orientation_t o, int *x, int *y, int *w, int *h)
{
    const int sx = *x, sy = *y, sw = *w, sh = *h;
    switch (o) {
    case TOP_UP:
        break;
    case LEFT_UP:
        *x = sy;
        *y = PANEL_H - sx - sw;
        *w = sh;
        *h = sw;
        break;
    case BOTTOM_UP:
        *x = PANEL_W - sx - sw;
        *y = PANEL_H - sy - sh;
        break;
    case RIGHT_UP:
        *x = PANEL_W - sy - sh;
        *y = sx;
        *w = sh;
        *h = sw;
        break;
    }
}

void orientation_turn_pixels(orientation_t o, const uint16_t *screen, int w, int h, uint16_t *panel)
{
    // For each screen pixel in reading order, the step to its place on the panel.
    int start, right, down;
    switch (o) {
    case LEFT_UP:   start = (w - 1) * h; right = -h; down = 1;  break;
    case BOTTOM_UP: start = w * h - 1;   right = -1; down = -w; break;
    case RIGHT_UP:  start = h - 1;       right = h;  down = -1; break;
    default:        start = 0;           right = 1;  down = w;  break;
    }
    for (int y = 0; y < h; y++) {
        uint16_t *out = panel + start + y * down;
        for (int x = 0; x < w; x++, out += right) {
            *out = *screen++;
        }
    }
}
