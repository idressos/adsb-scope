// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "health.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "driver/temperature_sensor.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hal/wdt_hal.h"
#include "render.h"
#include "settings.h"

static const char *TAG = "health";

// Normal use leaves about 130 KB of internal memory free.
#define HEAP_MIN         (24 * 1024)
#define BLOCK_MIN        (8 * 1024)
#define LOW_HEAP_CHECKS  3            // in a row, ten seconds apart
#define SLOW_US          33333
#define SLOW_CHECKS      60           // ten minutes in a row
#define SLOW_MIN_FRAMES  64           // drawn since the last check
#define CHECK_EVERY_S    10
#define HOURS            24
#define LEAK_BYTES       4096         // decline over a day worth a warning

static health_status_t s_status;
static bool s_drawing;
static QueueHandle_t s_messages;
static atomic_uint s_own_allocations;
#define WATCHED_MAX 8
static TaskHandle_t s_watched[WATCHED_MAX];
static bool s_may_allocate[WATCHED_MAX];
static temperature_sensor_handle_t s_thermometer;
static wdt_hal_context_t s_rtc_watchdog = RWDT_HAL_CONTEXT_DEFAULT();

typedef struct {
    char text[96];
} message_t;

static void note(const char *format, ...)
{
    message_t message;
    va_list args;
    va_start(args, format);
    vsnprintf(message.text, sizeof(message.text), format, args);
    va_end(args);
    xQueueSend(s_messages, &message, 0);
}

bool health_take_message(char *out, int size)
{
    message_t message;
    if (!s_messages || xQueueReceive(s_messages, &message, 0) != pdTRUE) {
        return false;
    }
    snprintf(out, size, "%s", message.text);
    return true;
}

// Called by the heap for every allocation in the system. Its header puts it in fast memory.
void esp_heap_trace_alloc_hook(void *ptr, size_t size, uint32_t caps)
{
    const TaskHandle_t self = xTaskGetCurrentTaskHandle();
    for (int i = 0; i < WATCHED_MAX; i++) {
        if (s_watched[i] && s_watched[i] == self && !s_may_allocate[i]) {
            atomic_fetch_add(&s_own_allocations, 1);
        }
    }
}

void health_watch_task(bool may_allocate)
{
    static atomic_int used;
    const int slot = atomic_fetch_add(&used, 1);
    if (slot < WATCHED_MAX) {
        s_may_allocate[slot] = may_allocate;
        s_watched[slot] = xTaskGetCurrentTaskHandle();
    }
}

health_status_t health_status(void)
{
    health_status_t copy = s_status;
    copy.own_allocations = atomic_load(&s_own_allocations);
    copy.least_stack = UINT32_MAX;
    for (int i = 0; i < WATCHED_MAX; i++) {
        const uint32_t spare = s_watched[i] ? uxTaskGetStackHighWaterMark(s_watched[i]) : UINT32_MAX;
        copy.least_stack = spare < copy.least_stack ? spare : copy.least_stack;
    }
    return copy;
}

static void feed_rtc_watchdog(void)
{
    wdt_hal_write_protect_disable(&s_rtc_watchdog);
    wdt_hal_feed(&s_rtc_watchdog);
    wdt_hal_write_protect_enable(&s_rtc_watchdog);
}

// The reason goes to NVS, which works even when little else does.
static void restart(const char *why)
{
    ESP_LOGE(TAG, "restarting: %s", why);
    settings_store_text("restart_why", why);
    settings_store_number("restarts", s_status.restarts + 1);
    esp_restart();
}

static void check_memory(void)
{
    static int low;
    const size_t heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    low = heap < HEAP_MIN || block < BLOCK_MIN ? low + 1 : 0;
    if (low >= LOW_HEAP_CHECKS) {
        char why[64];
        snprintf(why, sizeof(why), "memory low: %u free, largest block %u", (unsigned)heap, (unsigned)block);
        restart(why);
    }
}

static void check_drawing(void)
{
    static int slow;
    static uint32_t drawn_before;
    const render_stats_t stats = render_stats();
    // The figure covers the last 256 frames drawn, which on a quiet screen may be hours old.
    const bool busy = stats.drawn - drawn_before >= SLOW_MIN_FRAMES;
    drawn_before = stats.drawn;
    slow = busy && stats.p99_us > SLOW_US ? slow + 1 : 0;
    if (slow >= SLOW_CHECKS) {
        char why[64];
        snprintf(why, sizeof(why), "drawing slow for ten minutes: p99 %u us", (unsigned)stats.p99_us);
        restart(why);
    }
}

// A leak shows as a falling hourly low, long before memory runs out.
static void each_hour(uint32_t low)
{
    static uint32_t lows[HOURS];
    static uint32_t count;
    static bool warned;
    lows[count++ % HOURS] = low;
    const uint32_t kept = count < HOURS ? count : HOURS;
    const uint32_t oldest = lows[count < HOURS ? 0 : count % HOURS];
    bool falling = kept == HOURS;
    for (uint32_t i = 1; i < kept && falling; i++) {
        falling = lows[(count + i) % HOURS] <= lows[(count + i - 1) % HOURS];
    }
    s_status.hours = count;
    s_status.heap_trend = (int32_t)low - (int32_t)oldest;
    if (falling && s_status.heap_trend <= -LEAK_BYTES && !warned) {
        warned = true;
        note("possible leak: memory fell by %d bytes over a day without recovering", (int)-s_status.heap_trend);
    }
    if (count > s_status.longest_uptime_h) {
        s_status.longest_uptime_h = count;  // stored by health_save_record
    }
}

void health_save_record(void)
{
    static uint32_t saved;
    if (s_status.longest_uptime_h != saved) {
        saved = s_status.longest_uptime_h;
        settings_store_number("longest_h", saved);
    }
}

static void health_task(void *arg)
{
    health_watch_task(false);
    uint32_t hour_low = UINT32_MAX;
    for (uint32_t second = 1;; second++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        feed_rtc_watchdog();
        const uint32_t heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        hour_low = heap < hour_low ? heap : hour_low;
        if (second % CHECK_EVERY_S == 0) {
            check_memory();
            float celsius;
            if (s_thermometer && temperature_sensor_get_celsius(s_thermometer, &celsius) == ESP_OK) {
                s_status.temperature_c = (int32_t)celsius;
            }
            if (s_drawing) {
                check_drawing();
            }
        }
        if (second % 3600 == 0) {
            each_hour(hour_low);
            hour_low = UINT32_MAX;
        }
    }
}

void health_start(bool drawing)
{
    static StaticQueue_t queue;
    static uint8_t storage[4 * sizeof(message_t)];
    static StaticTask_t task;
    static StackType_t stack[3072];
    s_drawing = drawing;
    s_messages = xQueueCreateStatic(4, sizeof(message_t), storage, &queue);
    s_status.restarts = settings_load_number("restarts");
    s_status.crashes = settings_load_number("crashes");
    s_status.longest_uptime_h = settings_load_number("longest_h");
    const temperature_sensor_config_t range = TEMPERATURE_SENSOR_CONFIG_DEFAULT(20, 100);
    if (temperature_sensor_install(&range, &s_thermometer) == ESP_OK) {
        temperature_sensor_enable(s_thermometer);
    }
    // The bootloader started this watchdog and it is still running. It is the last resort:
    // it needs neither the scheduler nor interrupts to reset the chip.
    feed_rtc_watchdog();
    xTaskCreateStaticPinnedToCore(health_task, "health", sizeof(stack), NULL, 10, stack, &task, 0);
}

void health_report_last_run(void)
{
    static const char *const reasons[] = {
        [ESP_RST_PANIC] = "a crash", [ESP_RST_INT_WDT] = "a stuck interrupt", [ESP_RST_TASK_WDT] = "a stuck task",
        [ESP_RST_WDT] = "the last-resort watchdog", [ESP_RST_BROWNOUT] = "low supply voltage",
        [ESP_RST_PWR_GLITCH] = "a glitch on the supply", [ESP_RST_CPU_LOCKUP] = "a processor lock-up",
    };
    const esp_reset_reason_t reason = esp_reset_reason();
    if ((unsigned)reason < sizeof(reasons) / sizeof(reasons[0]) && reasons[reason]) {
        settings_log("restarted after %s", reasons[reason]);
        settings_store_number("crashes", settings_load_number("crashes") + 1);
    }
    char why[96];
    if (settings_load_text("restart_why", why, sizeof(why)) && why[0]) {
        settings_log("restarted by the health monitor: %s", why);
        settings_store_text("restart_why", "");
    }

    // The crash itself stays in flash until the next one, for scripts/crash.sh. Its summary
    // is logged once.
    static esp_core_dump_summary_t crash;
    if (esp_core_dump_image_check() != ESP_OK || esp_core_dump_get_summary(&crash) != ESP_OK) {
        return;
    }
    const uint32_t mark = crash.exc_pc ^ crash.exc_tcb ^ crash.exc_bt_info.bt[0] ^ settings_load_number("crashes") << 24;
    if (settings_load_number("crash_mark") == mark || reason == ESP_RST_POWERON) {
        return;
    }
    settings_store_number("crash_mark", mark);
    char text[160] = "";
    int length = 0;
    for (uint32_t i = 0; i < crash.exc_bt_info.depth && i < 8; i++) {
        length += snprintf(text + length, sizeof(text) - length, " %08" PRIx32, crash.exc_bt_info.bt[i]);
    }
    settings_log("crash in task %.16s, firmware %.8s, at %08" PRIx32, crash.exc_task, (const char *)crash.app_elf_sha256, crash.exc_pc);
    settings_log("called from%s", text);
    char message[120];
    if (esp_core_dump_get_panic_reason(message, sizeof(message)) == ESP_OK) {
        settings_log("message: %s", message);
    }
}
