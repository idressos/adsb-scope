// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "settings.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "drive.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "settings";

#define CONFIG_PATH DRIVE_PATH "/config.json"
#define TEMP_PATH   DRIVE_PATH "/config.tmp"
#define LOG_DIR     DRIVE_PATH "/logs"
#define LOG_PATH    LOG_DIR "/log.txt"
#define OLD_LOG     LOG_DIR "/log.old"
#define LOG_MAX     (64 * 1024)

static nvs_handle_t s_nvs;
static config_t s_config;
static settings_source_t s_source;
static char s_error[CONFIG_ERR_MAX];
static uint32_t s_boot_count;
static char s_text[CONFIG_JSON_MAX + 1];  // file contents, both ways
static char s_held[1024];                 // log lines waiting for the drive, also kept in NVS

static int64_t s_clock_offset_s;  // unix time minus uptime; 0 if not known

uint32_t settings_load_number(const char *key)
{
    uint32_t value = 0;
    nvs_get_u32(s_nvs, key, &value);
    return value;
}

void settings_store_number(const char *key, uint32_t value)
{
    uint32_t old;
    if (nvs_get_u32(s_nvs, key, &old) != ESP_OK || old != value) {
        nvs_set_u32(s_nvs, key, value);
        nvs_commit(s_nvs);
    }
}

bool settings_load_text(const char *key, char *out, size_t size)
{
    return nvs_get_str(s_nvs, key, out, &size) == ESP_OK;
}

void settings_store_text(const char *key, const char *value)
{
    char old[128];
    size_t size = sizeof(old);
    if (nvs_get_str(s_nvs, key, old, &size) != ESP_OK || strcmp(old, value) != 0) {
        nvs_set_str(s_nvs, key, value);
        nvs_commit(s_nvs);
    }
}

void settings_set_clock(int64_t unix_s)
{
    s_clock_offset_s = unix_s - esp_timer_get_time() / 1000000;
}

static bool write_log(const char *text)
{
    struct stat info;
    if (stat(LOG_PATH, &info) == 0 && info.st_size > LOG_MAX) {
        unlink(OLD_LOG);
        rename(LOG_PATH, OLD_LOG);
    }
    FILE *file = fopen(LOG_PATH, "a");
    if (!file) {
        ESP_LOGW(TAG, "cannot write %s: %s", LOG_PATH, strerror(errno));
        return false;
    }
    const bool written = fputs(text, file) >= 0;
    return fclose(file) == 0 && written;
}

static void flush_log(void)
{
    if (!s_held[0] || !drive_lock()) {
        return;
    }
    const bool written = write_log(s_held);
    drive_unlock();
    if (written) {
        s_held[0] = '\0';
        settings_store_text("held_log", "");
    }
}

void settings_log(const char *format, ...)
{
    char message[200], line[288];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    for (char *p = message; *p; p++) {
        *p = *p < ' ' && *p > 0 ? ' ' : *p;  // one entry, one line
    }
    ESP_LOGI(TAG, "%s", message);
    char when[32] = "";
    if (s_clock_offset_s) {
        const time_t now = (time_t)(s_clock_offset_s + esp_timer_get_time() / 1000000);
        struct tm utc;
        strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%SZ, ", gmtime_r(&now, &utc));
    }
    snprintf(line, sizeof(line), "%sboot %lu, %lld s: %s\r\n", when, (unsigned long)s_boot_count, esp_timer_get_time() / 1000000, message);
    if (strlen(s_held) + strlen(line) < sizeof(s_held)) {
        strcat(s_held, line);
    }
    flush_log();
    if (s_held[0]) {
        settings_store_text("held_log", s_held);  // a restart may come before the drive does
    }
}

static void write_backup(const config_t *config)
{
    if (config_write(config, s_text, sizeof(s_text)) == 0) {
        return;
    }
    // Skip the flash write when nothing changed, which is nearly every boot.
    static char stored[CONFIG_JSON_MAX + 1];
    size_t size = sizeof(stored);
    if (nvs_get_str(s_nvs, "config", stored, &size) == ESP_OK && strcmp(stored, s_text) == 0) {
        return;
    }
    if (nvs_set_str(s_nvs, "config", s_text) != ESP_OK || nvs_commit(s_nvs) != ESP_OK) {
        ESP_LOGE(TAG, "cannot store the backup settings");
    }
}

// Writes beside the old file first, and stores the backup before removing the old one, so
// that losing power at any point leaves either the old settings or the new ones.
static esp_err_t replace_file(const config_t *config)
{
    const size_t length = config_write(config, s_text, sizeof(s_text));
    FILE *file = length ? fopen(TEMP_PATH, "w") : NULL;
    if (!file) {
        return ESP_FAIL;
    }
    const bool written = fwrite(s_text, 1, length, file) == length;
    if (fclose(file) != 0 || !written) {
        return ESP_FAIL;
    }
    write_backup(config);
    unlink(CONFIG_PATH);
    return rename(TEMP_PATH, CONFIG_PATH) == 0 ? ESP_OK : ESP_FAIL;
}

static esp_err_t write_file(const config_t *config)
{
    if (!drive_lock()) {
        return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t err = replace_file(config);
    drive_unlock();
    return err;
}

static bool read_backup(config_t *config)
{
    char ignored[CONFIG_ERR_MAX];
    size_t size = sizeof(s_text);
    return nvs_get_str(s_nvs, "config", s_text, &size) == ESP_OK && config_parse(s_text, config, ignored);
}

typedef enum { READ_OK, READ_MISSING, READ_REFUSED } read_result_t;

static read_result_t read_file(config_t *config)
{
    if (!drive_lock()) {
        snprintf(s_error, sizeof(s_error), "the PC has the USB drive");
        return READ_REFUSED;
    }
    FILE *file = fopen(CONFIG_PATH, "r");
    if (!file) {
        drive_unlock();
        snprintf(s_error, sizeof(s_error), "config.json is missing");
        return READ_MISSING;
    }
    const size_t length = fread(s_text, 1, sizeof(s_text), file);
    const bool failed = ferror(file);
    fclose(file);
    drive_unlock();
    if (failed || length > CONFIG_JSON_MAX) {
        snprintf(s_error, sizeof(s_error), failed ? "config.json cannot be read" : "config.json is larger than 4 KB");
        return READ_REFUSED;
    }
    s_text[length] = '\0';
    return config_parse(s_text, config, s_error) ? READ_OK : READ_REFUSED;
}

static bool accept(const config_t *config)
{
    s_config = *config;
    s_source = SETTINGS_FROM_FILE;
    s_error[0] = '\0';
    write_backup(config);
    return true;
}

bool settings_reload(void)
{
    if (!drive_is_ours()) {
        snprintf(s_error, sizeof(s_error), "the USB drive cannot be opened");
        return false;
    }
    flush_log();
    config_t config;
    switch (read_file(&config)) {
    case READ_OK:
        return accept(&config);
    case READ_MISSING:
        // Deleting the file is a fair way to ask for a clean copy of the current settings.
        if (write_file(&s_config) == ESP_OK) {
            settings_log("config.json was missing, wrote a new one");
            return accept(&s_config);
        }
        break;
    case READ_REFUSED:
        break;
    }
    if (s_source == SETTINGS_FROM_FILE) {
        s_source = SETTINGS_PREVIOUS;
    }
    settings_log("config.json refused: %s", s_error);
    return false;
}

void settings_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err == ESP_OK) {
        err = nvs_open("adsb", NVS_READWRITE, &s_nvs);
    }
    if (err == ESP_OK) {
        nvs_get_u32(s_nvs, "boots", &s_boot_count);
        nvs_set_u32(s_nvs, "boots", ++s_boot_count);
        nvs_commit(s_nvs);
    } else {
        ESP_LOGE(TAG, "nvs: %s", esp_err_to_name(err));
    }

    settings_load_text("held_log", s_held, sizeof(s_held));
    config_defaults(&s_config);
    s_source = SETTINGS_DEFAULTS;
    if (read_backup(&s_config)) {
        s_source = SETTINGS_PREVIOUS;
    }
    err = drive_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "drive: %s", esp_err_to_name(err));
    } else {
        mkdir(LOG_DIR, 0775);
    }
    settings_reload();
}

esp_err_t settings_save(const config_t *config)
{
    esp_err_t err = drive_borrow();
    if (err == ESP_OK) {
        flush_log();
        err = write_file(config);
    }
    drive_return();
    ESP_RETURN_ON_ERROR(err, TAG, "cannot write config.json");
    accept(config);
    return ESP_OK;
}

const config_t *settings_current(void)
{
    return &s_config;
}

settings_source_t settings_source(void)
{
    return s_source;
}

const char *settings_error(void)
{
    return s_error;
}

uint32_t settings_boot_count(void)
{
    return s_boot_count;
}
