# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "config.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES espressif__cjson)
