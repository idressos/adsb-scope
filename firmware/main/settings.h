// The settings in force, and where they came from. One task only.
//
// config.json on the USB drive is what the user edits. The last version that was accepted
// is also kept in NVS, so a broken or missing file never costs the board its settings.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "config.h"
#include "esp_err.h"

typedef enum {
    SETTINGS_FROM_FILE,
    SETTINGS_PREVIOUS,  // the file was refused; still using the last good settings
    SETTINGS_DEFAULTS,  // the file was refused and there is nothing older to use
} settings_source_t;

// Opens NVS and the drive and loads the settings. Always leaves usable settings behind.
void settings_init(void);

const config_t *settings_current(void);
settings_source_t settings_source(void);
const char *settings_error(void);  // why the file was refused, or ""
uint32_t settings_boot_count(void);

// Read config.json again. False if it was refused.
bool settings_reload(void);

// Adopt new settings and write them to config.json and NVS.
esp_err_t settings_save(const config_t *config);

// Append a line to logs/log.txt, or hold it until the PC lets go of the drive.
void settings_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
