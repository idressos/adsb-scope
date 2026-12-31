// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "ui.h"

#include <stdbool.h>
#include <string.h>

#include "board.h"
#include "esp_heap_caps.h"

static uint16_t *s_canvas;
static int s_width = BOARD_LCD_W, s_height = BOARD_LCD_H;

esp_err_t ui_init(void)
{
    s_canvas = heap_caps_calloc(BOARD_LCD_W * BOARD_LCD_H, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    return s_canvas ? ESP_OK : ESP_ERR_NO_MEM;
}

void ui_set_size(int width, int height)
{
    s_width = width;
    s_height = height;
    ui_clear();
}

int ui_width(void)
{
    return s_width;
}

int ui_height(void)
{
    return s_height;
}

void ui_clear(void)
{
    memset(s_canvas, 0, s_width * s_height * sizeof(uint16_t));
}

void ui_clear_rect(int x, int y, int w, int h)
{
    for (int row = y; row < y + h; row++) {
        memset(s_canvas + row * s_width + x, 0, w * sizeof(uint16_t));
    }
}

void ui_pixel(int x, int y, uint32_t color)
{
    s_canvas[y * s_width + x] = BOARD_RGB565(color >> 16 & 0xFF, color >> 8 & 0xFF, color & 0xFF);
}

const uint16_t *ui_canvas(void)
{
    return s_canvas;
}

// Reads one UTF-8 character and returns its place in the font.
int ui_glyph(const char **text)
{
    static const uint16_t extra[] = {0x00B0, 0x2191, 0x2193, 0x2192};
    const uint8_t *p = (const uint8_t *)*text;
    uint32_t code = *p++;
    if (code >= 0xC0) {
        int more = code >= 0xF0 ? 3 : code >= 0xE0 ? 2 : 1;
        code &= 0x3F >> more;
        while (more-- > 0 && (*p & 0xC0) == 0x80) {
            code = code << 6 | (*p++ & 0x3F);
        }
    }
    *text = (const char *)p;
    if (code >= 32 && code < 127) {
        return (int)code - 32;
    }
    for (int i = 0; i < 4; i++) {
        if (code == extra[i]) {
            return 95 + i;
        }
    }
    return '?' - 32;
}

int ui_text_length(const char *text)
{
    int length = 0;
    while (*text) {
        ui_glyph(&text);
        length++;
    }
    return length;
}

int ui_text(int x, int y, const font_t *font, uint32_t color, const char *text)
{
    uint16_t shade[16];
    for (int i = 0; i < 16; i++) {
        shade[i] = BOARD_RGB565((color >> 16 & 0xFF) * i / 15, (color >> 8 & 0xFF) * i / 15, (color & 0xFF) * i / 15);
    }
    while (*text && x >= 0 && y >= 0 && x + font->width <= s_width && y + font->height <= s_height) {
        const uint8_t *row = font->data + ui_glyph(&text) * font->height * font->stride;
        for (int gy = 0; gy < font->height; gy++, row += font->stride) {
            uint16_t *out = s_canvas + (y + gy) * s_width + x;
            for (int gx = 0; gx < font->width; gx++) {
                out[gx] = shade[gx & 1 ? row[gx / 2] & 0x0F : row[gx / 2] >> 4];
            }
        }
        x += font->width;
    }
    return x;
}

int ui_text_wrapped(int y, const font_t *font, uint32_t color, const char *text, int max_lines)
{
    const int columns = (s_width - 2 * UI_MARGIN) / font->width;
    char line[64];
    while (*text && max_lines-- > 0) {
        int length = strlen(text);
        int next = length;
        if (length > columns) {
            length = columns;
            while (length > 0 && text[length] != ' ') {
                length--;
            }
            next = length > 0 ? length + 1 : columns;
            length = length > 0 ? length : columns;
        }
        if (length > (int)sizeof(line) - 1) {
            length = next = sizeof(line) - 1;
        }
        memcpy(line, text, length);
        line[length] = '\0';
        ui_text(UI_MARGIN, y, font, color, line);
        text += next;
        y += font->height;
    }
    return y;
}
