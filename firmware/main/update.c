// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "update.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "flat_json.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "settings.h"

static const char *TAG = "update";

#define FIRST_LOOK_US  (30 * 1000000LL)
#define LOOK_EVERY_US  (3600 * 1000000LL)
#define PROBATION_US   (300 * 1000000LL)
#define MAX_TRIES      2     // power may fail at the wrong moment once
#define ID_SIZE        17    // first 16 digits of the ELF hash, as the server names images

static atomic_int s_progress = -1;
static atomic_bool s_look_now;

int update_progress(void)
{
    return atomic_load(&s_progress);
}

void update_look_now(void)
{
    atomic_store(&s_look_now, true);
}

const char *update_own_id(void)
{
    // Not esp_app_get_elf_sha256: that one stops after nine digits.
    static char id[ID_SIZE];
    for (int i = 0; i < (ID_SIZE - 1) / 2 && !id[ID_SIZE - 2]; i++) {
        snprintf(id + 2 * i, 3, "%02x", esp_app_get_description()->app_elf_sha256[i]);
    }
    return id;
}

void update_check_last(void)
{
    char tried[ID_SIZE];
    if (settings_load_text("update_id", tried, sizeof(tried)) && tried[0] && strcmp(tried, update_own_id()) != 0
        && settings_load_number("update_open")) {
        settings_store_number("update_open", 0);
        settings_log("update to %s did not work out, back on %s", tried, update_own_id());
    }
}

void update_check_probation(bool drawing, bool heard_from_server)
{
    static bool settled;
    esp_ota_img_states_t state;
    if (settled) {
        return;
    }
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) != ESP_OK || state != ESP_OTA_IMG_PENDING_VERIFY) {
        settled = true;  // came by cable, or was accepted long ago
        return;
    }
    if (drawing && heard_from_server) {
        settled = true;
        esp_ota_mark_app_valid_cancel_rollback();
        settings_store_number("update_open", 0);
        settings_log("update to %s (%s) works, keeping it", update_own_id(), esp_app_get_description()->version);
    } else if (esp_timer_get_time() > PROBATION_US) {
        settings_log("update to %s does not work: %s", update_own_id(), drawing ? "no word from the server" : "no display");
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}

static const char BROKE_OFF[] = "the download broke off";

static const char *install(scope_http_t *http, const char *host, uint16_t port, const char *id, int size)
{
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (!target || size <= 0 || size > (int)target->size) {
        return "it does not fit";
    }
    esp_ota_handle_t handle;
    if (esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) {
        return "cannot prepare the flash";
    }
    const char *problem = NULL;
    int failures = 0;
    for (int offset = 0; offset < size && !problem;) {
        esp_task_wdt_reset();
        atomic_store(&s_progress, (int)((int64_t)offset * 100 / size));
        char path[64];
        snprintf(path, sizeof(path), "/firmware.bin?id=%s&offset=%d", id, offset);
        const scope_http_result_t result = scope_http_fetch(http, host, port, path, false);
        if (result == SCOPE_HTTP_FAILED && ++failures < 10) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        } else if (result != SCOPE_HTTP_BODY || http->body_length == 0 || offset + (int)http->body_length > size) {
            problem = BROKE_OFF;
        } else if (esp_ota_write(handle, http->body, http->body_length) != ESP_OK) {
            problem = "cannot write it to flash";
        } else {
            offset += http->body_length;
            failures = 0;
        }
    }
    if (problem) {
        esp_ota_abort(handle);
        return problem;
    }
    if (esp_ota_end(handle) != ESP_OK) {  // checks the hash and the signature
        return "it is damaged or not signed with our key";
    }
    return esp_ota_set_boot_partition(target) == ESP_OK ? NULL : "cannot select it";
}

void update_poll(scope_http_t *http, const char *host, uint16_t port)
{
    static int64_t next = FIRST_LOOK_US;
    const int64_t now = esp_timer_get_time();
    if (!atomic_exchange(&s_look_now, false) && now < next) {
        return;
    }
    next = now + LOOK_EVERY_US;
    esp_task_wdt_reset();
    if (scope_http_fetch(http, host, port, "/firmware.json", false) != SCOPE_HTTP_BODY) {
        return;
    }
    char id[ID_SIZE], size[12], tried[ID_SIZE] = "";
    const char *json = (const char *)http->body;
    if (!flat_json_get(json, "id", id, sizeof(id)) || strlen(id) != ID_SIZE - 1 || strcmp(id, update_own_id()) == 0) {
        return;
    }
    flat_json_get(json, "size", size, sizeof(size));
    settings_load_text("update_id", tried, sizeof(tried));
    const uint32_t tries = strcmp(tried, id) == 0 ? settings_load_number("update_tries") : 0;
    if (tries >= MAX_TRIES) {
        return;  // it has had its chance; the next build gets a new id
    }
    ESP_LOGI(TAG, "installing %s, %s bytes", id, size);
    settings_store_text("update_id", id);
    settings_store_number("update_tries", tries + 1);
    const char *problem = install(http, host, port, id, atoi(size));
    atomic_store(&s_progress, -1);
    if (problem == BROKE_OFF) {
        settings_store_number("update_tries", tries);  // the network's fault, not the image's
    }
    if (problem) {
        ESP_LOGE(TAG, "%s: %s", id, problem);
        char text[96];
        snprintf(text, sizeof(text), "update to %s refused: %s", id, problem);
        settings_store_text("update_note", text);  // logged by the main task
        return;
    }
    settings_store_number("update_open", 1);
    esp_restart();
}
