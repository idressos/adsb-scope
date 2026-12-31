// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Starts everything, then looks after the settings and the USB console.

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "console.h"
#include "drive.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "settings.h"
#include "sound.h"
#include "update.h"
#include "health.h"
#include "input.h"
#include "link.h"
#include "render.h"
#include "wifi_link.h"

static const char *TAG = "main";

#define REPORT_PERIOD_US (60 * 1000000LL)
#define NO_DISPLAY_RETRY_US (600 * 1000000LL)  // slow enough never to be a restart loop

static render_settings_t snapshot(void)
{
    // Compared with memcmp below, so padding has to be the same every time too.
    render_settings_t s;
    memset(&s, 0, sizeof(s));
    memcpy(&s.config, settings_current(), sizeof(s.config));
    s.source = settings_source();
    s.drive_ours = drive_is_ours();
    snprintf(s.error, sizeof(s.error), "%s", settings_error());
    return s;
}

void app_main(void)
{
    console_release_usb_pins();
    ESP_LOGI(TAG, "adsb-scope %s", esp_app_get_description()->version);

    // A failure anywhere here leaves the rest running. Rebooting would only repeat it.
    settings_init();
    health_report_last_run();
    update_check_last();
    esp_err_t display = board_init((board_revision_t)settings_load_number("revision"));
    if (display == ESP_OK) {
        settings_store_number("revision", board_revision());
    }
    link_init();
    render_settings_t shown = snapshot();
    if (display == ESP_OK) {
        input_set_auto_rotate(shown.config.auto_rotate);
        input_start();
        display = render_start(&shown);
    }
    if (display != ESP_OK) {
        settings_log("display unavailable: %s", esp_err_to_name(display));
    }
    const esp_err_t sound = display == ESP_OK ? sound_init(board_i2c()) : ESP_FAIL;
    if (sound != ESP_OK) {
        settings_log("sound unavailable: %s", esp_err_to_name(sound));
    }
    sound_set_volume(shown.config.alert_volume);
    const esp_err_t usb = console_start();
    if (usb != ESP_OK) {
        settings_log("USB unavailable: %s", esp_err_to_name(usb));
    }

    wifi_link_configure(settings_current());

    health_start(display == ESP_OK);
    health_watch_task(true);  // files and settings do allocate, but only when they are used

    int64_t next_report = 0;
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        console_poll(100);
        if (drive_was_released()) {
            if (!settings_reload()) {
                drive_offer();  // so that the mistake can be fixed
            }
        }
        const render_settings_t latest = snapshot();
        if (memcmp(&latest, &shown, sizeof(shown)) != 0) {
            if (memcmp(&latest.config, &shown.config, sizeof(shown.config)) != 0) {
                wifi_link_configure(&latest.config);
            }
            shown = latest;
            input_set_auto_rotate(shown.config.auto_rotate);
            sound_set_volume(shown.config.alert_volume);
            if (display == ESP_OK) {
                render_set_settings(&shown);
            }
        }
        char message[96];
        while (health_take_message(message, sizeof(message))) {
            settings_log("%s", message);
        }
        update_check_probation(display == ESP_OK && render_stats().drawn > 0, link_status().alive_us > 0);
        const int64_t now = esp_timer_get_time();
        if (display != ESP_OK && now > NO_DISPLAY_RETRY_US) {
            settings_store_text("restart_why", "no display, trying again");
            esp_restart();
        }
        if (now >= next_report) {
            const uint32_t clock = render_stats().server_time_s;
            if (clock) {
                settings_set_clock(clock);
            }
            next_report = now + REPORT_PERIOD_US;
            health_save_record();
            if (settings_load_text("update_note", message, sizeof(message)) && message[0]) {
                settings_store_text("update_note", "");
                settings_log("%s", message);
            }
            ESP_LOGI(TAG, "up %" PRId64 " s, internal free %u largest %u, psram free %u, stack spare %u", now / 1000000,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
    }
}
