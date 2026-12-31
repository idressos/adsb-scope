// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// The only task that touches the panel. Runs on core 1 at a steady 30 frames a second and
// draws nothing when nothing has moved.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board.h"
#include "config.h"
#include "esp_err.h"
#include "settings.h"

typedef struct {
    config_t          config;
    settings_source_t source;
    char              error[CONFIG_ERR_MAX];
    bool              drive_ours;
} render_settings_t;

typedef struct {
    uint32_t drawn, skipped, late;    // frames since boot; late took longer than one period
    uint32_t p50_us, p99_us, max_us;  // drawing time over the last 256 drawn frames
    uint32_t busy_permille;           // share of core 1 used over the last second
    uint32_t targets, total;
    uint32_t accepted, duplicates, out_of_order, malformed, gaps;
    uint32_t stack_spare;
    uint32_t server_time_s;           // now, going by the last frame; 0 if there was none
} render_stats_t;

esp_err_t render_start(const render_settings_t *settings);
void render_set_settings(const render_settings_t *settings);
void render_set_range(int range_nm);
void render_set_overlay(bool on);
render_stats_t render_stats(void);
void render_hang(void);  // stops the drawing task for good, to test the watchdog

// A copy of the screen the way the user sees it, big-endian RGB565, `width` pixels to a row.
// NULL on failure. Valid until the next call.
const uint16_t *render_screenshot(int *width);
