// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Polls the server over Wi-Fi.
#pragma once

#include "config.h"

// Starts the task if needed. Call again whenever the settings change.
void wifi_link_configure(const config_t *config);
