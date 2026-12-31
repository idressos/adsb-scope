# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "board.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common esp_driver_i2c
                       PRIV_REQUIRES esp_lcd esp_driver_gpio esp_driver_spi)
