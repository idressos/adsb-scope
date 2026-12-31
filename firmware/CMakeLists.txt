# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
# The 32-bit tick counter overflows after 49.7 days. Starting it ten minutes short of that
# puts every board through the overflow soon after every start, so a bug there cannot hide.
idf_build_set_property(COMPILE_DEFINITIONS "configINITIAL_TICK_COUNT=((TickType_t)-600000)" APPEND)
project(adsb_scope)
