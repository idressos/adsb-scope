// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Waveshare ESP32-S3-Touch-AMOLED-1.8, hardware revisions V1 and V2.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

#define BOARD_LCD_W 368
#define BOARD_LCD_H 448

// RGB565 in the byte order the panel expects (big-endian on the wire).
#define BOARD_RGB565(r, g, b) \
    ((uint16_t)__builtin_bswap16((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))))

typedef enum {
    BOARD_REV_UNKNOWN,
    BOARD_REV_V1,  // SH8601 panel, FT3168 touch
    BOARD_REV_V2,  // CO5300 panel, CST820 touch
} board_revision_t;

// Resets the panel and touch, detects the revision, and starts the panel at zero
// brightness. Call once. Tries for a few seconds if a chip does not answer. `last_known` is
// used if everything but the touch chip works; it may be BOARD_REV_UNKNOWN.
esp_err_t board_init(board_revision_t last_known);

board_revision_t board_revision(void);
i2c_master_bus_handle_t board_i2c(void);
const char *board_revision_name(void);

// 0x00 to 0xFF.
esp_err_t board_set_brightness(uint8_t level);

// Inputs, for one task only. Both touch chips report in screen pixels. Errors mean that the
// chip did not answer; board_touch_reset may bring it back.
esp_err_t board_touch(bool *touching, int *x, int *y);
void board_touch_reset(void);
// How far the top edge, the right edge and the back point up, in thousandths of g. At rest
// the edge that is uppermost reads about 1000.
esp_err_t board_acceleration(int16_t mg[3]);
bool board_boot_button(void);                 // true while pressed

// Lying face up, the back reads about -1000.
#define BOARD_FACE_DOWN_SIGN 1

#define BOARD_STRIP_PIXELS (BOARD_LCD_H * 16)

// Drawing: get a strip, fill it with w x h pixels (up to BOARD_STRIP_PIXELS), push it. The
// push returns while the panel is still reading, and the next strip is a different buffer,
// so one can be filled while the other is sent. x, y, w and h must be even: both panel
// controllers address pixels in pairs.
uint16_t *board_strip(void);
esp_err_t board_push(int x, int y, int w, int h);
