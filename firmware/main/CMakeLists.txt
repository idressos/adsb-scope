# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "main.c" "console.c" "drive.c" "health.c" "icons.c" "input.c" "link.c" "render.c" "settings.c"
                            "update.c"                            "wifi_link.c"
                       PRIV_REQUIRES board config ui scope_core scope_proto sound app_update esp_netif esp_wifi esp_app_format esp_timer
                                     esp_psram espcoredump esp_driver_tsens esp_hal_wdt fatfs nvs_flash wear_levelling)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=tud_msc_test_unit_ready_cb")
