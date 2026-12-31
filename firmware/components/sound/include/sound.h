// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Short tones through the board's ES8311 codec and speaker.
#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"

typedef enum { SOUND_NOTICE = 1, SOUND_ALARM } sound_t;

// Sets everything up once; nothing is allocated afterwards. If it fails, the calls below do
// nothing.
esp_err_t sound_init(i2c_master_bus_handle_t bus);
void sound_set_volume(int percent);  // 0 is silent
void sound_play(sound_t sound);      // returns at once; ignored while another is playing
