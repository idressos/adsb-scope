// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "scope_core.h"

#include <stdlib.h>
#include <string.h>

#define COAST_US   15000000LL
#define DROP_US    60000000LL
#define RESYNC_US  10000000LL
#define SLIDE_US   300000LL      // time to glide onto a corrected position
#define SNAP_DM    50000         // corrections beyond 5 km jump instead
#define LEAD_S     60            // the leader line ends where the target will be in a minute
#define LEAD_MAX   48            // pixels
#define DM_PER_NM  18520

static int64_t age_us(const scope_core_t *core, const scope_track_t *track, int64_t now)
{
    return track->record.age_100ms * 100000LL + (now - core->accepted_us);
}

static void position_dm(const scope_core_t *core, const scope_track_t *t, int64_t now, int32_t *north, int32_t *east)
{
    const int64_t elapsed = now - core->accepted_us;
    const int64_t left = elapsed < SLIDE_US ? SLIDE_US - elapsed : 0;
    *north = t->north_dm + (int32_t)(t->record.vel_north_dms * elapsed / 1000000) + (int32_t)(t->slide_north * left / SLIDE_US);
    *east = t->east_dm + (int32_t)(t->record.vel_east_dms * elapsed / 1000000) + (int32_t)(t->slide_east * left / SLIDE_US);
}

const scope_track_t *scope_find(const scope_core_t *core, uint32_t icao)
{
    for (int i = 0; i < core->count; i++) {
        if (core->tracks[i].record.icao24 == icao) {
            return &core->tracks[i];
        }
    }
    return NULL;
}

static bool valid(const scope_header_t *h, size_t length)
{
    return length >= sizeof(*h) && h->magic == SCOPE_PROTO_MAGIC && h->version == SCOPE_PROTO_VERSION
        && h->count <= SCOPE_PROTO_MAX_TARGETS && length == sizeof(*h) + h->count * sizeof(scope_target_t);
}

scope_result_t scope_accept(scope_core_t *core, const void *frame, size_t length, int64_t now, bool new_link)
{
    const scope_header_t *header = frame;
    if (!valid(header, length)) {
        core->malformed++;
        return SCOPE_MALFORMED;
    }
    core->alive_us = now;
    if (core->have_frame) {
        const int32_t step = (int32_t)(header->sequence - core->header.sequence);
        if (step == 0) {
            core->duplicates++;
            return SCOPE_DUPLICATE;
        }
        if (step < 0 && !new_link && now - core->accepted_us < RESYNC_US) {
            core->out_of_order++;
            return SCOPE_OUT_OF_ORDER;
        }
        core->gaps += step > 1 && !new_link;
    }

    static scope_track_t next[SCOPE_PROTO_MAX_TARGETS];
    const scope_target_t *records = (const scope_target_t *)(header + 1);
    for (int i = 0; i < header->count; i++) {
        scope_track_t *t = &next[i];
        *t = (scope_track_t) {
            .record = records[i],
            .north_dm = records[i].north_10m * 100,
            .east_dm = records[i].east_10m * 100,
            .label_slot = SCOPE_LABEL_RIGHT,
        };
        const scope_track_t *old = scope_find(core, records[i].icao24);
        if (old) {
            int32_t north, east;
            position_dm(core, old, now, &north, &east);
            north -= t->north_dm;
            east -= t->east_dm;
            if (abs(north) < SNAP_DM && abs(east) < SNAP_DM) {
                t->slide_north = north;
                t->slide_east = east;
            }
            t->label_slot = old->label_slot;
        }
    }
    memcpy(core->tracks, next, header->count * sizeof(next[0]));
    core->count = header->count;
    core->header = *header;
    core->have_frame = true;
    core->accepted_us = now;
    core->accepted++;
    return SCOPE_ACCEPTED;
}

int64_t scope_feed_age_ms(const scope_core_t *core, int64_t now)
{
    return core->have_frame ? core->header.feed_age_ms + (now - core->accepted_us) / 1000 : INT64_MAX;
}

static int32_t to_pixels(int64_t dm, const scope_view_t *view)
{
    const int64_t scaled = dm * view->radius * 2;
    const int64_t unit = (int64_t)view->range_nm * DM_PER_NM;
    return (int32_t)((scaled + (scaled >= 0 ? unit : -unit)) / (2 * unit));  // round half away from zero
}

// False if the target is outside the circle or too old to show.
static bool lay_out(const scope_core_t *core, const scope_track_t *t, const scope_view_t *view, int64_t now, scope_item_t *item)
{
    const int64_t age = age_us(core, t, now);
    if (age >= DROP_US) {
        return false;
    }
    int32_t north, east;
    position_dm(core, t, now, &north, &east);
    const int32_t dx = to_pixels(east, view);
    const int32_t dy = -to_pixels(north, view);
    if ((int64_t)dx * dx + (int64_t)dy * dy > (int64_t)view->radius * view->radius) {
        return false;
    }
    int32_t lead_x = to_pixels((int64_t)t->record.vel_east_dms * LEAD_S, view);
    int32_t lead_y = -to_pixels((int64_t)t->record.vel_north_dms * LEAD_S, view);
    const int32_t longest = abs(lead_x) > abs(lead_y) ? abs(lead_x) : abs(lead_y);
    if (longest > LEAD_MAX) {
        lead_x = lead_x * LEAD_MAX / longest;
        lead_y = lead_y * LEAD_MAX / longest;
    }
    *item = (scope_item_t) {
        .icao = t->record.icao24,
        .x = (int16_t)(view->cx + dx),
        .y = (int16_t)(view->cy + dy),
        .lead_x = (int16_t)lead_x,
        .lead_y = (int16_t)lead_y,
        .heading = t->record.heading_2deg == SCOPE_HEADING_UNKNOWN
            ? SCOPE_NO_HEADING : (t->record.heading_2deg * SCOPE_ICON_HEADINGS + 90) / 180 % SCOPE_ICON_HEADINGS,
        .palette = t->record.palette & 15,
        .flags = t->record.flags,
        .label_slot = t->label_slot,
        .coasting = age >= COAST_US,
        .selected = t->record.icao24 == core->selected,
    };
    const char *name = t->record.callsign[0] != ' ' ? t->record.callsign : t->record.registration;
    int length = 8;
    while (length > 0 && name[length - 1] == ' ') {
        length--;
    }
    memcpy(item->label, name, length);
    return true;
}

scope_box_t scope_label_box(const scope_item_t *item)
{
    const int width = (int)strlen(item->label) * SCOPE_LABEL_CHAR_W;
    if (width == 0 || item->label_slot == SCOPE_LABEL_HIDDEN) {
        return (scope_box_t) {0};
    }
    const int gap = item->selected ? SCOPE_RING_RADIUS + 2 : SCOPE_ICON_SIZE / 2;
    int x = item->x - width / 2;
    int y = item->y - SCOPE_LABEL_H / 2;
    switch (item->label_slot) {
    case SCOPE_LABEL_RIGHT: x = item->x + gap; break;
    case SCOPE_LABEL_LEFT:  x = item->x - gap - width; break;
    case SCOPE_LABEL_ABOVE: y = item->y - gap - SCOPE_LABEL_H; break;
    default:                y = item->y + gap; break;
    }
    return (scope_box_t) {(int16_t)x, (int16_t)y, (int16_t)(x + width), (int16_t)(y + SCOPE_LABEL_H)};
}

scope_box_t scope_item_box(const scope_item_t *item)
{
    const int half = item->selected ? SCOPE_RING_RADIUS + 1 : SCOPE_ICON_SIZE / 2;
    const int tip_x = item->x + item->lead_x, tip_y = item->y + item->lead_y;
    scope_box_t box = {
        (int16_t)(item->x - half < tip_x ? item->x - half : tip_x),
        (int16_t)(item->y - half < tip_y ? item->y - half : tip_y),
        (int16_t)(item->x + half > tip_x + 1 ? item->x + half : tip_x + 1),
        (int16_t)(item->y + half > tip_y + 1 ? item->y + half : tip_y + 1),
    };
    const scope_box_t label = scope_label_box(item);
    if (label.x2 > label.x1) {
        box.x1 = label.x1 < box.x1 ? label.x1 : box.x1;
        box.y1 = label.y1 < box.y1 ? label.y1 : box.y1;
        box.x2 = label.x2 > box.x2 ? label.x2 : box.x2;
        box.y2 = label.y2 > box.y2 ? label.y2 : box.y2;
    }
    return box;
}

static bool overlap(const scope_box_t *a, const scope_box_t *b)
{
    return a->x1 < b->x2 && b->x1 < a->x2 && a->y1 < b->y2 && b->y1 < a->y2;
}

// True if the leader line runs out through this side.
static bool in_the_way(const scope_item_t *item, int slot)
{
    const int x = item->lead_x, y = item->lead_y;
    if (abs(x) <= SCOPE_ICON_SIZE / 2 && abs(y) <= SCOPE_ICON_SIZE / 2) {
        return false;  // hidden under the symbol
    }
    switch (slot) {
    case SCOPE_LABEL_RIGHT: return x > 0 && x >= abs(y);
    case SCOPE_LABEL_LEFT:  return x < 0 && -x >= abs(y);
    case SCOPE_LABEL_ABOVE: return y < 0 && -y >= abs(x);
    default:                return y > 0 && y >= abs(x);
    }
}

void scope_place_labels(scope_core_t *core, const scope_view_t *view, int64_t now)
{
    static scope_item_t others[SCOPE_PROTO_MAX_TARGETS];
    const int other_count = scope_layout(core, view, now, others);
    scope_box_t taken[SCOPE_PROTO_MAX_TARGETS];
    int count = 0;
    // Emergencies choose first, then the selected and watchlist aircraft, then the rest from the
    // centre outwards.
    for (int rank = 0; rank < 3; rank++) {
        for (int i = 0; i < core->count; i++) {
            scope_track_t *t = &core->tracks[i];
            const int own = t->record.flags & SCOPE_TGT_EMERGENCY ? 0 : t->record.flags & SCOPE_TGT_WATCHLIST || t->record.icao24 == core->selected ? 1 : 2;
            scope_item_t item;
            if (own != rank || !lay_out(core, t, view, now, &item)) {
                continue;
            }
            // Try the current side first, so that labels do not hop about.
            const uint8_t current = t->label_slot;
            t->label_slot = SCOPE_LABEL_HIDDEN;
            // The second round accepts a side that the leader line crosses. Only important
            // aircraft may cover another symbol, and then only if nothing else is free.
            for (int attempt = 0; attempt < (rank < 2 ? 20 : 10); attempt++) {
                const uint8_t slot = attempt % 5 == 0 ? current : (uint8_t)(attempt % 5 - 1);
                if (slot == SCOPE_LABEL_HIDDEN || in_the_way(&item, slot) != (attempt / 5 % 2 == 1)) {
                    continue;
                }
                item.label_slot = slot;
                const scope_box_t box = scope_label_box(&item);
                bool clear = box.x1 >= view->label_left && box.x2 <= view->label_right
                    && box.y1 >= view->label_top && box.y2 <= view->label_bottom;
                for (int k = 0; k < count && clear; k++) {
                    clear = !overlap(&box, &taken[k]);
                }
                for (int k = 0; k < other_count && clear && attempt < 10; k++) {
                    const scope_box_t symbol = {others[k].x - 8, others[k].y - 8, others[k].x + 8, others[k].y + 8};
                    clear = others[k].icao == item.icao || !overlap(&box, &symbol);
                }
                if (clear) {
                    t->label_slot = slot;
                    taken[count++] = box;
                    break;
                }
            }
        }
    }
}

int scope_layout(const scope_core_t *core, const scope_view_t *view, int64_t now, scope_item_t items[SCOPE_PROTO_MAX_TARGETS])
{
    int count = 0;
    for (int i = core->count - 1; i >= 0; i--) {
        count += lay_out(core, &core->tracks[i], view, now, &items[count]);
    }
    return count;
}

int scope_zoom(int32_t *precise, int pixels)
{
    // One pixel is a factor of 1 -+ 1/115, which makes two after 80 of them.
    const int32_t low = SCOPE_RANGE_MIN << 16, high = SCOPE_RANGE_MAX << 16;
    int32_t range = *precise;
    for (int i = abs(pixels); i > 0; i--) {
        range += pixels > 0 ? -range / 115 : range / 115;
        range = range < low ? low : range > high ? high : range;
    }
    *precise = range;
    return (range + 0x8000) >> 16;
}

uint32_t scope_pick(const scope_core_t *core, const scope_view_t *view, int64_t now, int x, int y, int reach)
{
    int best = reach * reach + 1;
    uint32_t found = 0;
    for (int i = 0; i < core->count; i++) {
        scope_item_t item;
        if (lay_out(core, &core->tracks[i], view, now, &item)) {
            const int d = (item.x - x) * (item.x - x) + (item.y - y) * (item.y - y);
            if (d < best) {
                best = d;
                found = item.icao;
            }
        }
    }
    return found;
}

uint32_t scope_step(const scope_core_t *core, const scope_view_t *view, int64_t now, uint32_t icao, int step)
{
    uint32_t previous = 0, first = 0;
    bool passed = false;
    for (int i = 0; i < core->count; i++) {
        const scope_track_t *t = &core->tracks[i];
        scope_item_t item;
        if (view ? !lay_out(core, t, view, now, &item) : age_us(core, t, now) >= DROP_US) {
            continue;
        }
        const uint32_t own = t->record.icao24;
        first = first ? first : own;
        if (passed) {
            return own;
        }
        if (own == icao) {
            if (step < 0) {
                return previous ? previous : own;
            }
            passed = true;
        }
        previous = own;
    }
    return passed ? icao : first;
}

static uint32_t square_root(uint64_t value)
{
    uint64_t root = 0;
    for (uint64_t bit = 1ULL << 62; bit; bit >>= 2) {
        if (value >= root + bit) {
            value -= root + bit;
            root = root >> 1 | bit;
        } else {
            root >>= 1;
        }
    }
    return (uint32_t)root;
}

bool scope_alive(const scope_core_t *core, const scope_track_t *track, int64_t now)
{
    return age_us(core, track, now) < DROP_US;
}

int scope_distance_tenths(const scope_core_t *core, const scope_track_t *track, int64_t now)
{
    int32_t north, east;
    position_dm(core, track, now, &north, &east);
    const uint32_t dm = square_root((uint64_t)((int64_t)north * north + (int64_t)east * east));
    return (int)((dm + DM_PER_NM / 20) / (DM_PER_NM / 10));
}
