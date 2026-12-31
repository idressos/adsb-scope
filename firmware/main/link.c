// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "link.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// Three buffers: one being filled, one waiting, one being drawn. The lock covers only the
// swap of two pointers, so neither side ever waits for the other's work.
static link_frame_t s_frames[3];
static link_frame_t *s_back = &s_frames[0], *s_ready = &s_frames[1], *s_front = &s_frames[2];
static bool s_fresh;
static link_status_t s_status;
static bool s_was_up;
static link_detail_t s_detail;
static bool s_detail_fresh;
static char s_airspace[LINK_DETAIL_MAX + 1];
static bool s_airspace_fresh;
static atomic_uint s_selected;
static atomic_bool s_paused;
static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;

void link_init(void)
{
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
}

link_frame_t *link_back_buffer(void)
{
    return s_back;
}

void link_publish(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    link_frame_t *filled = s_back;
    // A frame the renderer never saw must not hide that the connection was new.
    filled->new_link |= s_fresh && s_ready->new_link;
    s_back = s_ready;
    s_ready = filled;
    s_fresh = true;
    xSemaphoreGive(s_lock);
}

const link_frame_t *link_take(void)
{
    const link_frame_t *result = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_fresh) {
        link_frame_t *old = s_front;
        s_front = s_ready;
        s_ready = old;
        s_fresh = false;
        result = s_front;
    }
    xSemaphoreGive(s_lock);
    return result;
}

void link_set_state(link_state_t state, const char *detail)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (state == LINK_UP && s_status.state != LINK_UP) {
        s_status.reconnects += s_was_up;
        s_was_up = true;
    }
    s_status.state = state;
    snprintf(s_status.detail, sizeof(s_status.detail), "%s", detail);
    xSemaphoreGive(s_lock);
}

void link_note_poll(bool answered, int64_t now)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.polls++;
    if (answered) {
        s_status.alive_us = now;
    } else {
        s_status.failures++;
    }
    xSemaphoreGive(s_lock);
}

link_status_t link_status(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const link_status_t copy = s_status;
    xSemaphoreGive(s_lock);
    return copy;
}

void link_select(uint32_t icao)
{
    atomic_store(&s_selected, icao);
}

uint32_t link_selected(void)
{
    return atomic_load(&s_selected);
}

void link_set_paused(bool paused)
{
    atomic_store(&s_paused, paused);
}

bool link_paused(void)
{
    return atomic_load(&s_paused);
}

void link_put_detail(uint32_t icao, const char *json, size_t length)
{
    if (json && length > LINK_DETAIL_MAX) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_detail.icao = icao;
    s_detail.found = json != NULL;
    if (json) {
        memcpy(s_detail.json, json, length);
        s_detail.json[length] = '\0';
    }
    s_detail_fresh = true;
    xSemaphoreGive(s_lock);
}

bool link_take_detail(link_detail_t *detail)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool fresh = s_detail_fresh;
    if (fresh) {
        *detail = s_detail;
        s_detail_fresh = false;
    }
    xSemaphoreGive(s_lock);
    return fresh;
}

void link_put_airspace(const char *json, size_t length)
{
    if (length > LINK_DETAIL_MAX) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(s_airspace, json, length);
    s_airspace[length] = '\0';
    s_airspace_fresh = true;
    xSemaphoreGive(s_lock);
}

bool link_take_airspace(char json[LINK_DETAIL_MAX + 1])
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool fresh = s_airspace_fresh;
    if (fresh) {
        strcpy(json, s_airspace);
        s_airspace_fresh = false;
    }
    xSemaphoreGive(s_lock);
    return fresh;
}
