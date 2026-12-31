// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Wire format. docs/PROTOCOL.md is the source of truth; the asserts below hold this
// file to it. Both ends are little-endian and every field is naturally aligned, so a
// received buffer can be read through these structs directly.
#pragma once

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#define SCOPE_PROTO_MAGIC       0x504F4353u  // "SCOP" read as a little-endian u32
#define SCOPE_PROTO_VERSION     1
#define SCOPE_PROTO_MAX_TARGETS 40
#define SCOPE_PROTO_MAX_FRAME   1784

#define SCOPE_ALT_UNKNOWN     INT16_MIN
#define SCOPE_VRATE_UNKNOWN   INT16_MIN
#define SCOPE_SQUAWK_UNKNOWN  0xFFFFu
#define SCOPE_HEADING_UNKNOWN 0xFFu
#define SCOPE_ICAO_NON_ICAO   (1u << 24)

enum {
    SCOPE_HDR_FEED_STALE = 1 << 0,
    SCOPE_HDR_EMERGENCY  = 1 << 1,
    SCOPE_HDR_WATCHLIST  = 1 << 2,
};

enum {
    SCOPE_TGT_ON_GROUND      = 1 << 0,
    SCOPE_TGT_WATCHLIST      = 1 << 1,
    SCOPE_TGT_EMERGENCY      = 1 << 2,
    SCOPE_TGT_MILITARY       = 1 << 3,
    SCOPE_TGT_FIRST_SIGHTING = 1 << 4,
    SCOPE_TGT_RAPID_DESCENT  = 1 << 5,
    SCOPE_TGT_ORBITING       = 1 << 6,
};

typedef struct {
    uint32_t magic;
    uint8_t  version;
    uint8_t  flags;
    uint16_t count;
    uint32_t sequence;
    uint32_t server_time_s;
    uint16_t feed_age_ms;
    uint16_t total;
    int16_t  utc_offset_min;
    uint16_t reserved;
} scope_header_t;

typedef struct {
    uint32_t icao24;
    int16_t  north_10m;
    int16_t  east_10m;
    int16_t  vel_north_dms;
    int16_t  vel_east_dms;
    int16_t  altitude_25ft;
    int16_t  vrate_fpm;
    uint16_t squawk;
    uint8_t  heading_2deg;
    uint8_t  flags;
    uint8_t  category;
    uint8_t  palette;
    char     callsign[8];
    char     registration[8];
    char     type[4];
    uint16_t age_100ms;
} scope_target_t;

static_assert(sizeof(scope_header_t) == 24, "header size");
static_assert(offsetof(scope_header_t, version) == 4, "version");
static_assert(offsetof(scope_header_t, flags) == 5, "flags");
static_assert(offsetof(scope_header_t, count) == 6, "count");
static_assert(offsetof(scope_header_t, sequence) == 8, "sequence");
static_assert(offsetof(scope_header_t, server_time_s) == 12, "server_time_s");
static_assert(offsetof(scope_header_t, feed_age_ms) == 16, "feed_age_ms");
static_assert(offsetof(scope_header_t, total) == 18, "total");
static_assert(offsetof(scope_header_t, utc_offset_min) == 20, "utc_offset_min");
static_assert(offsetof(scope_header_t, reserved) == 22, "reserved");

static_assert(sizeof(scope_target_t) == 44, "record size");
static_assert(offsetof(scope_target_t, north_10m) == 4, "north_10m");
static_assert(offsetof(scope_target_t, east_10m) == 6, "east_10m");
static_assert(offsetof(scope_target_t, vel_north_dms) == 8, "vel_north_dms");
static_assert(offsetof(scope_target_t, vel_east_dms) == 10, "vel_east_dms");
static_assert(offsetof(scope_target_t, altitude_25ft) == 12, "altitude_25ft");
static_assert(offsetof(scope_target_t, vrate_fpm) == 14, "vrate_fpm");
static_assert(offsetof(scope_target_t, squawk) == 16, "squawk");
static_assert(offsetof(scope_target_t, heading_2deg) == 18, "heading_2deg");
static_assert(offsetof(scope_target_t, flags) == 19, "flags");
static_assert(offsetof(scope_target_t, category) == 20, "category");
static_assert(offsetof(scope_target_t, palette) == 21, "palette");
static_assert(offsetof(scope_target_t, callsign) == 22, "callsign");
static_assert(offsetof(scope_target_t, registration) == 30, "registration");
static_assert(offsetof(scope_target_t, type) == 38, "type");
static_assert(offsetof(scope_target_t, age_100ms) == 42, "age_100ms");

static_assert(sizeof(scope_header_t) + SCOPE_PROTO_MAX_TARGETS * sizeof(scope_target_t)
              == SCOPE_PROTO_MAX_FRAME, "max frame");
