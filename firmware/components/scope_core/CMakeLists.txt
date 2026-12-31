# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "alert.c" "flat_json.c" "gesture.c" "orientation.c" "scope_core.c" "scope_http.c"
                       INCLUDE_DIRS "include"
                       REQUIRES scope_proto
                       PRIV_REQUIRES lwip)
