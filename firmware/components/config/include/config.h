// Board settings: defaults, validation, and reading and writing config.json.
// Plain C with no ESP-IDF calls, so test_host/ can run it on a PC. The rules match
// firmware/config/config.schema.json, and that test checks that they do.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CONFIG_JSON_MAX 4096
#define CONFIG_ERR_MAX  96

typedef enum { TRANSPORT_WIFI, TRANSPORT_BLE } transport_t;

typedef struct {
    int32_t transport;
    char    wifi_ssid[33];
    char    wifi_password[65];
    char    wifi_hostname[33];
    char    server_host[254];
    int32_t server_port;
    int32_t server_poll_ms;
    char    ble_device_name[30];
    char    ble_pairing_pin[7];
    int32_t brightness;
    int32_t idle_dim_s;
    int32_t default_range_nm;
    bool    auto_rotate;
    bool    alert_squawk;
    bool    alert_watchlist;
    bool    alert_rapid_descent;
    bool    alert_orbiting;
    int32_t alert_volume;
} config_t;

void config_defaults(config_t *config);

// Replaces *config only if the whole text is valid. On failure `err` says what is wrong,
// with a line number for syntax errors. `text` is modified.
bool config_parse(char *text, config_t *config, char err[CONFIG_ERR_MAX]);

// Writes a commented config.json. Returns its length, or 0 if it does not fit.
size_t config_write(const config_t *config, char *out, size_t size);

// Names are dotted: "wifi.ssid". "transport" has no section.
bool config_set(config_t *config, const char *name, const char *value, char err[CONFIG_ERR_MAX]);

int config_field_count(void);
const char *config_field_name(int index);
int config_field_index(const char *name);  // -1 if there is none

// Passwords and PINs come out as "(set)" or "(empty)".
void config_field_text(const config_t *config, int index, char *out, size_t size);
