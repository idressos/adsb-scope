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
#include "flat_json.h"
#include "icons.h"
#include "input.h"
#include "link.h"
#include "scope_core.h"
#include "ui.h"

static const char *TAG = "render";

#define FRAME_US   33333
#define TILE       16  // also BOARD_STRIP_ROWS: one row of tiles is one strip
#define TILES_X    (BOARD_LCD_W / TILE)
#define TILES_Y    (BOARD_LCD_H / TILE)
#define SAMPLES    256
#define SETUP_PAGE_US (30 * 1000000LL)  // how long a refused config.json takes over the screen

#define CX     184
#define CY     200
#define RADIUS 168

// Index 0 altitude unknown, 1 on ground, 2 to 15 low to high.
static const uint32_t palette[16] = {
    0xB0B8C0, 0x9A8468, 0xFF6A3C, 0xFF8A2E, 0xFFAA28, 0xFFC928, 0xF4E23A, 0xC2EA3E,
    0x86E84A, 0x4CE070, 0x34DCA4, 0x30D4D8, 0x38B6FF, 0x5E98FF, 0x8E84FF, 0xC47CFF,
};
static const int16_t ranges[] = {5, 10, 20, 40, 80, 160};
#define RANGE_COUNT 6

#define TAP_REACH 20
#define COLOR_ALERT 0xFF3838
#define COLOR_RING  0x1E4A44
#define COLOR_TICK  0x3C7A70

static scope_core_t s_core;
static scope_view_t s_view = {.cx = CX, .cy = CY, .radius = RADIUS, .range_nm = 40};
static scope_item_t s_items[2][SCOPE_PROTO_MAX_TARGETS];
static int s_item_count[2];
static int s_shown;  // which of the two is on the panel
static uint32_t s_dirty[TILES_Y];

static SemaphoreHandle_t s_lock;  // guards the three below
static render_settings_t s_new_settings;
static bool s_settings_changed;
static render_stats_t s_stats;

static render_settings_t s_settings;
static atomic_int s_wanted_range;

typedef enum { PAGE_NONE, PAGE_SETUP, PAGE_SCOPE, PAGE_LIST, PAGE_DIAGNOSTICS } page_t;
static page_t s_chosen = PAGE_SCOPE;  // what the button last asked for
static int64_t s_active_us;           // when the user last did something
static bool s_dimmed, s_blank;
static atomic_bool s_overlay;
static atomic_bool s_screenshot_wanted;
static SemaphoreHandle_t s_screenshot_done;
static uint16_t *s_screenshot;

static uint16_t s_samples[SAMPLES];  // drawing time in units of 4 us
static uint32_t s_sample_count;

static void mark(int x1, int y1, int x2, int y2)
{
    x1 = x1 < 0 ? 0 : x1;
    y1 = y1 < 0 ? 0 : y1;
    x2 = x2 > BOARD_LCD_W ? BOARD_LCD_W : x2;
    y2 = y2 > BOARD_LCD_H ? BOARD_LCD_H : y2;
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

static void draw_ring(const strip_t *s, const scope_item_t *item)
{
    const int inner = (SCOPE_RING_RADIUS - 1) * (SCOPE_RING_RADIUS - 1), outer = SCOPE_RING_RADIUS * SCOPE_RING_RADIUS;
    for (int dy = -SCOPE_RING_RADIUS; dy <= SCOPE_RING_RADIUS; dy++) {
        const int y = item->y + dy - s->y;
        for (int dx = -SCOPE_RING_RADIUS; dx <= SCOPE_RING_RADIUS && y >= 0 && y < s->h; dx++) {
            const int x = item->x + dx - s->x, d = dx * dx + dy * dy;
            if (x >= 0 && x < s->w && d >= inner && d <= outer) {
                s->pixels[y * s->w + x] = blend(s->pixels[y * s->w + x], UI_WHITE, 13);
            }
        }
    }
}

// Background first, then every aircraft that touches the strip. Redrawing all of them is
// what keeps one from erasing part of a neighbour.
static void compose(const strip_t *s, const scope_item_t *items, int count)
{
    const uint16_t *under = ui_canvas() + s->y * BOARD_LCD_W + s->x;
    for (int row = 0; row < s->h; row++) {
        memcpy(s->pixels + row * s->w, under + row * BOARD_LCD_W, s->w * sizeof(uint16_t));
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
        if (item->selected) {
            draw_ring(s, item);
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
}

static bool flush(const scope_item_t *items, int count)
{
    bool any = false;
    for (int row = 0; row < TILES_Y; row++) {
        uint32_t bits = s_dirty[row];
        s_dirty[row] = 0;
        while (bits) {
            const int first = __builtin_ctz(bits);
            const int length = __builtin_ctz(~(bits >> first));
            bits &= ~(((1u << length) - 1) << first);
            const strip_t strip = {board_strip(), first * TILE, row * TILE, length * TILE, TILE};
            compose(&strip, items, count);
            board_push(strip.x, strip.y, strip.w, strip.h);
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

static field_t s_top = {.x = 54, .y = 6, .w = 260, .font = &font_small, .centered = true};
static field_t s_range = {.x = 14, .y = 346, .w = 78, .font = &font_body};
static field_t s_mode = {.x = 292, .y = 344, .w = 56, .font = &font_small};
// Below the circle: what is wrong if anything is, or else the selected aircraft.
static field_t s_strip[3] = {
    {.x = 24, .y = 374, .w = 320, .font = &font_small, .centered = true},
    {.x = 24, .y = 396, .w = 320, .font = &font_small, .centered = true},
    {.x = 34, .y = 418, .w = 300, .font = &font_small, .centered = true},
};
#define ROWS       15
#define ROW_Y      40
#define ROW_HEIGHT 26
static field_t s_rows[ROWS];
static uint32_t s_row_icao[ROWS];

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

static void forget_fields(void)
{
    s_top.text[0] = s_range.text[0] = s_mode.text[0] = '\0';
    for (int i = 0; i < 3; i++) {
        s_strip[i].text[0] = '\0';
    }
    for (int i = 0; i < ROWS; i++) {
        s_rows[i] = (field_t) {.x = 44, .y = (int16_t)(ROW_Y + i * ROW_HEIGHT), .w = 290, .font = &font_small};
    }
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
    for (int dy = -RADIUS - 1; dy <= RADIUS + 1; dy++) {
        for (int dx = -RADIUS - 1; dx <= RADIUS + 1; dx++) {
            const float d = sqrtf((float)(dx * dx + dy * dy));
            float amount = 0;
            for (int ring = 1; ring <= 4; ring++) {
                const float off = fabsf(d - RADIUS * ring / 4.0f);
                amount = fmaxf(amount, 1.0f - off);
            }
            if (amount > 0) {
                ui_pixel(CX + dx, CY + dy, shade(COLOR_RING, amount));
            }
        }
    }
    for (int degrees = 0; degrees < 360; degrees += 10) {
        const float a = degrees * (float)M_PI / 180;
        for (int r = RADIUS - (degrees % 30 ? 5 : 10); r < RADIUS; r++) {
            ui_pixel(CX + (int)lroundf(r * sinf(a)), CY - (int)lroundf(r * cosf(a)), COLOR_TICK);
        }
    }
    ui_text(CX - 5, CY - RADIUS + 11, &font_small, COLOR_TICK, "N");
    ui_text(CX - 5, CY + RADIUS - 31, &font_small, COLOR_TICK, "S");
    ui_text(CX + RADIUS - 23, CY - 10, &font_small, COLOR_TICK, "E");
    ui_text(CX - RADIUS + 13, CY - 10, &font_small, COLOR_TICK, "W");
    for (int i = -4; i <= 4; i++) {
        ui_pixel(CX + i, CY, UI_WHITE);
        ui_pixel(CX, CY + i, UI_WHITE);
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
    ui_text(94, 20, &font_title, UI_WHITE, "ADSB SCOPE");
    snprintf(text, sizeof(text), "firmware %.12s", esp_app_get_description()->version);
    ui_text(94, 56, &font_small, UI_GREY, text);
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
    if (config->transport == TRANSPORT_WIFI) {
        y = labelled(y, "Wi-Fi network", config->wifi_ssid);
        snprintf(text, sizeof(text), config->server_host[0] ? "%.40s:%d" : "", config->server_host, (int)config->server_port);
        labelled(y, "Server", text);
    } else {
        labelled(y, "Bluetooth name", config->ble_device_name);
    }
    ui_text_wrapped(BOARD_LCD_H - 88, &font_small, UI_GREY, s_settings.drive_ours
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

static void show_selected(const scope_track_t *track, int64_t now)
{
    const scope_target_t *r = &track->record;
    char line[96] = "", word[48];
    // The frame already names the aircraft; the details follow a moment later.
    add_word(line, sizeof(line), unpad(word, r->callsign, 8));
    add_word(line, sizeof(line), s_detail.registration[0] ? s_detail.registration : unpad(word, r->registration, 8));
    add_word(line, sizeof(line), s_detail.type[0] ? s_detail.type : unpad(word, r->type, 4));
    set_field(&s_strip[0], UI_WHITE, line[0] ? line : "no name received");

    line[0] = '\0';
    snprintf(word, sizeof(word), "%.*s", s_detail.route[0] ? 16 : 24, s_detail.airline[0] ? s_detail.airline : s_detail.type_name);
    add_word(line, sizeof(line), word);
    add_word(line, sizeof(line), s_detail.route);
    if (r->squawk != SCOPE_SQUAWK_UNKNOWN) {
        snprintf(word, sizeof(word), strlen(line) <= 19 ? "squawk %04u" : "%04u", r->squawk);
        add_word(line, sizeof(line), word);
    }
    set_field(&s_strip[1], UI_GREY, line);

    altitude_text(line, sizeof(line), r);
    if (r->vrate_fpm != SCOPE_VRATE_UNKNOWN && abs(r->vrate_fpm) >= 100) {
        const size_t length = strlen(line);
        snprintf(line + length, sizeof(line) - length, " %s%d", r->vrate_fpm > 0 ? "↑" : "↓", abs(r->vrate_fpm));
    }
    if (s_detail.speed[0]) {
        snprintf(word, sizeof(word), "%.6skt", s_detail.speed);
        strcat(strcat(line, " "), word);
    }
    if (s_detail.distance[0]) {
        snprintf(word, sizeof(word), "%.7sNM %.4s°", s_detail.distance, s_detail.bearing);
        strcat(strcat(line, " "), word);
    }
    set_field(&s_strip[2], palette[r->palette & 15], line);
}

static void update_strip(int64_t now)
{
    const link_status_t link = link_status();
    const bool stale = s_core.have_frame && s_core.header.flags & SCOPE_HDR_FEED_STALE;
    const scope_track_t *track = s_core.selected ? scope_find(&s_core, s_core.selected) : NULL;
    if (link.state != LINK_UP || stale) {
        set_field(&s_strip[0], UI_AMBER, link.state != LINK_UP ? link.detail : "Waiting for aircraft");
        set_field(&s_strip[1], UI_GREY, "");
        set_field(&s_strip[2], UI_GREY, "");
    } else if (track) {
        show_selected(track, now);
    } else {
        for (int i = 0; i < 3; i++) {
            set_field(&s_strip[i], UI_GREY, "");
        }
    }

    static int64_t next;
    static char debug[2][64];
    if (atomic_load(&s_overlay)) {
        if (now >= next) {
            next = now + 1000000;
            const render_stats_t stats = render_stats();
            snprintf(debug[0], sizeof(debug[0]), "p50 %.1f p99 %.1f cpu %u%% late %u", stats.p50_us / 1000.0, stats.p99_us / 1000.0,
                     (unsigned)(stats.busy_permille + 5) / 10, (unsigned)stats.late);
            snprintf(debug[1], sizeof(debug[1]), "heap %uk gaps %u reconn %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024,
                     (unsigned)s_core.gaps, (unsigned)link.reconnects);
        }
        set_field(&s_strip[1], UI_GREY, debug[0]);
        set_field(&s_strip[2], UI_GREY, debug[1]);
    }
}

static void update_top(page_t page, int64_t now)
{
    const scope_header_t *h = &s_core.header;
    char text[80] = "";
    if (s_core.have_frame) {
        const int64_t local = h->server_time_s + (now - s_core.accepted_us) / 1000000 + h->utc_offset_min * 60;
        const int minute = (int)(local / 60 % 1440);
        char count[24];
        snprintf(count, sizeof(count), page == PAGE_SCOPE || h->total > h->count ? "%d of %u" : "%d",
                 page == PAGE_SCOPE ? s_item_count[s_shown] : h->count, h->total);
        snprintf(text, sizeof(text), "%s aircraft  %02d:%02d%s", count, minute / 60, minute % 60, h->utc_offset_min ? "" : "Z");
    }
    set_field(&s_top, UI_GREY, text);
}

static void update_scope(int64_t now)
{
    char text[16];
    update_top(PAGE_SCOPE, now);
    snprintf(text, sizeof(text), "%d NM", s_view.range_nm);
    set_field(&s_range, UI_WHITE, text);
    set_field(&s_mode, link_status().state == LINK_UP ? UI_GREEN : UI_AMBER, "Wi-Fi");
    update_strip(now);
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
    static int64_t next;
    if (!opened && now < next) {
        return;
    }
    next = now + 1000000;
    const render_stats_t stats = render_stats();
    const link_status_t link = link_status();
    const input_status_t input = input_status();
    const int64_t up = now / 1000000;
    char text[80];
    int row = 0;
#define ROW(...) do { snprintf(text, sizeof(text), __VA_ARGS__); set_field(&s_rows[row++], UI_WHITE, text); } while (0)
    set_field(&s_top, UI_GREY, "Diagnostics");
    ROW("firmware   %.15s", esp_app_get_description()->version);
    ROW("%.28s", board_revision_name());
    ROW("up         %dd %02d:%02d:%02d", (int)(up / 86400), (int)(up / 3600 % 24), (int)(up / 60 % 60), (int)(up % 60));
    ROW("starts     %u", (unsigned)settings_boot_count());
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
    ROW("touch      %u errors", (unsigned)input.touch_errors);
#undef ROW
    _Static_assert(ROWS >= 15, "rows");
}

// ---- What the user does ----

static void zoom(int step)
{
    int i = 0;
    while (i < RANGE_COUNT - 1 && ranges[i] != s_view.range_nm) {
        i++;
    }
    atomic_store(&s_wanted_range, ranges[(i + step + RANGE_COUNT) % RANGE_COUNT]);
}

// Widen the range until the selected aircraft is inside the circle.
static void bring_into_view(int64_t now)
{
    const scope_track_t *track = scope_find(&s_core, s_core.selected);
    if (!track) {
        return;
    }
    const int distance = scope_distance_tenths(&s_core, track, now);
    for (int i = 0; i < RANGE_COUNT; i++) {
        if (ranges[i] >= s_view.range_nm && ranges[i] * 10 > distance) {
            atomic_store(&s_wanted_range, ranges[i]);
            return;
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
    case INPUT_SWIPE_LEFT:
    case INPUT_SWIPE_RIGHT:
        if (page == PAGE_SCOPE) {
            zoom(event->type == INPUT_SWIPE_LEFT ? 1 : -1);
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
            const int row = (event->y - ROW_Y) / ROW_HEIGHT;
            if (event->y >= ROW_Y && row < ROWS && s_row_icao[row]) {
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

    for (;;) {
        const int64_t now = esp_timer_get_time();
        esp_task_wdt_reset();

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
        const bool configured = s_settings.config.wifi_ssid[0] && s_settings.config.server_host[0]
            && s_settings.config.transport == TRANSPORT_WIFI;
        const page_t wanted_page = configured && now >= setup_until ? s_chosen : PAGE_SETUP;
        const bool new_page = wanted_page != page || (changed && wanted_page == PAGE_SETUP);
        if (new_page) {
            page = wanted_page;
            ui_clear();
            forget_fields();
            if (page == PAGE_SETUP) {
                draw_setup_page();
            } else if (page == PAGE_SCOPE) {
                draw_rings();
            }
            mark(0, 0, BOARD_LCD_W, BOARD_LCD_H);
        }

        const link_frame_t *frame = link_take();
        if (frame && scope_accept(&s_core, frame->bytes, frame->length, frame->received_us, frame->new_link) == SCOPE_ACCEPTED) {
            if (s_core.selected && !scope_find(&s_core, s_core.selected)) {
                select_aircraft(0, now);
            }
            scope_place_labels(&s_core, &s_view, now);
        }
        receive_detail();
        const int range = atomic_load(&s_wanted_range);
        if (range != s_view.range_nm) {
            s_view.range_nm = (int16_t)range;
            scope_place_labels(&s_core, &s_view, now);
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
            for (int y = 0; y < BOARD_LCD_H; y += TILE) {
                const strip_t strip = {s_screenshot + y * BOARD_LCD_W, 0, y, BOARD_LCD_W, TILE};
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

void render_set_overlay(bool on)
{
    atomic_store(&s_overlay, on);
}

render_stats_t render_stats(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const render_stats_t copy = s_stats;
    xSemaphoreGive(s_lock);
    return copy;
}

const uint16_t *render_screenshot(void)
{
    if (!s_screenshot) {
        return NULL;
    }
    xSemaphoreTake(s_screenshot_done, 0);
    atomic_store(&s_screenshot_wanted, true);
    return xSemaphoreTake(s_screenshot_done, pdMS_TO_TICKS(1000)) == pdTRUE ? s_screenshot : NULL;
}
