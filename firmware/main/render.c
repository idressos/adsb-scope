// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "render.h"

#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "alert.h"
#include "flat_json.h"
#include "health.h"
#include "icons.h"
#include "input.h"
#include "link.h"
#include "orientation.h"
#include "scope_core.h"
#include "sound.h"
#include "ui.h"
#include "update.h"

static const char *TAG = "render";

#define FRAME_US   33333
#define TILE       16  // a row of tiles fits one strip; both sides of the panel divide by it
#define TILES_MAX  (BOARD_LCD_H / TILE)
#define SAMPLES    256
#define SHIFT_US   (4 * 60 * 1000000LL)  // how often the picture moves, against burn-in
#define SETUP_PAGE_US (30 * 1000000LL)  // how long a refused config.json takes over the screen

// Index 0 altitude unknown, 1 on ground, 2 to 15 low to high.
static const uint32_t palette[16] = {
    0xB0B8C0, 0x9A8468, 0xFF6A3C, 0xFF8A2E, 0xFFAA28, 0xFFC928, 0xF4E23A, 0xC2EA3E,
    0x86E84A, 0x4CE070, 0x34DCA4, 0x30D4D8, 0x38B6FF, 0x5E98FF, 0x8E84FF, 0xC47CFF,
};
#define TAP_REACH 20
#define COLOR_ALERT 0xFF3838
#define BORDER 6
#define FEED_TOO_OLD_MS 15000  // no alerts from data older than this
#define ALARM_REPEAT_US (10 * 1000000LL)
#define ALARM_REPEATS   6
#define COLOR_RING  0x1E4A44
#define COLOR_TICK  0x3C7A70

static scope_core_t s_core;
static scope_view_t s_view = {.range_nm = 40};
static int32_t s_precise_range = 40 << 16;  // see scope_zoom
static orientation_t s_orientation;
static scope_item_t s_items[2][SCOPE_PROTO_MAX_TARGETS];
static int s_item_count[2];
static int s_shown;  // which of the two is on the panel
static uint32_t s_dirty[TILES_MAX];

static SemaphoreHandle_t s_lock;  // guards the three below
static render_settings_t s_new_settings;
static bool s_settings_changed;
static render_stats_t s_stats;

static render_settings_t s_settings;
static atomic_int s_wanted_range;  // from the console; 0 when there is nothing to do

typedef enum { PAGE_NONE, PAGE_SETUP, PAGE_SCOPE, PAGE_LIST, PAGE_DIAGNOSTICS } page_t;
static page_t s_chosen = PAGE_SCOPE;  // what the button last asked for
static int64_t s_active_us;           // when the user last did something
static bool s_dimmed, s_blank;
static alert_state_t s_alerts;
static int s_border;                  // brightness of the alert frame, 0 to 15
static uint32_t s_border_color;
static bool s_ring_lit;
static bool s_turned = true;          // the layout has to be made again
static atomic_bool s_overlay;
static atomic_bool s_hang;
static atomic_bool s_screenshot_wanted;
static SemaphoreHandle_t s_screenshot_done;
static uint16_t *s_screenshot;
static int s_screenshot_width;

static uint16_t s_samples[SAMPLES];  // drawing time in units of 4 us
static uint32_t s_sample_count;

static void mark(int x1, int y1, int x2, int y2)
{
    x1 = x1 < 0 ? 0 : x1;
    y1 = y1 < 0 ? 0 : y1;
    x2 = x2 > ui_width() ? ui_width() : x2;
    y2 = y2 > ui_height() ? ui_height() : y2;
    if (x1 >= x2 || y1 >= y2) {
        return;
    }
    const int first = x1 / TILE, last = (x2 - 1) / TILE;
    const uint32_t bits = ((2u << (last - first)) - 1) << first;
    for (int row = y1 / TILE; row <= (y2 - 1) / TILE; row++) {
        s_dirty[row] |= bits;
    }
}

static void mark_item(const scope_item_t *item)
{
    const scope_box_t b = scope_item_box(item);
    mark(b.x1, b.y1, b.x2, b.y2);
}

static uint32_t item_color(const scope_item_t *item)
{
    const uint32_t color = item->flags & SCOPE_TGT_EMERGENCY ? COLOR_ALERT : item->selected ? UI_WHITE : palette[item->palette];
    return item->coasting ? color >> 2 & 0x3F3F3F : color;
}

// alpha 0 to 15. Pixels are big-endian RGB565.
static inline uint16_t blend(uint16_t under, uint32_t color, int alpha)
{
    const uint16_t u = __builtin_bswap16(under);
    const int r = (u >> 11) * (15 - alpha) + (int)(color >> 19 & 0x1F) * alpha;
    const int g = (u >> 5 & 0x3F) * (15 - alpha) + (int)(color >> 10 & 0x3F) * alpha;
    const int b = (u & 0x1F) * (15 - alpha) + (int)(color >> 3 & 0x1F) * alpha;
    return __builtin_bswap16((uint16_t)((r + 7) / 15 << 11 | (g + 7) / 15 << 5 | (b + 7) / 15));
}

typedef struct {
    uint16_t *pixels;
    int x, y, w, h;
} strip_t;

// Two pixels to a byte, the left one in the high half.
static void draw_mask(const strip_t *s, int x, int y, int w, int h, const uint8_t *mask, int stride, uint32_t color)
{
    const int y1 = y > s->y ? y : s->y, y2 = y + h < s->y + s->h ? y + h : s->y + s->h;
    const int x1 = x > s->x ? x : s->x, x2 = x + w < s->x + s->w ? x + w : s->x + s->w;
    for (int py = y1; py < y2; py++) {
        const uint8_t *row = mask + (py - y) * stride;
        uint16_t *out = s->pixels + (py - s->y) * s->w - s->x;
        for (int px = x1; px < x2; px++) {
            const int i = px - x;
            const int alpha = i & 1 ? row[i / 2] & 15 : row[i / 2] >> 4;
            if (alpha) {
                out[px] = blend(out[px], color, alpha);
            }
        }
    }
}

static void draw_leader(const strip_t *s, const scope_item_t *item, uint32_t color)
{
    const int steps = abs(item->lead_x) > abs(item->lead_y) ? abs(item->lead_x) : abs(item->lead_y);
    for (int i = SCOPE_ICON_SIZE / 2 - 2; i <= steps; i++) {
        const int x = item->x + item->lead_x * i / steps - s->x;
        const int y = item->y + item->lead_y * i / steps - s->y;
        if (x >= 0 && x < s->w && y >= 0 && y < s->h) {
            s->pixels[y * s->w + x] = blend(s->pixels[y * s->w + x], color, 9);
        }
    }
}

static void draw_border(const strip_t *s)
{
    const int right = ui_width() - BORDER, bottom = ui_height() - BORDER;
    for (int row = 0; row < s->h; row++) {
        const int y = s->y + row;
        uint16_t *out = s->pixels + row * s->w;
        for (int col = 0; col < s->w; col++) {
            const int x = s->x + col;
            if (x < BORDER || x >= right || y < BORDER || y >= bottom) {
                out[col] = blend(out[col], s_border_color, s_border);
            }
        }
    }
}

static void draw_ring(const strip_t *s, const scope_item_t *item, uint32_t color)
{
    const int inner = (SCOPE_RING_RADIUS - 1) * (SCOPE_RING_RADIUS - 1), outer = SCOPE_RING_RADIUS * SCOPE_RING_RADIUS;
    for (int dy = -SCOPE_RING_RADIUS; dy <= SCOPE_RING_RADIUS; dy++) {
        const int y = item->y + dy - s->y;
        for (int dx = -SCOPE_RING_RADIUS; dx <= SCOPE_RING_RADIUS && y >= 0 && y < s->h; dx++) {
            const int x = item->x + dx - s->x, d = dx * dx + dy * dy;
            if (x >= 0 && x < s->w && d >= inner && d <= outer) {
                s->pixels[y * s->w + x] = blend(s->pixels[y * s->w + x], color, 13);
            }
        }
    }
}

// Background first, then every aircraft that touches the strip. Redrawing all of them is
// what keeps one from erasing part of a neighbour.
static void compose(const strip_t *s, const scope_item_t *items, int count)
{
    const int width = ui_width();
    const uint16_t *under = ui_canvas() + s->y * width + s->x;
    for (int row = 0; row < s->h; row++) {
        memcpy(s->pixels + row * s->w, under + row * width, s->w * sizeof(uint16_t));
    }
    for (int i = 0; i < count; i++) {
        const scope_item_t *item = &items[i];
        const scope_box_t box = scope_item_box(item);
        if (box.x1 >= s->x + s->w || box.x2 <= s->x || box.y1 >= s->y + s->h || box.y2 <= s->y) {
            continue;
        }
        const uint32_t color = item_color(item);
        draw_leader(s, item, color);
        const int half = SCOPE_ICON_SIZE / 2;
        draw_mask(s, item->x - half, item->y - half, SCOPE_ICON_SIZE, SCOPE_ICON_SIZE,
                  icons[item->heading == SCOPE_NO_HEADING ? SCOPE_ICON_HEADINGS : item->heading], SCOPE_ICON_SIZE / 2, color);
        if (s_alerts.active.kind != ALERT_NONE && item->icao == s_alerts.active.icao) {
            if (s_ring_lit) {
                draw_ring(s, item, s_border_color);
            }
        } else if (item->selected) {
            draw_ring(s, item, UI_WHITE);
        }
        const scope_box_t label = scope_label_box(item);
        if (label.x2 > label.x1) {
            int x = label.x1;
            for (const char *p = item->label; *p; x += font_label.width) {
                // The font is one row taller than the label; its first row is always empty.
                const uint8_t *glyph = font_label.data + ui_glyph(&p) * font_label.height * font_label.stride + font_label.stride;
                draw_mask(s, x, label.y1, font_label.width, SCOPE_LABEL_H, glyph, font_label.stride, color);
            }
        }
    }
    if (s_border) {
        draw_border(s);
    }
}

static bool flush(const scope_item_t *items, int count)
{
    static uint16_t upright[BOARD_STRIP_PIXELS];
    bool any = false;
    for (int row = 0; row < ui_height() / TILE; row++) {
        uint32_t bits = s_dirty[row];
        s_dirty[row] = 0;
        while (bits) {
            const int first = __builtin_ctz(bits);
            const int length = __builtin_ctz(~(bits >> first));
            const uint32_t run = ((1u << length) - 1) << first;
            bits &= ~run;
            // Take the same tiles of the rows below along: many small pushes cost more than one
            // large one.
            int rows = 1;
            while (row + rows < ui_height() / TILE && (s_dirty[row + rows] & (run | run << 1 | run >> 1)) == run
                   && (rows + 1) * length * TILE * TILE <= BOARD_STRIP_PIXELS) {
                s_dirty[row + rows++] &= ~run;
            }
            int x = first * TILE, y = row * TILE, w = length * TILE, h = rows * TILE;
            uint16_t *out = board_strip();
            const strip_t strip = {s_orientation == TOP_UP ? out : upright, x, y, w, h};
            compose(&strip, items, count);
            if (s_orientation != TOP_UP) {
                orientation_turn_pixels(s_orientation, upright, w, h, out);
                orientation_rect_to_panel(s_orientation, &x, &y, &w, &h);
            }
            board_push(x, y, w, h);
            any = true;
        }
    }
    return any;
}

// ---- Fixed parts of the screen ----

// A piece of text that is redrawn only when it changes.
typedef struct {
    int16_t x, y, w;
    const font_t *font;
    bool centered;
    uint32_t color;
    char text[40];
} field_t;

// Upright, everything about the selected aircraft goes into three lines below the circle.
// On its side, the circle moves right and the same facts become a column on the left.
#define FACTS      10
#define ROWS       15
static field_t s_top, s_clock, s_range, s_mode;
static field_t s_airspace, s_frequency[2];
static field_t s_facts[FACTS];
static field_t s_rows[ROWS];
static uint32_t s_row_icao[ROWS];
static int s_row_y, s_row_height;

static bool wide(void)
{
    return orientation_is_wide(s_orientation);
}

// Every few minutes everything moves by two pixels, round and round, so that the rings and
// fixed texts do not wear the same pixels for years.
static int s_shift;

static void shift_fields(field_t *fields, int count, int dx, int dy)
{
    for (int i = 0; i < count; i++) {
        fields[i].x += dx;
        fields[i].y += dy;
    }
}

static void shift_screen(void)
{
    static const int8_t path[8][2] = {{0, 0}, {2, 0}, {2, 2}, {0, 2}, {-2, 2}, {-2, 0}, {-2, -2}, {0, -2}};
    const int dx = path[s_shift % 8][0], dy = path[s_shift % 8][1];
    s_view.cx += dx;
    s_view.cy += dy;
    shift_fields(&s_top, 1, dx, dy);
    shift_fields(&s_clock, 1, dx, dy);
    shift_fields(&s_range, 1, dx, dy);
    shift_fields(&s_mode, 1, dx, dy);
    shift_fields(&s_airspace, 1, dx, dy);
    shift_fields(s_frequency, 2, dx, dy);
    shift_fields(s_facts, FACTS, dx, dy);
    shift_fields(s_rows, ROWS, dx, dy);
}

// Places everything for the current orientation. The caller then redraws the page.
static void lay_out_screen(page_t page)
{
    const int range = s_view.range_nm;
    if (wide()) {
        s_view = (scope_view_t) {.cx = 284, .cy = 184, .radius = 156, .label_left = 130, .label_right = 446,
                                 .label_top = 2, .label_bottom = 366};
        s_top = (field_t) {.x = 24, .y = 34, .w = 100, .font = &font_small};
        s_clock = (field_t) {.x = 24, .y = 12, .w = 100, .font = &font_small};
        s_range = (field_t) {.x = 24, .y = 332, .w = 92, .font = &font_body};
        s_mode = (field_t) {.x = 370, .y = 338, .w = 56, .font = &font_small};
        for (int i = 0; i < FACTS; i++) {
            s_facts[i] = (field_t) {.x = 14, .y = (int16_t)(70 + i * 25), .w = 110, .font = &font_small};
        }
        s_airspace = (field_t) {.x = 384, .y = 8, .w = 44, .font = &font_small};
        s_frequency[0] = (field_t) {.x = 366, .y = 29, .w = 72, .font = &font_label};
        s_frequency[1] = (field_t) {.x = 384, .y = 46, .w = 56, .font = &font_label};
        s_row_y = 38;
        s_row_height = 21;
        if (page != PAGE_SCOPE) {  // no circle to keep clear of
            s_top = (field_t) {.x = 84, .y = 12, .w = 210, .font = &font_small};
            s_clock = (field_t) {.x = 304, .y = 12, .w = 60, .font = &font_small};
        }
    } else {
        s_view = (scope_view_t) {.cx = 184, .cy = 200, .radius = 168, .label_left = 2, .label_right = 366,
                                 .label_top = 28, .label_bottom = 372};
        s_top = (field_t) {.x = 54, .y = 6, .w = 190, .font = &font_small};
        s_clock = (field_t) {.x = 254, .y = 6, .w = 60, .font = &font_small};
        s_range = (field_t) {.x = 14, .y = 346, .w = 92, .font = &font_body};
        s_mode = (field_t) {.x = 292, .y = 344, .w = 56, .font = &font_small};
        for (int i = 0; i < 3; i++) {
            s_facts[i] = (field_t) {.x = (int16_t)(i < 2 ? 24 : 34), .y = (int16_t)(374 + i * 22), .w = (int16_t)(i < 2 ? 320 : 300),
                                    .font = &font_small, .centered = true};
        }
        s_airspace = (field_t) {.x = 16, .y = 32, .w = 44, .font = &font_small};
        s_frequency[0] = (field_t) {.x = 262, .y = 32, .w = 90, .font = &font_label};
        s_frequency[1] = (field_t) {.x = 294, .y = 50, .w = 58, .font = &font_label};
        s_row_y = 40;
        s_row_height = 26;
    }
    s_view.range_nm = (int16_t)range;
    for (int i = 0; i < ROWS; i++) {
        s_rows[i] = (field_t) {.x = (int16_t)((ui_width() - 280) / 2), .y = (int16_t)(s_row_y + i * s_row_height), .w = 290, .font = &font_small};
    }
    shift_screen();
}

static void set_field(field_t *f, uint32_t color, const char *text)
{
    if (strcmp(f->text, text) == 0 && (f->color == color || !text[0])) {
        return;
    }
    snprintf(f->text, sizeof(f->text), "%s", text);
    f->color = color;
    ui_clear_rect(f->x, f->y, f->w, f->font->height);
    const int width = ui_text_length(f->text) * f->font->width;
    ui_text(f->centered && width < f->w ? f->x + (f->w - width) / 2 : f->x, f->y, f->font, color, f->text);
    mark(f->x, f->y, f->x + f->w, f->y + f->font->height);
}

static uint32_t shade(uint32_t color, float amount)
{
    return UI_RGB((uint32_t)((color >> 16 & 0xFF) * amount), (uint32_t)((color >> 8 & 0xFF) * amount),
                  (uint32_t)((color & 0xFF) * amount));
}

// Drawn once when the page opens; nothing on it depends on the range. This is the only
// floating point in the renderer.
static void draw_rings(void)
{
    const int cx = s_view.cx, cy = s_view.cy, radius = s_view.radius;
    for (int dy = -radius - 1; dy <= radius + 1; dy++) {
        for (int dx = -radius - 1; dx <= radius + 1; dx++) {
            const float d = sqrtf((float)(dx * dx + dy * dy));
            float amount = 0;
            for (int ring = 1; ring <= 4; ring++) {
                const float off = fabsf(d - radius * ring / 4.0f);
                amount = fmaxf(amount, 1.0f - off);
            }
            if (amount > 0) {
                ui_pixel(cx + dx, cy + dy, shade(COLOR_RING, amount));
            }
        }
    }
    for (int degrees = 0; degrees < 360; degrees += 10) {
        const float a = degrees * (float)M_PI / 180;
        for (int r = radius - (degrees % 30 ? 5 : 10); r < radius; r++) {
            ui_pixel(cx + (int)lroundf(r * sinf(a)), cy - (int)lroundf(r * cosf(a)), COLOR_TICK);
        }
    }
    ui_text(cx - 5, cy - radius + 11, &font_small, COLOR_TICK, "N");
    ui_text(cx - 5, cy + radius - 31, &font_small, COLOR_TICK, "S");
    ui_text(cx + radius - 23, cy - 10, &font_small, COLOR_TICK, "E");
    ui_text(cx - radius + 13, cy - 10, &font_small, COLOR_TICK, "W");
    for (int i = -4; i <= 4; i++) {
        ui_pixel(cx + i, cy, UI_WHITE);
        ui_pixel(cx, cy + i, UI_WHITE);
    }
}

static int labelled(int y, const char *label, const char *value)
{
    ui_text(UI_MARGIN, y, &font_small, UI_GREY, label);
    ui_text(UI_MARGIN, y + 20, &font_body, UI_WHITE, value[0] ? value : "not set");
    return y + 52;
}

static void draw_setup_page(void)
{
    const config_t *config = &s_settings.config;
    char text[80];
    ui_text((ui_width() - 180) / 2, 20, &font_title, UI_WHITE, "ADSB SCOPE");
    snprintf(text, sizeof(text), "firmware %.12s", esp_app_get_description()->version);
    ui_text((ui_width() - 180) / 2, 56, &font_small, UI_GREY, text);
    int y = 92;
    if (s_settings.source == SETTINGS_FROM_FILE) {
        y = ui_text_wrapped(y, &font_body, UI_GREEN, "Settings OK", 1);
    } else {
        y = ui_text_wrapped(y, &font_body, UI_AMBER, "config.json has a problem:", 1);
        y = ui_text_wrapped(y, &font_small, UI_WHITE, s_settings.error, 4);
        y = ui_text_wrapped(y, &font_small, UI_AMBER, s_settings.source == SETTINGS_PREVIOUS
                            ? "Using the previous settings." : "Using the defaults.", 1);
    }
    y += 12;
    if (wide() && s_settings.source != SETTINGS_FROM_FILE) {
        // No room for both, and the problem matters more.
    } else {
        y = labelled(y, "Wi-Fi network", config->wifi_ssid);
        snprintf(text, sizeof(text), config->server_host[0] ? "%.40s:%d" : "", config->server_host, (int)config->server_port);
        labelled(y, "Server", text);
    }
    ui_text_wrapped(ui_height() - 88, &font_small, UI_GREY, s_settings.drive_ours
                    ? "USB drive ejected. Replug to see it again."
                    : "Edit config.json on the USB drive, then eject the drive.", 3);
}

// What /flight said about the selected aircraft, ready to show.
static struct {
    uint32_t icao;
    char registration[12], type[8], type_name[40], airline[40], route[24], distance[8], bearing[8], speed[8];
} s_detail;

static void receive_detail(void)
{
    static link_detail_t raw;
    if (!link_take_detail(&raw) || raw.icao != s_core.selected) {
        return;
    }
    memset(&s_detail, 0, sizeof(s_detail));
    s_detail.icao = raw.icao;
    if (raw.found) {
        flat_json_get(raw.json, "registration", s_detail.registration, sizeof(s_detail.registration));
        flat_json_get(raw.json, "type", s_detail.type, sizeof(s_detail.type));
        flat_json_get(raw.json, "type_name", s_detail.type_name, sizeof(s_detail.type_name));
        flat_json_get(raw.json, "operator", s_detail.airline, sizeof(s_detail.airline));
        flat_json_get(raw.json, "route", s_detail.route, sizeof(s_detail.route));
        flat_json_get(raw.json, "distance_nm", s_detail.distance, sizeof(s_detail.distance));
        flat_json_get(raw.json, "bearing_deg", s_detail.bearing, sizeof(s_detail.bearing));
        flat_json_get(raw.json, "speed_kt", s_detail.speed, sizeof(s_detail.speed));
    }
}

static void select_aircraft(uint32_t icao, int64_t now)
{
    if (icao == s_core.selected) {
        return;
    }
    s_core.selected = icao;
    memset(&s_detail, 0, sizeof(s_detail));
    link_select(icao);
    scope_place_labels(&s_core, &s_view, now);
}

// Copies a fixed-width text from a record, without its padding.
static const char *unpad(char *out, const char *field, int size)
{
    while (size > 0 && field[size - 1] == ' ') {
        size--;
    }
    memcpy(out, field, size);
    out[size] = '\0';
    return out;
}

// Adds a word to a line, with a gap before it.
static void add_word(char *line, size_t size, const char *word)
{
    if (word[0]) {
        const size_t length = strlen(line);
        snprintf(line + length, size - length, "%s%s", length ? "  " : "", word);
    }
}

static void altitude_text(char *out, size_t size, const scope_target_t *r)
{
    if (r->flags & SCOPE_TGT_ON_GROUND) {
        snprintf(out, size, "ground");
    } else if (r->altitude_25ft == SCOPE_ALT_UNKNOWN) {
        snprintf(out, size, "-");
    } else {
        snprintf(out, size, "%d", r->altitude_25ft * 25);
    }
}

typedef struct {
    char name[9], registration[12], type[8];
    char who[40];             // airline, or the model if it is not an airline flight
    char squawk[8], altitude[8], climb[12], speed[12], distance[12], bearing[8];
} facts_t;

static void collect_facts(const scope_target_t *r, facts_t *f)
{
    memset(f, 0, sizeof(*f));
    // The frame already names the aircraft; the details follow a moment later.
    unpad(f->name, r->callsign, 8);
    unpad(f->registration, r->registration, 8);
    unpad(f->type, r->type, 4);
    if (s_detail.registration[0]) {
        strcpy(f->registration, s_detail.registration);
    }
    if (s_detail.type[0]) {
        strcpy(f->type, s_detail.type);
    }
    strcpy(f->who, s_detail.airline[0] ? s_detail.airline : s_detail.type_name);
    if (r->squawk != SCOPE_SQUAWK_UNKNOWN) {
        snprintf(f->squawk, sizeof(f->squawk), "%04u", r->squawk);
    }
    altitude_text(f->altitude, sizeof(f->altitude), r);
    if (r->vrate_fpm != SCOPE_VRATE_UNKNOWN && abs(r->vrate_fpm) >= 100) {
        snprintf(f->climb, sizeof(f->climb), "%s%d", r->vrate_fpm > 0 ? "↑" : "↓", abs(r->vrate_fpm));
    }
    if (s_detail.speed[0]) {
        snprintf(f->speed, sizeof(f->speed), "%.7skt", s_detail.speed);
    }
    if (s_detail.distance[0]) {
        snprintf(f->distance, sizeof(f->distance), "%.7sNM", s_detail.distance);
        snprintf(f->bearing, sizeof(f->bearing), "%.4s°", s_detail.bearing);
    }
}

// `name_too` is false when an alert is about to fill the place of the name.
static void show_lines(const facts_t *f, uint32_t color, bool name_too)
{
    char line[96] = "", word[48];
    add_word(line, sizeof(line), f->name);
    add_word(line, sizeof(line), f->registration);
    add_word(line, sizeof(line), f->type);
    if (name_too) {
        set_field(&s_facts[0], UI_WHITE, line[0] ? line : "no name received");
    }

    line[0] = '\0';
    // Drop whole words from a long name until the rest fits beside it.
    const int room = 32 - 6 - (s_detail.route[0] ? (int)strlen(s_detail.route) + 2 : 0);
    snprintf(word, sizeof(word), "%s", f->who);
    while ((int)strlen(word) > room) {
        char *space = strrchr(word, ' ');
        *(space ? space : word + (room > 0 ? room : 0)) = '\0';
    }
    add_word(line, sizeof(line), word);
    add_word(line, sizeof(line), s_detail.route);
    if (f->squawk[0]) {
        snprintf(word, sizeof(word), strlen(line) <= 19 ? "squawk %.4s" : "%.4s", f->squawk);
        add_word(line, sizeof(line), word);
    }
    set_field(&s_facts[1], UI_GREY, line);

    snprintf(line, sizeof(line), "%s", f->altitude);
    const char *const rest[] = {f->climb, f->speed, f->distance, f->bearing};
    for (int i = 0; i < 4; i++) {
        if (rest[i][0]) {
            const size_t length = strlen(line);
            snprintf(line + length, sizeof(line) - length, " %s", rest[i]);
        }
    }
    set_field(&s_facts[2], color, line);
}

// One line of the column: 11 characters. Returns what did not fit, broken at a space if
// there is one.
static const char *column_line(char out[12], const char *text)
{
    int length = (int)strlen(text), next;
    if (length <= 11) {
        next = length;
    } else {
        length = 11;
        while (length > 0 && text[length] != ' ') {
            length--;
        }
        next = length ? length + 1 : 11;
        length = length ? length : 11;
    }
    memcpy(out, text, length);
    out[length] = '\0';
    return text + next;
}

static void show_column(const facts_t *f, uint32_t color, bool name_too)
{
    char who[2][12], line[32];
    const char *rest = column_line(who[0], f->who);
    column_line(who[1], rest);
    int row = 0;
    if (name_too) {
        set_field(&s_facts[row++], UI_WHITE, f->name[0] ? f->name : "no name");
        set_field(&s_facts[row++], UI_WHITE, f->registration);
        set_field(&s_facts[row++], UI_WHITE, f->type);
    } else {
        row = 3;
    }
    set_field(&s_facts[row++], UI_GREY, who[0]);
    set_field(&s_facts[row++], UI_GREY, who[1]);
    set_field(&s_facts[row++], UI_GREY, s_detail.route);
    snprintf(line, sizeof(line), f->squawk[0] ? "sq %s" : "", f->squawk);
    set_field(&s_facts[row++], UI_GREY, line);
    snprintf(line, sizeof(line), "%s %s", f->altitude, f->climb);
    set_field(&s_facts[row++], color, line);
    set_field(&s_facts[row++], color, f->speed);
    snprintf(line, sizeof(line), "%s %s", f->distance, f->bearing);
    set_field(&s_facts[row++], color, line);
}

// The alert takes the place of the first line, or of the first rows of the column.
static void show_alert(void)
{
    const alert_t *alert = &s_alerts.active;
    char line[48], code[8] = "";
    if (alert->kind == ALERT_SQUAWK) {
        snprintf(code, sizeof(code), "%04u", alert->code);
    }
    if (!wide()) {
        snprintf(line, sizeof(line), "%s%s%s  %s", code, code[0] ? " " : "", alert_title(alert), alert->name);
        set_field(&s_facts[0], s_border_color, line);
        return;
    }
    char title[2][12];
    column_line(title[1], column_line(title[0], alert_title(alert)));
    set_field(&s_facts[0], s_border_color, code[0] ? code : title[0]);
    set_field(&s_facts[1], s_border_color, code[0] ? title[0] : title[1]);
    set_field(&s_facts[2], s_border_color, alert->name);
}

static void show_message(const char *text)
{
    if (!wide()) {
        set_field(&s_facts[0], UI_AMBER, text);
        set_field(&s_facts[1], UI_GREY, "");
        set_field(&s_facts[2], UI_GREY, "");
        return;
    }
    for (int i = 0; i < FACTS; i++) {
        char line[12];
        text = column_line(line, text);
        set_field(&s_facts[i], UI_AMBER, line);
    }
}

static void show_overlay(const link_status_t *link, int64_t now)
{
    static int64_t next;
    static char text[6][16];
    if (now >= next) {
        next = now + 1000000;
        const render_stats_t stats = render_stats();
        snprintf(text[0], sizeof(text[0]), "p50 %.1f", stats.p50_us / 1000.0);
        snprintf(text[1], sizeof(text[1]), "p99 %.1f", stats.p99_us / 1000.0);
        snprintf(text[2], sizeof(text[2]), "cpu %u%%", (unsigned)(stats.busy_permille + 5) / 10);
        snprintf(text[3], sizeof(text[3]), "late %u", (unsigned)stats.late);
        snprintf(text[4], sizeof(text[4]), "heap %uk", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
        snprintf(text[5], sizeof(text[5]), "lost %u+%u", (unsigned)s_core.gaps, (unsigned)link->reconnects);
    }
    if (wide()) {
        for (int i = 0; i < 6; i++) {
            set_field(&s_facts[FACTS - 6 + i], UI_GREY, text[i]);
        }
        return;
    }
    char line[100];
    for (int i = 0; i < 2; i++) {
        snprintf(line, sizeof(line), "%s %s %s", text[3 * i], text[3 * i + 1], text[3 * i + 2]);
        set_field(&s_facts[1 + i], UI_GREY, line);
    }
}

static void update_facts(int64_t now)
{
    const link_status_t link = link_status();
    const bool stale = s_core.have_frame && s_core.header.flags & SCOPE_HDR_FEED_STALE;
    const scope_track_t *track = s_core.selected ? scope_find(&s_core, s_core.selected) : NULL;
    const int installing = update_progress();
    if (installing >= 0) {
        char text[40];
        snprintf(text, sizeof(text), "Updating firmware %d%%", installing);
        show_message(text);
    } else if (link.state != LINK_UP) {
        show_message(link.detail);
    } else if (stale) {
        show_message("Waiting for aircraft");
    } else if (track) {
        facts_t facts;
        collect_facts(&track->record, &facts);
        (wide() ? show_column : show_lines)(&facts, palette[track->record.palette & 15], s_alerts.active.kind == ALERT_NONE);
    } else {
        show_message("");
    }
    if (s_alerts.active.kind != ALERT_NONE && link.state == LINK_UP && !stale) {
        show_alert();
    }
    if (atomic_load(&s_overlay)) {
        show_overlay(&link, now);
    }
}

static void update_top(page_t page, int64_t now)
{
    const scope_header_t *h = &s_core.header;
    char text[40] = "", clock[16] = "";
    if (s_core.have_frame) {
        const int64_t local = h->server_time_s + (now - s_core.accepted_us) / 1000000 + h->utc_offset_min * 60;
        const int minute = (int)(local / 60 % 1440);
        snprintf(clock, sizeof(clock), "%02d:%02d%s", minute / 60, minute % 60, h->utc_offset_min ? "" : "Z");
        const char *what = page == PAGE_SCOPE && wide() ? "" : " aircraft";
        if (page == PAGE_SCOPE || h->total > h->count) {
            snprintf(text, sizeof(text), "%d of %u%s", page == PAGE_SCOPE ? s_item_count[s_shown] : h->count, h->total, what);
        } else {
            snprintf(text, sizeof(text), "%u%s", h->count, what);
        }
    }
    set_field(&s_top, UI_GREY, text);
    set_field(&s_clock, UI_GREY, clock);
}

// Right-aligned, with the label in front if there is room for it.
static void show_frequency(field_t *f, const char *label, const char *mhz)
{
    const int columns = f->w / f->font->width;
    char text[32], line[40];
    snprintf(text, sizeof(text), "%.12s %.11s", label, mhz);
    if (!mhz[0] || !label[0] || ui_text_length(text) > columns) {
        snprintf(text, sizeof(text), "%.11s", mhz);
    }
    // Part of a frequency looks like another frequency. All of it, or a dash.
    if (ui_text_length(text) > columns || strlen(mhz) > 7) {
        snprintf(text, sizeof(text), "-");
    }
    snprintf(line, sizeof(line), "%*s", mhz[0] ? columns : 0, text);
    set_field(f, UI_GREY, line);
}

// Straight from the server's config by way of /airspace.json. A dash if that is empty.
static void update_airspace(void)
{
    static char json[LINK_DETAIL_MAX + 1];
    static char icao[8], label[2][16], mhz[2][12];
    if (link_take_airspace(json)) {
        flat_json_get(json, "icao", icao, sizeof(icao));
        flat_json_get(json, "label1", label[0], sizeof(label[0]));
        flat_json_get(json, "freq1", mhz[0], sizeof(mhz[0]));
        flat_json_get(json, "label2", label[1], sizeof(label[1]));
        flat_json_get(json, "freq2", mhz[1], sizeof(mhz[1]));
    }
    set_field(&s_airspace, UI_GREY, icao[0] ? icao : "-");
    show_frequency(&s_frequency[0], label[0], mhz[0]);
    show_frequency(&s_frequency[1], label[1], mhz[1]);
}

static void update_scope(int64_t now)
{
    update_airspace();
    char text[16];
    update_top(PAGE_SCOPE, now);
    snprintf(text, sizeof(text), "%d NM", s_view.range_nm);
    set_field(&s_range, UI_WHITE, text);
    set_field(&s_mode, link_status().state == LINK_UP ? UI_GREEN : UI_AMBER, "Wi-Fi");
    update_facts(now);
}

static void update_list(int64_t now)
{
    update_top(PAGE_LIST, now);
    const scope_track_t *alive[SCOPE_PROTO_MAX_TARGETS];
    int count = 0, chosen = 0;
    for (int i = 0; i < s_core.count; i++) {
        if (scope_alive(&s_core, &s_core.tracks[i], now)) {
            chosen = s_core.tracks[i].record.icao24 == s_core.selected ? count : chosen;
            alive[count++] = &s_core.tracks[i];
        }
    }
    // Keep the selected aircraft in view, near the middle where possible.
    int first = chosen - ROWS / 2;
    first = first > count - ROWS ? count - ROWS : first;
    first = first < 0 ? 0 : first;
    for (int row = 0; row < ROWS; row++) {
        if (first + row >= count) {
            s_row_icao[row] = 0;
            set_field(&s_rows[row], UI_GREY, "");
            continue;
        }
        const scope_target_t *r = &alive[first + row]->record;
        const bool selected = r->icao24 == s_core.selected;
        const int distance = scope_distance_tenths(&s_core, alive[first + row], now);
        char text[64], name[9], type[5], altitude[8];
        unpad(name, r->callsign[0] != ' ' ? r->callsign : r->registration, 8);
        altitude_text(altitude, sizeof(altitude), r);
        snprintf(text, sizeof(text), "%s%-8s %-4s %6s %3d.%d", selected ? "→" : " ", name, unpad(type, r->type, 4), altitude,
                 distance / 10, distance % 10);
        s_row_icao[row] = r->icao24;
        set_field(&s_rows[row], selected ? UI_WHITE : palette[r->palette & 15], text);
    }
}

static void update_diagnostics(int64_t now, bool opened)
{
    const health_status_t health = health_status();
    static int64_t next;
    if (!opened && now < next) {
        return;
    }
    next = now + 1000000;
    const render_stats_t stats = render_stats();
    const link_status_t link = link_status();
    const int64_t up = now / 1000000;
    char text[80];
    int row = 0;
#define ROW(...) do { snprintf(text, sizeof(text), __VA_ARGS__); set_field(&s_rows[row++], UI_WHITE, text); } while (0)
    set_field(&s_top, UI_GREY, "Diagnostics");
    set_field(&s_clock, UI_GREY, "");
    ROW("firmware   %.15s", esp_app_get_description()->version);
    ROW("%.28s", board_revision_name());
    ROW("up         %dd %02d:%02d:%02d", (int)(up / 86400), (int)(up / 3600 % 24), (int)(up / 60 % 60), (int)(up % 60));
    ROW("starts %u, record %uh", (unsigned)settings_boot_count(), (unsigned)health.longest_uptime_h);
    ROW("last reset %d", (int)esp_reset_reason());
    ROW("memory     %uk, low %uk", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024,
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024);
    ROW("draw       %.1f / %.1f ms", stats.p50_us / 1000.0, stats.p99_us / 1000.0);
    ROW("cpu 1      %u.%u%%", (unsigned)stats.busy_permille / 10, (unsigned)stats.busy_permille % 10);
    ROW("late       %u", (unsigned)stats.late);
    ROW("link       %.17s", link.state == LINK_UP ? "up" : link.detail);
    ROW("polls      %u", (unsigned)link.polls);
    ROW("failed     %u", (unsigned)link.failures);
    ROW("reconnects %u", (unsigned)link.reconnects);
    ROW("bad frames %u, gaps %u", (unsigned)(s_core.malformed + s_core.out_of_order), (unsigned)s_core.gaps);
    ROW("crashes %u, restarts %u", (unsigned)health.crashes, (unsigned)health.restarts);
#undef ROW
    _Static_assert(ROWS >= 15, "rows");
}

// ---- What the user does ----

static void set_range(int range_nm, int64_t now)
{
    if (range_nm != s_view.range_nm) {
        s_view.range_nm = (int16_t)range_nm;
        scope_place_labels(&s_core, &s_view, now);
    }
}

// Zoom out, if necessary, until the selected aircraft is inside the circle.
static void bring_into_view(int64_t now)
{
    const scope_track_t *track = scope_find(&s_core, s_core.selected);
    if (track) {
        const int needed = scope_distance_tenths(&s_core, track, now) * 11 / 100 + 1;  // a tenth to spare
        if (needed > s_view.range_nm) {
            const int range = needed < SCOPE_RANGE_MAX ? needed : SCOPE_RANGE_MAX;
            s_precise_range = range << 16;
            set_range(range, now);
        }
    }
}

static void act(const input_event_t *event, page_t page, int64_t now)
{
    switch (event->type) {
    case INPUT_FACE_DOWN:
        s_blank = true;
        link_set_paused(true);
        return;
    case INPUT_FACE_UP:
        s_blank = false;
        link_set_paused(false);
        s_active_us = now;
        return;
    case INPUT_MOVED:
        s_active_us = now;
        return;
    case INPUT_TURNED:
        s_orientation = (orientation_t)event->x;
        s_turned = true;
        return;
    default:
        break;
    }
    // The table presses on the screen while it lies face down. Only the button counts then.
    if (s_blank) {
        if (event->type == INPUT_BUTTON) {
            s_blank = false;
            link_set_paused(false);
            s_active_us = now;
        }
        return;
    }
    s_active_us = now;
    if (s_alerts.active.kind != ALERT_NONE && (event->type == INPUT_TAP || event->type == INPUT_BUTTON || event->type == INPUT_BUTTON_LONG)) {
        alert_acknowledge(&s_alerts, now);
        return;
    }
    if (s_dimmed) {
        return;  // the first touch only wakes the screen
    }

    const bool list = page == PAGE_LIST;
    switch (event->type) {
    case INPUT_BUTTON:
        s_chosen = page == PAGE_SCOPE ? PAGE_LIST : PAGE_SCOPE;
        break;
    case INPUT_BUTTON_LONG:
        s_chosen = PAGE_DIAGNOSTICS;
        break;
    case INPUT_SLIDE:
        if (page == PAGE_SCOPE) {
            set_range(scope_zoom(&s_precise_range, event->x), now);
        }
        break;
    case INPUT_STEP_UP:
    case INPUT_STEP_DOWN:
        if (list || page == PAGE_SCOPE) {
            select_aircraft(scope_step(&s_core, list ? NULL : &s_view, now, s_core.selected, event->type == INPUT_STEP_DOWN ? 1 : -1), now);
        }
        break;
    case INPUT_TAP:
        if (page == PAGE_SCOPE) {
            select_aircraft(scope_pick(&s_core, &s_view, now, event->x, event->y, TAP_REACH), now);
        } else if (list) {
            const int row = (event->y - s_row_y) / s_row_height;
            if (event->y >= s_row_y && row < ROWS && s_row_icao[row]) {
                select_aircraft(s_row_icao[row], now);
                bring_into_view(now);
                s_chosen = PAGE_SCOPE;
            }
        } else if (page == PAGE_DIAGNOSTICS) {
            s_chosen = PAGE_SCOPE;
        }
        break;
    default:
        break;
    }
}

// Raises, animates and repeats alerts. Everything else about them follows from s_alerts.
static void update_alerts(int64_t now)
{
    static int64_t sounded_us;
    static int repeats;
    const config_t *config = &s_settings.config;
    const alert_enabled_t enabled = {config->alert_squawk, config->alert_watchlist, config->alert_rapid_descent, config->alert_orbiting};
    const bool fresh = s_core.have_frame && !(s_core.header.flags & SCOPE_HDR_FEED_STALE)
        && scope_feed_age_ms(&s_core, now) < FEED_TOO_OLD_MS;
    const alert_t *alert = &s_alerts.active;
    const bool raised = alert_update(&s_alerts, &s_core, &enabled, fresh, now);
    if (raised) {
        s_chosen = PAGE_SCOPE;
        s_active_us = now;
        select_aircraft(alert->icao, now);
        bring_into_view(now);
        repeats = 0;
    }
    const bool urgent = alert->kind == ALERT_SQUAWK;
    if (raised || (urgent && fresh && repeats < ALARM_REPEATS && now - sounded_us > ALARM_REPEAT_US)) {
        sound_play(urgent ? SOUND_ALARM : SOUND_NOTICE);
        sounded_us = now;
        repeats++;
    }
    if (alert->kind != ALERT_NONE) {
        s_active_us = now;  // never dim during an alert
        s_border_color = urgent ? COLOR_ALERT : UI_AMBER;
    }

    // An emergency pulses once a second in 8 steps each way; anything else is a steady frame.
    const int step = (int)(now / 62500 % 16);
    const int level = alert->kind == ALERT_NONE || !fresh ? 0 : urgent ? 1 + 2 * (step < 8 ? step : 15 - step) : 9;
    const bool lit = now / 250000 % 2 == 0;
    if (level != s_border) {
        s_border = level;
        mark(0, 0, ui_width(), BORDER);
        mark(0, ui_height() - BORDER, ui_width(), ui_height());
        mark(0, 0, BORDER, ui_height());
        mark(ui_width() - BORDER, 0, ui_width(), ui_height());
    }
    if (lit != s_ring_lit && alert->kind != ALERT_NONE) {
        for (int i = 0; i < s_item_count[s_shown]; i++) {
            if (s_items[s_shown][i].icao == alert->icao) {
                mark_item(&s_items[s_shown][i]);
            }
        }
    }
    s_ring_lit = lit;
}

static void update_brightness(int64_t now, bool force)
{
    static int shown = -1;
    const int full = s_settings.config.brightness;
    const int idle_s = s_settings.config.idle_dim_s;
    s_dimmed = idle_s > 0 && now - s_active_us > idle_s * 1000000LL;
    const int dim = full / 8 > 6 ? full / 8 : 6;
    const int level = s_blank ? 0 : s_dimmed && dim < full ? dim : full;
    if (level != shown || force) {
        shown = level;
        board_set_brightness((uint8_t)level);
    }
}

// ---- The loop ----

static int compare_samples(const void *a, const void *b)
{
    return *(const uint16_t *)a - *(const uint16_t *)b;
}

static void publish_stats(uint32_t busy_permille, uint32_t late)
{
    static uint16_t sorted[SAMPLES];
    const int n = s_sample_count < SAMPLES ? (int)s_sample_count : SAMPLES;
    memcpy(sorted, s_samples, n * sizeof(sorted[0]));
    qsort(sorted, n, sizeof(sorted[0]), compare_samples);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_stats.p50_us = n ? sorted[n / 2] * 4 : 0;
    s_stats.p99_us = n ? sorted[(n * 99 - 1) / 100] * 4 : 0;
    s_stats.max_us = n ? sorted[n - 1] * 4 : 0;
    s_stats.busy_permille = busy_permille;
    s_stats.late = late;
    s_stats.targets = s_item_count[s_shown];
    s_stats.total = s_core.header.total;
    s_stats.accepted = s_core.accepted;
    s_stats.duplicates = s_core.duplicates;
    s_stats.out_of_order = s_core.out_of_order;
    s_stats.malformed = s_core.malformed;
    s_stats.gaps = s_core.gaps;
    s_stats.stack_spare = uxTaskGetStackHighWaterMark(NULL);
    s_stats.server_time_s = s_core.have_frame
        ? s_core.header.server_time_s + (uint32_t)((esp_timer_get_time() - s_core.accepted_us) / 1000000) : 0;
    xSemaphoreGive(s_lock);
}

// Lays out the aircraft and marks whatever differs from what is on the panel.
static void update_items(bool scope_page, int64_t now)
{
    const int next = !s_shown;
    scope_item_t *items = s_items[next];
    const scope_item_t *old = s_items[s_shown];
    const int count = scope_page ? scope_layout(&s_core, &s_view, now, items) : 0;
    bool kept[SCOPE_PROTO_MAX_TARGETS] = {false};
    for (int i = 0; i < count; i++) {
        int match = -1;
        for (int k = 0; k < s_item_count[s_shown]; k++) {
            if (old[k].icao == items[i].icao) {
                match = k;
                break;
            }
        }
        if (match >= 0) {
            kept[match] = true;
            if (memcmp(&old[match], &items[i], sizeof(items[i])) == 0) {
                continue;
            }
            mark_item(&old[match]);
        }
        mark_item(&items[i]);
    }
    for (int k = 0; k < s_item_count[s_shown]; k++) {
        if (!kept[k]) {
            mark_item(&old[k]);
        }
    }
    s_item_count[next] = count;
    s_shown = next;
}

static void render_task(void *arg)
{
    page_t page = PAGE_NONE;
    int64_t setup_until = 0;
    int64_t second_start = esp_timer_get_time(), busy = 0;
    uint32_t late = 0;
    TickType_t wake = xTaskGetTickCount();
    int64_t due = esp_timer_get_time();
    esp_task_wdt_add(NULL);
    s_active_us = due;
    int64_t shift_at = due + SHIFT_US;
    health_watch_task(false);

    for (;;) {
        const int64_t now = esp_timer_get_time();
        esp_task_wdt_reset();
        while (atomic_load(&s_hang)) {
        }

        bool changed = false;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_settings_changed) {
            s_settings = s_new_settings;
            s_settings_changed = false;
            changed = true;
        }
        xSemaphoreGive(s_lock);
        if (changed) {
            setup_until = s_settings.source == SETTINGS_FROM_FILE ? 0 : now + SETUP_PAGE_US;
            s_active_us = now;
        }
        input_event_t event;
        while (input_take(&event)) {
            act(&event, page, now);
        }
        update_brightness(now, changed);
        if (now >= shift_at) {
            shift_at = now + SHIFT_US;
            s_shift++;
            s_turned = true;
        }
        const bool configured = s_settings.config.wifi_ssid[0] && s_settings.config.server_host[0];
        const page_t wanted_page = configured && now >= setup_until ? s_chosen : PAGE_SETUP;
        const bool new_page = s_turned || wanted_page != page || (changed && wanted_page == PAGE_SETUP);
        if (new_page) {
            page = wanted_page;
            ui_set_size(wide() ? BOARD_LCD_H : BOARD_LCD_W, wide() ? BOARD_LCD_W : BOARD_LCD_H);
            lay_out_screen(page);
            if (s_turned) {
                s_turned = false;
                scope_place_labels(&s_core, &s_view, now);
            }
            if (page == PAGE_SETUP) {
                draw_setup_page();
            } else if (page == PAGE_SCOPE) {
                draw_rings();
            }
            mark(0, 0, ui_width(), ui_height());
        }

        const link_frame_t *frame = link_take();
        if (frame && scope_accept(&s_core, frame->bytes, frame->length, frame->received_us, frame->new_link) == SCOPE_ACCEPTED) {
            if (s_core.selected && !scope_find(&s_core, s_core.selected)) {
                select_aircraft(0, now);
            }
            scope_place_labels(&s_core, &s_view, now);
        }
        receive_detail();
        update_alerts(now);
        const int range = atomic_exchange(&s_wanted_range, 0);
        if (range) {
            s_precise_range = range << 16;
            set_range(range, now);
        }
        update_items(page == PAGE_SCOPE, now);
        if (page == PAGE_SCOPE) {
            update_scope(now);
        } else if (page == PAGE_LIST) {
            update_list(now);
        } else if (page == PAGE_DIAGNOSTICS) {
            update_diagnostics(now, new_page);
        }
        const bool drew = flush(s_items[s_shown], s_item_count[s_shown]);
        const int64_t spent = esp_timer_get_time() - now;

        if (atomic_exchange(&s_screenshot_wanted, false)) {
            s_screenshot_width = ui_width();
            for (int y = 0; y < ui_height(); y += TILE) {
                const strip_t strip = {s_screenshot + y * ui_width(), 0, y, ui_width(), TILE};
                compose(&strip, s_items[s_shown], s_item_count[s_shown]);
            }
            xSemaphoreGive(s_screenshot_done);
        }

        busy += spent;
        if (drew && !new_page) {  // opening a page is a one-off, not a frame
            s_samples[s_sample_count++ % SAMPLES] = (uint16_t)(spent / 4 < UINT16_MAX ? spent / 4 : UINT16_MAX);
            late += spent > FRAME_US;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_stats.drawn += drew;
        s_stats.skipped += !drew;
        xSemaphoreGive(s_lock);
        if (now - second_start >= 1000000) {
            publish_stats((uint32_t)(busy * 1000 / (now - second_start)), late);
            second_start = now;
            busy = 0;
        }

        // Sleep until the next multiple of the frame period, never accumulating error.
        due += FRAME_US;
        const int64_t after = esp_timer_get_time();
        if (due < after) {
            due = after;
        }
        wake = pdMS_TO_TICKS((due - after) / 1000);
        vTaskDelay(wake > 0 ? wake : 1);
    }
}

esp_err_t render_start(const render_settings_t *settings)
{
    static StaticSemaphore_t lock, done;
    static StackType_t stack[6144];
    static StaticTask_t storage;
    s_lock = xSemaphoreCreateMutexStatic(&lock);
    s_screenshot_done = xSemaphoreCreateBinaryStatic(&done);
    s_screenshot = heap_caps_malloc(BOARD_LCD_W * BOARD_LCD_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    atomic_store(&s_wanted_range, settings->config.default_range_nm);
    render_set_settings(settings);
    const esp_err_t err = ui_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "no memory for the canvas");
        return err;
    }
    xTaskCreateStaticPinnedToCore(render_task, "render", sizeof(stack), NULL, 6, stack, &storage, 1);
    return ESP_OK;
}

void render_set_settings(const render_settings_t *settings)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_new_settings = *settings;
    s_settings_changed = true;
    xSemaphoreGive(s_lock);
}

void render_set_range(int range_nm)
{
    atomic_store(&s_wanted_range, range_nm);
}

void render_hang(void)
{
    atomic_store(&s_hang, true);
}

void render_set_overlay(bool on)
{
    atomic_store(&s_overlay, on);
}

render_stats_t render_stats(void)
{
    if (!s_lock) {
        return (render_stats_t) {0};  // no display
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const render_stats_t copy = s_stats;
    xSemaphoreGive(s_lock);
    return copy;
}

const uint16_t *render_screenshot(int *width)
{
    if (!s_screenshot) {
        return NULL;
    }
    xSemaphoreTake(s_screenshot_done, 0);
    atomic_store(&s_screenshot_wanted, true);
    if (xSemaphoreTake(s_screenshot_done, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return NULL;
    }
    *width = s_screenshot_width;
    return s_screenshot;
}
