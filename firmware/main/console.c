// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "console.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "drive.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "health.h"
#include "input.h"
#include "link.h"
#include "render.h"
#include "settings.h"
#include "soc/rtc_cntl_reg.h"
#include "sound.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_default_config.h"
#include "update.h"

static const char *TAG = "console";

#define COMMAND_MAX 384

static StaticStreamBuffer_t s_input_storage;
static uint8_t s_input_bytes[1024 + 1];
static StreamBufferHandle_t s_input;
static atomic_bool s_logs_on;
static config_t s_edited;  // changes made with "set" and not yet saved
static bool s_unsaved;

static void on_receive(int port, cdcacm_event_t *event)
{
    uint8_t chunk[64];
    size_t size;
    while (tinyusb_cdcacm_read(port, chunk, sizeof(chunk), &size) == ESP_OK && size > 0) {
        xStreamBufferSend(s_input, chunk, size, 0);
    }
}

// Gives up when the PC is not reading, so an abandoned terminal cannot stall the board.
static void send(const char *text, size_t length)
{
    const int64_t deadline = esp_timer_get_time() + 300000;
    while (length > 0 && tud_cdc_connected() && esp_timer_get_time() < deadline) {
        const size_t sent = tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, (const uint8_t *)text, length);
        tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
        text += sent;
        length -= sent;
        if (length > 0) {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
}

static void reply(const char *format, ...)
{
    char line[COMMAND_MAX + 32];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line) - 2, format, args);
    va_end(args);
    strcat(line, "\r\n");
    send(line, strlen(line));
}

// Called from any task. Never waits: a log line that does not fit is dropped.
static int log_to_usb(const char *format, va_list args)
{
    if (!atomic_load(&s_logs_on) || !tud_cdc_connected()) {
        return 0;
    }
    char line[200];
    int length = vsnprintf(line, sizeof(line) - 1, format, args);
    if (length > (int)sizeof(line) - 2) {
        length = sizeof(line) - 2;
        line[length - 1] = '\n';
    }
    if (length > 0 && line[length - 1] == '\n') {
        line[length - 1] = '\r';
        line[length++] = '\n';
    }
    if (length > 0 && tud_cdc_write_available() >= length) {
        tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, (const uint8_t *)line, length);
        tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
    }
    return length;
}

// The chip has one set of USB pins for two USB devices: the built-in flashing port, and the
// one behind the drive and console. The switch between them survives a restart, so without
// this the bootloader would wait on a port that is not connected to anything.
void console_release_usb_pins(void)
{
    CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG, RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL);
}

static void restart(bool bootloader)
{
    reply("OK");
    vTaskDelay(pdMS_TO_TICKS(100));
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(50));  // long enough for the PC to notice
    tinyusb_driver_uninstall();
    console_release_usb_pins();
    if (bootloader) {
        REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
    }
    esp_restart();
}

static void show_status(void)
{
    static const char *const sources[] = {"config.json", "previous settings", "defaults"};
    const esp_app_desc_t *app = esp_app_get_description();
    reply("firmware: %s", app->version);
    reply("firmware_id: %s", update_own_id());
    reply("board: %s", board_revision_name());
    reply("uptime_s: %lld", esp_timer_get_time() / 1000000);
    reply("boots: %lu", (unsigned long)settings_boot_count());
    reply("last_reset: %d", (int)esp_reset_reason());
    reply("settings_from: %s", sources[settings_source()]);
    reply("settings_error: %s", settings_error());
    reply("unsaved_changes: %s", s_unsaved ? "yes" : "no");
    reply("drive: %s", drive_is_ours() ? "board" : "pc");
    reply("heap_internal: %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    reply("heap_internal_min: %u", (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}

static void show_stats(void)
{
    static const char *const states[] = {"not set up", "joining", "join failed", "no server", "up"};
    const render_stats_t r = render_stats();
    const link_status_t link = link_status();
    reply("link: %s", states[link.state]);
    reply("link_detail: %s", link.detail);
    reply("reconnects: %lu", (unsigned long)link.reconnects);
    reply("polls: %lu", (unsigned long)link.polls);
    reply("poll_failures: %lu", (unsigned long)link.failures);
    reply("targets: %lu", (unsigned long)r.targets);
    reply("total: %lu", (unsigned long)r.total);
    reply("frames_drawn: %lu", (unsigned long)r.drawn);
    reply("frames_skipped: %lu", (unsigned long)r.skipped);
    reply("frames_late: %lu", (unsigned long)r.late);
    reply("draw_p50_us: %lu", (unsigned long)r.p50_us);
    reply("draw_p99_us: %lu", (unsigned long)r.p99_us);
    reply("draw_max_us: %lu", (unsigned long)r.max_us);
    reply("busy_permille: %lu", (unsigned long)r.busy_permille);
    reply("accepted: %lu", (unsigned long)r.accepted);
    reply("duplicates: %lu", (unsigned long)r.duplicates);
    reply("out_of_order: %lu", (unsigned long)r.out_of_order);
    reply("malformed: %lu", (unsigned long)r.malformed);
    reply("gaps: %lu", (unsigned long)r.gaps);
    const input_status_t input = input_status();
    reply("touch_errors: %lu", (unsigned long)input.touch_errors);
    reply("last_touch: %d %d", input.last_x, input.last_y);
    reply("acceleration_mg: %d %d %d", input.mg[0], input.mg[1], input.mg[2]);
    const health_status_t health = health_status();
    reply("crashes: %lu", (unsigned long)health.crashes);
    reply("health_restarts: %lu", (unsigned long)health.restarts);
    reply("longest_uptime_h: %lu", (unsigned long)health.longest_uptime_h);
    reply("own_allocations: %lu", (unsigned long)health.own_allocations);
    reply("least_stack: %lu", (unsigned long)health.least_stack);
    reply("temperature_c: %ld", (long)health.temperature_c);
    reply("heap_trend: %ld", (long)health.heap_trend);
    reply("tick: %lu", (unsigned long)xTaskGetTickCount());
    reply("render_stack_spare: %lu", (unsigned long)r.stack_spare);
}

static bool inject(const char *text)
{
    static const struct { const char *name; input_type_t type; } names[] = {
        {"up", INPUT_STEP_UP}, {"down", INPUT_STEP_DOWN},
        {"button", INPUT_BUTTON}, {"long", INPUT_BUTTON_LONG}, {"facedown", INPUT_FACE_DOWN}, {"faceup", INPUT_FACE_UP},
    };
    int x, y;
    if (sscanf(text, "tap %d %d", &x, &y) == 2) {
        input_inject((input_event_t) {INPUT_TAP, (int16_t)x, (int16_t)y});
        return true;
    }
    if (sscanf(text, "slide %d", &x) == 1) {
        input_inject((input_event_t) {.type = INPUT_SLIDE, .x = (int16_t)x});
        return true;
    }
    if (strcmp(text, "turn auto") == 0) {
        input_force_orientation(-1);
        return true;
    }
    if (sscanf(text, "turn %d", &x) == 1 && x >= 0 && x <= 3) {
        input_force_orientation(x);
        return true;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(text, names[i].name) == 0) {
            input_inject((input_event_t) {.type = names[i].type});
            return true;
        }
    }
    return false;
}

static bool set_range(const char *text)
{
    config_t trial = *settings_current();
    char err[CONFIG_ERR_MAX];
    if (!config_set(&trial, "display.default_range_nm", text, err)) {
        return false;
    }
    render_set_range(trial.default_range_nm);
    return true;
}

static void run(char *line)
{
    char err[CONFIG_ERR_MAX];
    char *argument = strchr(line, ' ');
    if (argument) {
        *argument++ = '\0';
    }
    if (strcmp(line, "get") == 0) {
        const int only = argument ? config_field_index(argument) : -1;
        if (argument && only < 0) {
            reply("ERROR: unknown setting \"%.40s\"", argument);
            return;
        }
        for (int i = 0; i < config_field_count(); i++) {
            if (!argument || i == only) {
                char value[256];
                config_field_text(&s_edited, i, value, sizeof(value));
                reply("%s = %s", config_field_name(i), value);
            }
        }
    } else if (strcmp(line, "set") == 0 && argument) {
        char *value = strchr(argument, ' ');
        if (value) {
            *value++ = '\0';
        }
        if (!config_set(&s_edited, argument, value ? value : "", err)) {
            reply("ERROR: %s", err);
            return;
        }
        s_unsaved = true;
    } else if (strcmp(line, "save") == 0) {
        if (settings_save(&s_edited) != ESP_OK) {
            reply("ERROR: could not write config.json");
            return;
        }
        s_unsaved = false;
    } else if (strcmp(line, "reload") == 0) {
        const bool ok = drive_borrow() == ESP_OK && settings_reload();
        drive_return();
        s_edited = *settings_current();
        s_unsaved = false;
        if (!ok) {
            reply("ERROR: %s", settings_error());
            return;
        }
    } else if (strcmp(line, "drive") == 0) {
        drive_offer();
    } else if (strcmp(line, "stats") == 0) {
        show_stats();
    } else if (strcmp(line, "range") == 0 && argument) {
        if (!set_range(argument)) {
            reply("ERROR: range must be 5 to 160");
            return;
        }
    } else if (strcmp(line, "input") == 0 && argument) {
        if (!inject(argument)) {
            reply("ERROR: input is one of: tap <x> <y>, slide <pixels>, up, down, button, long, facedown, faceup, turn <0-3>, turn auto");
            return;
        }
    } else if (strcmp(line, "beep") == 0) {
        if (settings_current()->alert_volume == 0) {
            reply("ERROR: alerts.volume is 0, so there is nothing to hear");
            return;
        }
        sound_play(argument && strcmp(argument, "alarm") == 0 ? SOUND_ALARM : SOUND_NOTICE);
    } else if (strcmp(line, "overlay") == 0 && argument && (strcmp(argument, "on") == 0 || strcmp(argument, "off") == 0)) {
        render_set_overlay(argument[1] == 'n');
    } else if (strcmp(line, "screenshot") == 0) {
        int width;
        const uint16_t *pixels = render_screenshot(&width);
        if (!pixels) {
            reply("ERROR: the screen is not running");
            return;
        }
        reply("size: %d %d", width, BOARD_LCD_W * BOARD_LCD_H / width);
        for (int sent = 0; sent < BOARD_LCD_W * BOARD_LCD_H; sent += width) {
            send((const char *)(pixels + sent), width * sizeof(uint16_t));
        }
    } else if (strcmp(line, "status") == 0) {
        show_status();
    } else if (strcmp(line, "logs") == 0 && argument && (strcmp(argument, "on") == 0 || strcmp(argument, "off") == 0)) {
        atomic_store(&s_logs_on, argument[1] == 'n');
    } else if (strcmp(line, "update") == 0) {
        update_look_now();
    } else if (strcmp(line, "fail") == 0 && argument) {  // to test the safety nets, see docs/RELIABILITY.md
        if (strcmp(argument, "crash") == 0) {
            abort();
        } else if (strcmp(argument, "hang") == 0) {
            render_hang();
        } else if (strcmp(argument, "leak") == 0) {
            while (heap_caps_malloc(1024, MALLOC_CAP_INTERNAL) && heap_caps_get_free_size(MALLOC_CAP_INTERNAL) > 20000) {
            }
        }
    } else if (strcmp(line, "reboot") == 0) {
        restart(false);
    } else if (strcmp(line, "bootloader") == 0) {
        restart(true);
    } else if (strcmp(line, "help") == 0) {
        reply("get [name]          show settings");
        reply("set <name> <value>  change one; takes effect after save");
        reply("save                write config.json and apply");
        reply("reload              read config.json again, dropping unsaved changes");
        reply("drive               show the USB drive again after ejecting it");
        reply("stats               drawing times and link counters");
        reply("range <nm>          zoom until the next restart");
        reply("input <what>        act as if touched: tap <x> <y>, slide <pixels>, up, down,");
        reply("                    button, long, facedown, faceup, turn <0-3>, turn auto");
        reply("beep, beep alarm    try the sounds at the volume that is set");
        reply("update              look for new firmware on the server now");
        reply("overlay on, overlay off, screenshot");
        reply("status, logs on, logs off, reboot, bootloader");
    } else {
        reply("ERROR: unknown command, try help");
        return;
    }
    reply("OK");
}

esp_err_t console_start(void)
{
    s_edited = *settings_current();
    s_input = xStreamBufferCreateStatic(sizeof(s_input_bytes) - 1, 1, s_input_bytes, &s_input_storage);

    static char serial[13];
    uint8_t mac[6];
    ESP_RETURN_ON_ERROR(esp_read_mac(mac, ESP_MAC_WIFI_STA), TAG, "mac");
    snprintf(serial, sizeof(serial), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    static const char english[] = {0x09, 0x04};
    static const char *strings[] = {
        english, "adsb-scope", "ADS-B Scope", serial, "ADS-B Scope console", "ADS-B Scope drive",
    };
    tinyusb_config_t usb = TINYUSB_DEFAULT_CONFIG();
    usb.descriptor.string = strings;
    usb.descriptor.string_count = sizeof(strings) / sizeof(strings[0]);
    usb.task.xCoreID = 0;  // core 1 is for rendering

    // The console port must exist before the PC can send to it.
    const tinyusb_config_cdcacm_t port = {.cdc_port = TINYUSB_CDC_ACM_0, .callback_rx = on_receive};
    ESP_RETURN_ON_ERROR(tinyusb_cdcacm_init(&port), TAG, "serial port");
    // The debug port that logs went to until now is about to lose the USB pins.
    esp_log_set_vprintf(log_to_usb);
    return tinyusb_driver_install(&usb);
}

bool console_poll(uint32_t timeout_ms)
{
    static char line[COMMAND_MAX];
    static size_t length;
    static bool too_long;
    char c;
    bool ran = false;
    TickType_t wait = pdMS_TO_TICKS(timeout_ms);
    while (xStreamBufferReceive(s_input, &c, 1, wait) == 1) {
        wait = 0;
        if (c == '\r' || c == '\n') {
            if (too_long) {
                reply("ERROR: line too long");
            } else if (length > 0) {
                line[length] = '\0';
                run(line);
                ran = true;
            }
            length = 0;
            too_long = false;
        } else if (length < sizeof(line) - 1) {
            line[length++] = c;
        } else {
            too_long = true;
        }
    }
    // Follow settings that changed by another route, unless edits are waiting to be saved.
    if (!s_unsaved) {
        s_edited = *settings_current();
    }
    return ran;
}
