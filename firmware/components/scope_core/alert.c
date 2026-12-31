// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "alert.h"

#include <string.h>

#define FORGET_US (10 * 60 * 1000000LL)

// The most important thing about this aircraft that is switched on.
static alert_kind_t kind_of(const scope_target_t *r, const alert_enabled_t *on)
{
    if (on->squawk && r->flags & SCOPE_TGT_EMERGENCY) {
        return ALERT_SQUAWK;
    }
    if (on->rapid_descent && r->flags & SCOPE_TGT_RAPID_DESCENT) {
        return ALERT_DESCENT;
    }
    if (on->orbiting && r->flags & SCOPE_TGT_ORBITING) {
        return ALERT_ORBITING;
    }
    return on->watchlist && r->flags & SCOPE_TGT_WATCHLIST ? ALERT_WATCHLIST : ALERT_NONE;
}

static bool handled(alert_state_t *s, uint32_t icao, alert_kind_t kind, uint16_t code, int64_t now)
{
    for (int i = 0; i < ALERT_REMEMBERED; i++) {
        if (s->handled[i].kind == kind && s->handled[i].icao == icao && s->handled[i].code == code) {
            if (now - s->handled[i].seen_us > FORGET_US) {
                s->handled[i].kind = ALERT_NONE;
                return false;
            }
            s->handled[i].seen_us = now;
            return true;
        }
    }
    return false;
}

bool alert_update(alert_state_t *s, const scope_core_t *core, const alert_enabled_t *enabled, bool feed_is_fresh, int64_t now)
{
    if (!feed_is_fresh) {
        return false;
    }
    // An emergency stays until it is acknowledged, even if the aircraft is lost. Anything
    // else goes away by itself when it is over, or when its alarm is switched off.
    if (s->active.kind != ALERT_NONE) {
        const scope_track_t *t = scope_find(core, s->active.icao);
        const bool over = !t || kind_of(&t->record, enabled) != s->active.kind;
        if (over && (s->active.kind != ALERT_SQUAWK || !enabled->squawk)) {
            s->active.kind = ALERT_NONE;
        }
    }

    const scope_target_t *worst = NULL;
    alert_kind_t worst_kind = s->active.kind;
    for (int i = 0; i < core->count; i++) {
        const scope_target_t *r = &core->tracks[i].record;
        const alert_kind_t kind = kind_of(r, enabled);
        const uint16_t code = kind == ALERT_SQUAWK ? r->squawk : 0;
        if (kind == ALERT_NONE || handled(s, r->icao24, kind, code, now)) {
            continue;
        }
        if (kind > worst_kind) {
            worst = r;
            worst_kind = kind;
        }
    }
    if (!worst) {
        return false;
    }
    s->active = (alert_t) {.kind = worst_kind, .icao = worst->icao24, .code = worst_kind == ALERT_SQUAWK ? worst->squawk : 0};
    const char *name = worst->callsign[0] != ' ' ? worst->callsign : worst->registration;
    int length = 8;
    while (length > 0 && name[length - 1] == ' ') {
        length--;
    }
    memcpy(s->active.name, name, length);
    return true;
}

void alert_acknowledge(alert_state_t *s, int64_t now)
{
    if (s->active.kind == ALERT_NONE) {
        return;
    }
    int slot = 0;
    for (int i = 0; i < ALERT_REMEMBERED; i++) {
        if (s->handled[i].kind == ALERT_NONE) {
            slot = i;
            break;
        }
        if (s->handled[i].seen_us < s->handled[slot].seen_us) {
            slot = i;
        }
    }
    s->handled[slot].icao = s->active.icao;
    s->handled[slot].kind = s->active.kind;
    s->handled[slot].code = s->active.code;
    s->handled[slot].seen_us = now;
    s->active.kind = ALERT_NONE;
}

const char *alert_title(const alert_t *alert)
{
    switch (alert->kind) {
    case ALERT_SQUAWK:    return alert->code == 7500 ? "HIJACK" : alert->code == 7600 ? "RADIO LOST" : "EMERGENCY";
    case ALERT_DESCENT:   return "FAST DESCENT";
    case ALERT_ORBITING:  return "CIRCLING";
    case ALERT_WATCHLIST: return "WATCHLIST";
    default:              return "";
    }
}
