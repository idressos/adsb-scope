// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "wifi_link.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "health.h"
#include "link.h"
#include "render.h"
#include "scope_http.h"
#include "settings.h"
#include "update.h"

static const char *TAG = "wifi";

#define BACKOFF_MIN_MS 1000
#define BACKOFF_MAX_MS 30000
#define DETAIL_US      2000000
#define AIRSPACE_US    60000000
#define REPORT_US      60000000
#define RADIO_RESET_US (600 * 1000000LL)
#define RADIO_RESET_MAX_US (4 * 3600 * 1000000LL)

typedef struct {
    char    ssid[33], password[65], hostname[33], host[254];
    int32_t port, poll_ms;
} wanted_t;

static wanted_t s_wanted;
static SemaphoreHandle_t s_wanted_lock;
static atomic_bool s_wanted_changed;
static TaskHandle_t s_task;

static atomic_bool s_online;
static atomic_bool s_joining;
static atomic_int s_reason;
static scope_http_t s_http;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = data;
        atomic_store(&s_reason, event->reason);
        atomic_store(&s_online, false);
        atomic_store(&s_joining, false);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        atomic_store(&s_online, true);
        atomic_store(&s_joining, false);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        atomic_store(&s_online, false);
    }
}

// Every request goes through here: each may take several seconds, and four in a row would
// come close to the watchdog's limit.
static scope_http_result_t fetch(const wanted_t *now, const char *path, bool use_etag)
{
    esp_task_wdt_reset();
    return scope_http_fetch(&s_http, now->host, (uint16_t)now->port, path, use_etag);
}

static const char *explain(int reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        return "Wi-Fi network not found";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return "Wi-Fi password refused";
    default:
        return "Wi-Fi connection lost";
    }
}

static esp_err_t start_wifi(esp_netif_t **netif)
{
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "events");
    *netif = esp_netif_create_default_wifi_sta();
    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "init");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "events");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");
    return ESP_OK;
}

static void apply(const wanted_t *wanted, esp_netif_t *netif)
{
    wifi_config_t config = {.sta = {
        .scan_method = WIFI_ALL_CHANNEL_SCAN,  // several access points may share the name: take the strongest
        .sort_method = WIFI_CONNECT_AP_BY_SIGNAL,
        .pmf_cfg.capable = true,
    }};
    // These fields are fixed-size and need no terminator when full.
    memcpy(config.sta.ssid, wanted->ssid, strnlen(wanted->ssid, sizeof(config.sta.ssid)));
    memcpy(config.sta.password, wanted->password, strnlen(wanted->password, sizeof(config.sta.password)));
    esp_wifi_stop();
    atomic_store(&s_online, false);
    atomic_store(&s_joining, false);
    esp_netif_set_hostname(netif, wanted->hostname);
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_config(WIFI_IF_STA, &config));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_start());
}

// Sleeps in short steps, keeping the watchdog fed and waking early for new settings.
static void pause_ms(int64_t ms)
{
    const int64_t until = esp_timer_get_time() + ms * 1000;
    while (!atomic_load(&s_wanted_changed)) {
        esp_task_wdt_reset();
        const int64_t left = (until - esp_timer_get_time()) / 1000;
        if (left <= 0) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(left < 500 ? left : 500) + (left < 1));
    }
}

// Details of the selected aircraft: at once when it changes, then every two seconds.
static void fetch_detail(const wanted_t *now)
{
    static uint32_t last_icao;
    static int64_t next;
    const uint32_t icao = link_selected();
    const int64_t time = esp_timer_get_time();
    if (!icao || (icao == last_icao && time < next)) {
        return;
    }
    last_icao = icao;
    next = time + DETAIL_US;
    char path[24];
    snprintf(path, sizeof(path), "/flight/%s%06" PRIx32, icao & SCOPE_ICAO_NON_ICAO ? "~" : "", icao & 0xFFFFFF);
    const scope_http_result_t result = fetch(now, path, false);
    if (result == SCOPE_HTTP_BODY) {
        link_put_detail(icao, (const char *)s_http.body, s_http.body_length);
    } else if (result == SCOPE_HTTP_NOT_FOUND) {
        link_put_detail(icao, NULL, 0);
    }
    // A failure closes the connection, and the next frame poll reports it.
}

static void fetch_airspace(const wanted_t *now)
{
    static int64_t next;
    static uint32_t connection;
    const int64_t time = esp_timer_get_time();
    if (time < next && connection == s_http.connects) {
        return;
    }
    next = time + AIRSPACE_US;
    connection = s_http.connects;
    if (fetch(now, "/airspace.json", false) == SCOPE_HTTP_BODY) {
        link_put_airspace((const char *)s_http.body, s_http.body_length);
    }
}

// Tells the server how the board is doing.
static void send_report(const wanted_t *now)
{
    static int64_t next = 20000000;
    const int64_t time = esp_timer_get_time();
    if (time < next) {
        return;
    }
    next = time + REPORT_US;
    const render_stats_t r = render_stats();
    const health_status_t h = health_status();
    const link_status_t l = link_status();
    static char path[320];
    snprintf(path, sizeof(path), "/report?boots=%lu&up_s=%lld&heap=%u&heap_low=%u&block=%u&stack=%lu&own_alloc=%lu&p50_us=%lu&p99_us=%lu"
             "&max_us=%lu&late=%lu&polls=%lu&failures=%lu&reconnects=%lu&crashes=%lu&restarts=%lu&temp_c=%ld",
             (unsigned long)settings_boot_count(), time / 1000000, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned long)h.least_stack, (unsigned long)h.own_allocations, (unsigned long)r.p50_us, (unsigned long)r.p99_us,
             (unsigned long)r.max_us, (unsigned long)r.late, (unsigned long)l.polls, (unsigned long)l.failures, (unsigned long)l.reconnects,
             (unsigned long)h.crashes, (unsigned long)h.restarts, (long)h.temperature_c);
    fetch(now, path, false);
}

// Waits for the next poll, but attends to a new selection right away.
static void wait_for_poll(const wanted_t *now, int64_t until)
{
    static uint32_t seen;
    do {
        if (link_selected() != seen) {
            seen = link_selected();
            fetch_detail(now);
        }
        const int64_t left = (until - esp_timer_get_time()) / 1000;
        pause_ms(left < 50 ? left : 50);
    } while (esp_timer_get_time() < until && !atomic_load(&s_wanted_changed));
}

static void wifi_task(void *arg)
{
    static wanted_t now;
    esp_netif_t *netif = NULL;
    int backoff = BACKOFF_MIN_MS;
    int64_t offline_since = 0;
    int64_t answered_at = esp_timer_get_time();
    int64_t patience = RADIO_RESET_US;
    bool ever_answered = false;
    esp_task_wdt_add(NULL);
    scope_http_init(&s_http);
    const esp_err_t started = start_wifi(&netif);
    if (started != ESP_OK) {
        link_set_state(LINK_JOIN_FAILED, "Wi-Fi hardware fault");
        ESP_LOGE(TAG, "start: %s", esp_err_to_name(started));
        for (;;) {
            atomic_store(&s_wanted_changed, false);
            pause_ms(1000);
        }
    }

    health_watch_task(true);  // the network stack allocates on our behalf
    for (;;) {
        if (atomic_exchange(&s_wanted_changed, false)) {
            xSemaphoreTake(s_wanted_lock, portMAX_DELAY);
            const bool rejoin = strcmp(now.ssid, s_wanted.ssid) || strcmp(now.password, s_wanted.password)
                || strcmp(now.hostname, s_wanted.hostname);
            now = s_wanted;
            xSemaphoreGive(s_wanted_lock);
            scope_http_close(&s_http);
            backoff = BACKOFF_MIN_MS;
            if (rejoin && now.ssid[0]) {
                apply(&now, netif);
            }
        }
        if (!now.ssid[0] || !now.host[0]) {
            link_set_state(LINK_NOT_SET_UP, "");
            pause_ms(1000);
            continue;
        }

        if (!atomic_load(&s_online)) {
            scope_http_close(&s_http);
            // Retrying is enough when the network was away. If the radio itself has got into a
            // bad state, only starting it afresh helps.
            const int64_t time = esp_timer_get_time();
            offline_since = offline_since ? offline_since : time;
            if (time - offline_since > RADIO_RESET_US) {
                ESP_LOGW(TAG, "offline for ten minutes, restarting the radio");
                offline_since = time;
                apply(&now, netif);
            }
            if (atomic_load(&s_joining)) {
                pause_ms(100);
                continue;
            }
            const int reason = atomic_exchange(&s_reason, 0);
            if (reason) {
                ESP_LOGW(TAG, "%s (reason %d), retry in %d ms", explain(reason), reason, backoff);
                link_set_state(LINK_JOIN_FAILED, explain(reason));
                pause_ms(backoff);
                backoff = backoff * 2 < BACKOFF_MAX_MS ? backoff * 2 : BACKOFF_MAX_MS;
                if (atomic_load(&s_wanted_changed)) {
                    continue;
                }
            } else {
                link_set_state(LINK_JOINING, "Joining Wi-Fi");
            }
            atomic_store(&s_joining, true);
            if (esp_wifi_connect() != ESP_OK) {
                atomic_store(&s_joining, false);
                atomic_store(&s_reason, WIFI_REASON_UNSPECIFIED);
            }
            continue;
        }

        if (offline_since) {
            offline_since = 0;
            answered_at = esp_timer_get_time();
        }
        // Not before the first answer: a new firmware image has to prove itself even if the
        // board happens to lie on its face.
        if (link_paused() && ever_answered) {
            answered_at = esp_timer_get_time();
            pause_ms(200);
            continue;
        }
        const int64_t begun = esp_timer_get_time();
        esp_task_wdt_reset();
        const scope_http_result_t result = fetch(&now, "/scope.bin", true);
        const int64_t done = esp_timer_get_time();
        link_note_poll(result == SCOPE_HTTP_BODY || result == SCOPE_HTTP_UNCHANGED, done);
        if (result == SCOPE_HTTP_FAILED || result == SCOPE_HTTP_NOT_FOUND) {
            const char *why = result == SCOPE_HTTP_FAILED ? s_http.error : "not a scope server";
            ESP_LOGW(TAG, "%s: %s, retry in %d ms", now.host, why, backoff);
            link_set_state(LINK_NO_SERVER, why);
            // An access point may keep us registered and yet pass nothing on. More likely the
            // server is switched off, so wait longer each time.
            if (done - answered_at > patience) {
                ESP_LOGW(TAG, "no answer for %d minutes, joining the network afresh", (int)(patience / 60000000));
                answered_at = done;
                patience = patience * 2 < RADIO_RESET_MAX_US ? patience * 2 : RADIO_RESET_MAX_US;
                backoff = BACKOFF_MIN_MS;
                apply(&now, netif);
                continue;
            }
            pause_ms(backoff);
            backoff = backoff * 2 < BACKOFF_MAX_MS ? backoff * 2 : BACKOFF_MAX_MS;
            continue;
        }
        backoff = BACKOFF_MIN_MS;
        answered_at = done;
        patience = RADIO_RESET_US;
        ever_answered = true;
        link_set_state(LINK_UP, "");
        if (result == SCOPE_HTTP_BODY && s_http.body_length <= SCOPE_PROTO_MAX_FRAME) {
            link_frame_t *frame = link_back_buffer();
            memcpy(frame->bytes, s_http.body, s_http.body_length);
            frame->length = s_http.body_length;
            frame->received_us = done;
            frame->new_link = s_http.new_link;
            link_publish();
        }
        fetch_detail(&now);
        fetch_airspace(&now);
        send_report(&now);
        update_poll(&s_http, now.host, (uint16_t)now.port);
        wait_for_poll(&now, begun + now.poll_ms * 1000LL);
    }
}

void wifi_link_configure(const config_t *config)
{
    if (!s_task) {
        static StaticSemaphore_t lock;
        s_wanted_lock = xSemaphoreCreateMutexStatic(&lock);
    }
    xSemaphoreTake(s_wanted_lock, portMAX_DELAY);
    strcpy(s_wanted.ssid, config->wifi_ssid);
    strcpy(s_wanted.password, config->wifi_password);
    strcpy(s_wanted.hostname, config->wifi_hostname);
    strcpy(s_wanted.host, config->server_host);
    s_wanted.port = config->server_port;
    s_wanted.poll_ms = config->server_poll_ms;
    xSemaphoreGive(s_wanted_lock);
    atomic_store(&s_wanted_changed, true);
    if (!s_task) {
        static StackType_t stack[5120];
        static StaticTask_t storage;
        s_task = xTaskCreateStaticPinnedToCore(wifi_task, "link", sizeof(stack), NULL, 5, stack, &storage, 0);
    }
}
