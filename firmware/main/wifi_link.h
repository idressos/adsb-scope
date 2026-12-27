// Transport mode A: poll the server over Wi-Fi.
#pragma once

#include "config.h"

// Starts the task if needed. Call again whenever the settings change.
void wifi_link_configure(const config_t *config);
