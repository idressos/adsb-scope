// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "input.h"

#include <stdatomic.h>
#include <stdlib.h>

#include "board.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "gesture.h"
#include "health.h"
#include "orientation.h"

static const char *TAG = "input";

#define PERIOD_MS       20
#define MOTION_EVERY    10     // samples: five times a second
#define MOVED_MG        150
#define FACE_DOWN_MG    800    // within about 35 degrees of flat
#define FACE_DOWN_US    1000000
#define FACE_UP_US      300000
#define TOUCH_ERROR_MAX 50     // a second without an answer: reset the chip

static QueueHandle_t s_queue;
static atomic_bool s_auto_rotate = true;
static atomic_int s_forced = -1;
static orientation_t s_orientation;
static input_status_t s_status;  // for people to look at; torn reads do no harm

void input_inject(input_event_t event)
{
    if (!s_queue) {
        return;  // no display, so no input either
    }
    xQueueSend(s_queue, &event, 0);
}

bool input_take(input_event_t *event)
{
    return xQueueReceive(s_queue, event, 0) == pdTRUE;
}

input_status_t input_status(void)
{
    return s_status;
}

void input_set_auto_rotate(bool on)
{
    atomic_store(&s_auto_rotate, on);
}

void input_force_orientation(int orientation)
{
    atomic_store(&s_forced, orientation);
}

static void send_simple(input_type_t type)
{
    input_inject((input_event_t) {.type = type});
}

static void check_touch(int64_t now)
{
    static gesture_state_t state;
    static int errors;
    static int64_t retry_at;
    static orientation_t turned_to;
    if (turned_to != s_orientation) {
        turned_to = s_orientation;
        state = (gesture_state_t) {0};  // the axes changed under the finger: start over
    }
    bool touching = false;
    int x = 0, y = 0;
    if (now >= retry_at) {
        if (board_touch(&touching, &x, &y) == ESP_OK) {
            errors = 0;
        } else {
            s_status.touch_errors++;
            if (++errors >= TOUCH_ERROR_MAX) {
                ESP_LOGW(TAG, "touch chip not answering, resetting it");
                board_touch_reset();
                s_status.touch_resets++;
                errors = 0;
                retry_at = now + 30000000;  // if it is really dead, do not spend all day on it
            }
        }
    }
    if (touching) {
        orientation_to_screen(s_orientation, &x, &y);
        s_status.last_x = (int16_t)x;
        s_status.last_y = (int16_t)y;
    }
    const gesture_t g = gesture_feed(&state, now, touching, x, y);
    static const input_type_t types[] = {
        [GESTURE_TAP] = INPUT_TAP, [GESTURE_SLIDE] = INPUT_SLIDE,
        [GESTURE_STEP_UP] = INPUT_STEP_UP, [GESTURE_STEP_DOWN] = INPUT_STEP_DOWN,
    };
    if (g.type != GESTURE_NONE) {
        input_inject((input_event_t) {types[g.type], g.x, g.y});
    }
}

static void check_motion(int64_t now)
{
    static int16_t before[3];
    static bool have_before, face_down;
    static int64_t since;
    int16_t mg[3];
    if (board_acceleration(mg) != ESP_OK) {
        return;
    }
    int change = 0;
    for (int i = 0; i < 3; i++) {
        change = abs(mg[i] - before[i]) > change ? abs(mg[i] - before[i]) : change;
        before[i] = s_status.mg[i] = mg[i];
    }
    if (have_before && change > MOVED_MG) {
        send_simple(INPUT_MOVED);
    }
    have_before = true;

    static orientation_state_t turning;
    orientation_feed(&turning, now, mg[0], mg[1]);
    const int forced = atomic_load(&s_forced);
    const orientation_t wanted = forced >= 0 ? (orientation_t)forced : atomic_load(&s_auto_rotate) ? turning.current : TOP_UP;
    if (wanted != s_orientation) {
        s_orientation = wanted;
        input_inject((input_event_t) {.type = INPUT_TURNED, .x = (int16_t)wanted});
    }

    const bool down = BOARD_FACE_DOWN_SIGN * mg[2] > FACE_DOWN_MG;
    if (down == face_down) {
        since = now;
    } else if (now - since >= (down ? FACE_DOWN_US : FACE_UP_US)) {
        face_down = down;
        send_simple(down ? INPUT_FACE_DOWN : INPUT_FACE_UP);
    }
}

static void input_task(void *arg)
{
    static button_state_t button;
    TickType_t wake = xTaskGetTickCount();
    esp_task_wdt_add(NULL);  // allocates, so before the next line
    health_watch_task(false);
    for (int n = 0;; n++) {
        const int64_t now = esp_timer_get_time();
        esp_task_wdt_reset();
        check_touch(now);
        const button_event_t event = button_feed(&button, now, board_boot_button());
        if (event != BUTTON_NONE) {
            send_simple(event == BUTTON_LONG ? INPUT_BUTTON_LONG : INPUT_BUTTON);
        }
        if (n % MOTION_EVERY == 0) {
            check_motion(now);
        }
        if (xTaskDelayUntil(&wake, pdMS_TO_TICKS(PERIOD_MS)) != pdTRUE) {
            wake = xTaskGetTickCount();  // a chip reset took longer: do not rush to catch up
        }
    }
}

void input_start(void)
{
    static StaticQueue_t queue;
    static uint8_t storage[16 * sizeof(input_event_t)];
    static StaticTask_t task;
    static StackType_t stack[3072];
    s_queue = xQueueCreateStatic(16, sizeof(input_event_t), storage, &queue);
    xTaskCreateStaticPinnedToCore(input_task, "input", sizeof(stack), NULL, 4, stack, &task, 0);
}
