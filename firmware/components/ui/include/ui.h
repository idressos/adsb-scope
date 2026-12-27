// Drawing into one full-screen canvas in PSRAM, then sending parts of it to the panel.
// One task only.
#pragma once

#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint8_t width, height, stride;
    const uint8_t *data;
} font_t;

extern const font_t font_small;  // 16 px
extern const font_t font_body;   // 20 px
extern const font_t font_title;  // 28 px bold

// The glass has rounded corners. Text inside this margin is never cut off.
#define UI_MARGIN 24

#define UI_WHITE UI_RGB(255, 255, 255)
#define UI_GREY  UI_RGB(150, 160, 170)
#define UI_GREEN UI_RGB(90, 220, 120)
#define UI_AMBER UI_RGB(255, 180, 60)
#define UI_RED   UI_RGB(255, 90, 80)
#define UI_RGB(r, g, b) ((uint32_t)(r) << 16 | (uint32_t)(g) << 8 | (uint32_t)(b))

esp_err_t ui_init(void);
void ui_clear(void);

// Draws on black and returns the x after the last character. Stops at the right margin.
// Text is UTF-8; characters the font lacks appear as '?'.
int ui_text(int x, int y, const font_t *font, uint32_t color, const char *text);

// Breaks at spaces to stay inside the margins, for at most max_lines. Returns the y below.
int ui_text_wrapped(int y, const font_t *font, uint32_t color, const char *text, int max_lines);

esp_err_t ui_show(void);
