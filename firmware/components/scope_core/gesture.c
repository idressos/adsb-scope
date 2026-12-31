// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "gesture.h"

#include <stdlib.h>

enum { UNDECIDED, HORIZONTAL, VERTICAL };

#define SLIDE_PX      20
#define TAP_PX        14
#define TAP_US        700000
#define LIFT_US       45000    // the chip sometimes misses a sample in the middle of a touch
#define DEBOUNCE_US   30000
#define LONG_PRESS_US 800000

gesture_t gesture_feed(gesture_state_t *s, int64_t now, bool touching, int x, int y)
{
    gesture_t result = {GESTURE_NONE, s->start_x, s->start_y};
    if (!touching) {
        if (s->down && now - s->last_us >= LIFT_US) {
            s->down = false;
            if (s->mode == UNDECIDED && s->farthest <= TAP_PX && s->last_us - s->down_us <= TAP_US) {
                result.type = GESTURE_TAP;
            }
        }
        return result;
    }
    s->last_us = now;
    if (!s->down) {
        *s = (gesture_state_t) {
            .down = true, .start_x = (int16_t)x, .start_y = (int16_t)y, .anchor_y = (int16_t)y, .down_us = now, .last_us = now,
        };
        return result;
    }
    const int dx = x - s->start_x, dy = y - s->start_y;
    const int farthest = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
    s->farthest = farthest > s->farthest ? (int16_t)farthest : s->farthest;
    if (s->mode == UNDECIDED) {
        if (abs(dx) >= SLIDE_PX && 2 * abs(dx) > 3 * abs(dy)) {
            s->mode = HORIZONTAL;
            s->anchor_x = (int16_t)x;  // count from here, so that nothing jumps
        }
        if (abs(dy) >= GESTURE_STEP_PX && abs(dy) > abs(dx)) {
            s->mode = VERTICAL;
        }
    }
    if (s->mode == HORIZONTAL && x != s->anchor_x) {
        result = (gesture_t) {GESTURE_SLIDE, (int16_t)(x - s->anchor_x), (int16_t)y};
        s->anchor_x = (int16_t)x;
    }
    if (s->mode == VERTICAL && abs(y - s->anchor_y) >= GESTURE_STEP_PX) {
        const bool up = y < s->anchor_y;
        s->anchor_y += up ? -GESTURE_STEP_PX : GESTURE_STEP_PX;
        result.type = up ? GESTURE_STEP_UP : GESTURE_STEP_DOWN;
    }
    return result;
}

button_event_t button_feed(button_state_t *s, int64_t now, bool pressed)
{
    if (pressed != s->pressed) {
        const int64_t held = now - s->since_us;
        const bool was_short = s->pressed && !s->reported && held >= DEBOUNCE_US;
        *s = (button_state_t) {.pressed = pressed, .since_us = now};
        return was_short ? BUTTON_SHORT : BUTTON_NONE;
    }
    if (pressed && !s->reported && now - s->since_us >= LONG_PRESS_US) {
        s->reported = true;
        return BUTTON_LONG;
    }
    return BUTTON_NONE;
}
