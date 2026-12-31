// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Line-based command console on the USB serial port. Every reply ends with a line that is
// either "OK" or starts with "ERROR: ".
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

// Gives the USB pins back to the chip's own flashing port. Call first thing at boot, in case
// a crash left them with the console.
void console_release_usb_pins(void);

// Starts USB: the drive and the console appear together. From here on the ESP-IDF log goes
// to the console, but only after "logs on".
esp_err_t console_start(void);

// Waits up to timeout_ms for input and runs any complete command. True if a command ran.
bool console_poll(uint32_t timeout_ms);
