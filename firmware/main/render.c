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
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "icons.h"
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
    const uint32_t color = item->flags & SCOPE_TGT_EMERGENCY ? COLOR_ALERT : palette[item->palette];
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
static field_t s_message = {.x = 24, .y = 378, .w = 320, .font = &font_body, .centered = true};
static field_t s_debug[2] = {
    {.x = 24, .y = 406, .w = 320, .font = &font_label, .centered = true},
    {.x = 44, .y = 424, .w = 280, .font = &font_label, .centered = true},
};

static void set_field(field_t *f, uint32_t color, const char *text)
{
    if (strcmp(f->text, text) == 0 && f->color == color) {
        return;
    }
    snprintf(f->text, sizeof(f->text), "%s", text);
    f->color = color;
    ui_clear_rect(f->x, f->y, f->w, f->font->height);
    const int width = (int)strlen(f->text) * f->font->width;
    ui_text(f->centered && width < f->w ? f->x + (f->w - width) / 2 : f->x, f->y, f->font, color, f->text);
    mark(f->x, f->y, f->x + f->w, f->y + f->font->height);
}

static void forget_fields(void)
{
    s_top.text[0] = s_range.text[0] = s_mode.text[0] = s_message.text[0] = s_debug[0].text[0] = s_debug[1].text[0] = '\0';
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

static void update_fields(int64_t now)
{
    const scope_header_t *h = &s_core.header;
    char text[80];  // set_field cuts it to size
    if (s_core.have_frame) {
        char count[24];
        snprintf(count, sizeof(count), h->total > h->count ? "%u of %u" : "%u", h->count, h->total);
        const int64_t local = h->server_time_s + (now - s_core.accepted_us) / 1000000 + h->utc_offset_min * 60;
        const int minute = (int)(local / 60 % 1440);
        snprintf(text, sizeof(text), "%s aircraft  %02d:%02d%s", count, minute / 60, minute % 60, h->utc_offset_min ? "" : "Z");
        set_field(&s_top, UI_GREY, text);
    } else {
        set_field(&s_top, UI_GREY, "");
    }
    snprintf(text, sizeof(text), "%d NM", s_view.range_nm);
    set_field(&s_range, UI_WHITE, text);

    const link_status_t link = link_status();
    set_field(&s_mode, link.state == LINK_UP ? UI_GREEN : UI_AMBER, "Wi-Fi");
    if (link.state != LINK_UP) {
        set_field(&s_message, UI_AMBER, link.detail);
    } else if (s_core.have_frame && h->flags & SCOPE_HDR_FEED_STALE) {
        set_field(&s_message, UI_AMBER, "Waiting for aircraft");
    } else {
        set_field(&s_message, UI_AMBER, "");
    }

    static int64_t next_debug;
    if (!atomic_load(&s_overlay)) {
        set_field(&s_debug[0], UI_GREY, "");
        set_field(&s_debug[1], UI_GREY, "");
    } else if (now >= next_debug) {
        next_debug = now + 1000000;
        const render_stats_t stats = render_stats();
        snprintf(text, sizeof(text), "p50 %.1f p99 %.1f ms cpu %u%% late %u", stats.p50_us / 1000.0, stats.p99_us / 1000.0,
                 (unsigned)(stats.busy_permille + 5) / 10, (unsigned)stats.late);
        set_field(&s_debug[0], UI_GREY, text);
        snprintf(text, sizeof(text), "heap %uk gaps %u reconn %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024,
                 (unsigned)s_core.gaps, (unsigned)link.reconnects);
        set_field(&s_debug[1], UI_GREY, text);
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
    enum { PAGE_NONE, PAGE_SETUP, PAGE_SCOPE } page = PAGE_NONE;
    int64_t setup_until = 0;
    int64_t second_start = esp_timer_get_time(), busy = 0;
    uint32_t late = 0;
    TickType_t wake = xTaskGetTickCount();
    int64_t due = esp_timer_get_time();
    esp_task_wdt_add(NULL);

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
            board_set_brightness((uint8_t)s_settings.config.brightness);
        }
        const bool configured = s_settings.config.wifi_ssid[0] && s_settings.config.server_host[0]
            && s_settings.config.transport == TRANSPORT_WIFI;
        const int wanted_page = configured && now >= setup_until ? PAGE_SCOPE : PAGE_SETUP;
        const bool new_page = wanted_page != page || (changed && wanted_page == PAGE_SETUP);
        if (new_page) {
            page = wanted_page;
            ui_clear();
            forget_fields();
            if (page == PAGE_SETUP) {
                draw_setup_page();
            } else {
                draw_rings();
            }
            mark(0, 0, BOARD_LCD_W, BOARD_LCD_H);
        }

        const link_frame_t *frame = link_take();
        if (frame && scope_accept(&s_core, frame->bytes, frame->length, frame->received_us, frame->new_link) == SCOPE_ACCEPTED) {
            scope_place_labels(&s_core, &s_view, now);
        }
        const int range = atomic_load(&s_wanted_range);
        if (range != s_view.range_nm) {
            s_view.range_nm = (int16_t)range;
            scope_place_labels(&s_core, &s_view, now);
        }
        if (page == PAGE_SCOPE) {
            update_fields(now);
        }
        update_items(page == PAGE_SCOPE, now);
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
