// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// What is on the scope and where: accepts frames, moves targets between them, and lays them
// out in pixels. Integers only. No ESP-IDF calls, so test_host/ runs it on a PC.
// Times are microseconds from a 64-bit clock that never wraps.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "scope_proto.h"

typedef struct {
    scope_target_t record;
    int32_t north_dm, east_dm;          // where the last frame put it, decimetres
    int32_t slide_north, slide_east;    // offset still to be worked off after a correction
    uint8_t label_slot;
} scope_track_t;

typedef struct {
    scope_track_t tracks[SCOPE_PROTO_MAX_TARGETS];
    int           count;
    scope_header_t header;     // of the last accepted frame
    bool          have_frame;
    int64_t       accepted_us; // when the last frame was accepted
    int64_t       alive_us;    // when the server last answered, with a frame or "unchanged"
    uint32_t      selected;    // ICAO address, 0 for none
    uint32_t      accepted, duplicates, out_of_order, malformed, gaps;
} scope_core_t;

typedef enum { SCOPE_ACCEPTED, SCOPE_DUPLICATE, SCOPE_OUT_OF_ORDER, SCOPE_MALFORMED } scope_result_t;

// `new_link` is true for the first frame after connecting; any sequence is then accepted.
scope_result_t scope_accept(scope_core_t *core, const void *frame, size_t length, int64_t now, bool new_link);

typedef struct {
    int16_t cx, cy, radius;
    int16_t range_nm;
    int16_t label_left, label_right;  // labels stay between these,
    int16_t label_top, label_bottom;  // and between these
} scope_view_t;

enum { SCOPE_LABEL_RIGHT, SCOPE_LABEL_LEFT, SCOPE_LABEL_ABOVE, SCOPE_LABEL_BELOW, SCOPE_LABEL_HIDDEN };

#define SCOPE_ICON_SIZE     24
#define SCOPE_RING_RADIUS   16  // around the selected aircraft
#define SCOPE_ICON_HEADINGS 64
#define SCOPE_NO_HEADING    0xFF
#define SCOPE_LABEL_CHAR_W  8
#define SCOPE_LABEL_H       16

typedef struct {
    int16_t x1, y1, x2, y2;  // x2 and y2 are exclusive
} scope_box_t;

typedef struct {
    uint32_t icao;
    int16_t  x, y;
    int16_t  lead_x, lead_y;  // end of the leader line, relative to x, y
    uint8_t  heading;         // 0 to SCOPE_ICON_HEADINGS-1, or SCOPE_NO_HEADING
    uint8_t  palette;
    uint8_t  flags;           // SCOPE_TGT_*
    uint8_t  label_slot;
    bool     coasting;
    bool     selected;
    char     label[10];       // at most 8 characters; the size leaves no padding, so items
                              // can be compared with memcmp
} scope_item_t;

// Choose a side for every label so that none overlap; the less important one is hidden.
// Call after accepting a frame and after changing the view.
void scope_place_labels(scope_core_t *core, const scope_view_t *view, int64_t now);

// Lays out the targets inside the circle, nearest last so that they are drawn on top.
int scope_layout(const scope_core_t *core, const scope_view_t *view, int64_t now,
                 scope_item_t items[SCOPE_PROTO_MAX_TARGETS]);

// The range after a sideways drag of `pixels`: right zooms in, left zooms out, by a factor of
// two for every 80 pixels. `precise` carries the fraction from call to call; it is in 1/65536 NM.
int scope_zoom(int32_t *precise, int pixels);
#define SCOPE_RANGE_MIN 5
#define SCOPE_RANGE_MAX 160

// Everything the item draws lies inside this box.
scope_box_t scope_item_box(const scope_item_t *item);
scope_box_t scope_label_box(const scope_item_t *item);  // empty if hidden

const scope_track_t *scope_find(const scope_core_t *core, uint32_t icao);

// The aircraft nearest to a point on the screen and at most `reach` pixels from it, or 0.
uint32_t scope_pick(const scope_core_t *core, const scope_view_t *view, int64_t now, int x, int y, int reach);

// The next aircraft outwards (step 1) or inwards (step -1) from `icao`, in order of distance.
// Only those inside the circle count, or all of them if view is NULL. Stops at either end.
// Starts with the nearest if `icao` is not among them. 0 if there are none.
uint32_t scope_step(const scope_core_t *core, const scope_view_t *view, int64_t now, uint32_t icao, int step);

// False once a target has been silent for too long to show.
bool scope_alive(const scope_core_t *core, const scope_track_t *track, int64_t now);

// Distance from home in tenths of a nautical mile.
int scope_distance_tenths(const scope_core_t *core, const scope_track_t *track, int64_t now);

// Milliseconds since the server's source last delivered data.
int64_t scope_feed_age_ms(const scope_core_t *core, int64_t now);
