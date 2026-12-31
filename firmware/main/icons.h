// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <stdint.h>

#include "scope_core.h"

// One per heading, then a dot for "heading unknown". Two pixels to a byte, left one high.
extern const uint8_t icons[SCOPE_ICON_HEADINGS + 1][SCOPE_ICON_SIZE * SCOPE_ICON_SIZE / 2];
