// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// The USB drive: a FAT partition that belongs either to the firmware or to the PC, never
// to both. Files under DRIVE_PATH exist only while drive_is_ours().
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#define DRIVE_PATH "/usb"

// Mounts the partition for the firmware, formatting it if it holds no file system.
esp_err_t drive_init(void);
bool drive_is_ours(void);

// Around any use of files under DRIVE_PATH. While locked, the PC cannot take the drive. False,
// with nothing locked, if the PC has it. Keep it short: USB waits meanwhile.
bool drive_lock(void);
void drive_unlock(void);

// True once each time the PC has ejected the drive or gone away.
bool drive_was_released(void);

// Borrow the drive while a PC has it. The PC sees the disk pulled and put back, so anything
// it had not yet written is lost. drive_return waits, for up to 5 s, until the PC has noticed
// that the disk was gone. It does nothing if drive_borrow had nothing to do.
esp_err_t drive_borrow(void);
void drive_return(void);

// Show an ejected drive to the PC again, without replugging.
void drive_offer(void);
