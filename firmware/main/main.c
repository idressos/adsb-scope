// Phase 3: configurable over USB, with a status page. No network yet.

#include <inttypes.h>
#include <stdio.h>

#include "board.h"
#include "console.h"
#include "drive.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "settings.h"
#include "ui.h"

static const char *TAG = "main";

#define REPORT_PERIOD_US (60 * 1000000LL)

static int field(int y, const char *label, const char *value)
{
    ui_text(UI_MARGIN, y, &font_small, UI_GREY, label);
    ui_text(UI_MARGIN, y + 20, &font_body, UI_WHITE, value[0] ? value : "not set");
    return y + 52;
}

static void draw_status(void)
{
    const config_t *config = settings_current();
    char text[80];
    ui_clear();
    ui_text(94, 20, &font_title, UI_WHITE, "ADSB SCOPE");
    snprintf(text, sizeof(text), "firmware %.12s", esp_app_get_description()->version);
    ui_text(94, 56, &font_small, UI_GREY, text);

    int y = 92;
    if (settings_source() == SETTINGS_FROM_FILE) {
        y = ui_text_wrapped(y, &font_body, UI_GREEN, "Settings OK", 1);
    } else {
        y = ui_text_wrapped(y, &font_body, UI_AMBER, "config.json has a problem:", 1);
        y = ui_text_wrapped(y, &font_small, UI_WHITE, settings_error(), 4);
        y = ui_text_wrapped(y, &font_small, UI_AMBER,
                            settings_source() == SETTINGS_PREVIOUS ? "Using the previous settings." : "Using the defaults.", 1);
    }
    y += 12;

    if (config->transport == TRANSPORT_WIFI) {
        y = field(y, "Wi-Fi network", config->wifi_ssid);
        snprintf(text, sizeof(text), config->server_host[0] ? "%.40s:%d" : "", config->server_host, (int)config->server_port);
        y = field(y, "Server", text);
    } else {
        y = field(y, "Bluetooth name", config->ble_device_name);
    }
    ui_text_wrapped(BOARD_LCD_H - 88, &font_small, UI_GREY,
                    drive_is_ours() ? "USB drive ejected. Replug to see it again."
                                    : "Edit config.json on the USB drive, then eject the drive.", 3);
    ui_show();
    board_set_brightness((uint8_t)config->brightness);
}

void app_main(void)
{
    console_release_usb_pins();
    ESP_LOGI(TAG, "adsb-scope %s", esp_app_get_description()->version);

    // A failure anywhere here leaves the rest running. Rebooting would only repeat it.
    settings_init();
    const esp_reset_reason_t reason = esp_reset_reason();
    if (reason != ESP_RST_POWERON && reason != ESP_RST_SW && reason != ESP_RST_USB) {
        settings_log("restarted after an abnormal reset, reason %d", (int)reason);
    }
    esp_err_t display = board_init();
    if (display == ESP_OK) {
        display = ui_init();
    }
    if (display != ESP_OK) {
        settings_log("display unavailable: %s", esp_err_to_name(display));
    }
    const esp_err_t usb = console_start();
    if (usb != ESP_OK) {
        settings_log("USB unavailable: %s", esp_err_to_name(usb));
    }

    int64_t next_report = 0;
    bool redraw = true;
    bool ours = drive_is_ours();
    for (;;) {
        if (redraw && display == ESP_OK) {
            draw_status();
        }
        redraw = console_poll(100);
        if (drive_was_released()) {
            if (!settings_reload()) {
                drive_offer();  // so that the mistake can be fixed
            }
            redraw = true;
        }
        if (ours != drive_is_ours()) {
            ours = !ours;
            redraw = true;
        }
        const int64_t now = esp_timer_get_time();
        if (now >= next_report) {
            next_report = now + REPORT_PERIOD_US;
            ESP_LOGI(TAG, "up %" PRId64 " s, internal free %u largest %u, psram free %u, stack spare %u", now / 1000000,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
    }
}
