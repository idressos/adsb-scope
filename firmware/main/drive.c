// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "drive.h"

#include <stdatomic.h>
#include <string.h>

#include "diskio_wl.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tinyusb_msc.h"
#include "wear_levelling.h"

static const char *TAG = "drive";

#define VOLUME_LABEL "ADSB-SCOPE"
#define UNMOUNT_TIME_MS 1500

static tinyusb_msc_storage_handle_t s_storage;
static wl_handle_t s_wl = WL_INVALID_HANDLE;
static atomic_bool s_released;
static _Atomic(TaskHandle_t) s_switcher;  // set while a change of owner is our own doing
static SemaphoreHandle_t s_files;         // held while files are open, or while the PC takes over
static bool s_held_for_pc;
static bool s_borrowed;
static atomic_bool s_pc_saw_no_disk;

// The PC asks about once every two seconds whether the disk is there. drive_return has to
// know that it has asked while the answer was no: a disk that comes back sooner looks
// unchanged, and the PC would go on using, and might write back, its old copy of the files.
// The function belongs to esp_tinyusb, so it is wrapped by the linker (see CMakeLists.txt).
bool __real_tud_msc_test_unit_ready_cb(uint8_t lun);
bool __wrap_tud_msc_test_unit_ready_cb(uint8_t lun)
{
    const bool ready = __real_tud_msc_test_unit_ready_cb(lun);
    if (!ready) {
        atomic_store(&s_pc_saw_no_disk, true);
    }
    return ready;
}

static void on_storage_event(tinyusb_msc_storage_handle_t handle, tinyusb_msc_event_t *event, void *arg)
{
    if (atomic_load(&s_switcher) == xTaskGetCurrentTaskHandle()) {
        return;
    }
    // From here on it is the USB task, acting for the PC. It says START just before it takes
    // the file system away.
    if (event->id == TINYUSB_MSC_EVENT_MOUNT_START) {
        xSemaphoreTake(s_files, portMAX_DELAY);
        s_held_for_pc = true;
        return;
    }
    if (s_held_for_pc) {
        s_held_for_pc = false;
        xSemaphoreGive(s_files);
    }
    if (event->id == TINYUSB_MSC_EVENT_MOUNT_COMPLETE && event->mount_point == TINYUSB_MSC_STORAGE_MOUNT_APP) {
        atomic_store(&s_released, true);
    }
}

bool drive_lock(void)
{
    if (!s_files) {
        return false;
    }
    xSemaphoreTake(s_files, portMAX_DELAY);
    if (!drive_is_ours()) {
        xSemaphoreGive(s_files);
        return false;
    }
    return true;
}

void drive_unlock(void)
{
    xSemaphoreGive(s_files);
}

static void set_label(void)
{
    char path[] = "0:" VOLUME_LABEL;
    char label[24] = "";
    path[0] = '0' + ff_diskio_get_pdrv_wl(s_wl);
    char drive[] = {path[0], ':', '\0'};
    if (f_getlabel(drive, label, NULL) == FR_OK && strcmp(label, VOLUME_LABEL) != 0) {
        f_setlabel(path);
    }
}

esp_err_t drive_init(void)
{
    static StaticSemaphore_t files;
    s_files = xSemaphoreCreateMutexStatic(&files);
    const esp_partition_t *partition =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "config");
    ESP_RETURN_ON_FALSE(partition, ESP_ERR_NOT_FOUND, TAG, "no config partition");
    ESP_RETURN_ON_ERROR(wl_mount(partition, &s_wl), TAG, "wear levelling");

    const tinyusb_msc_driver_config_t driver = {.callback = on_storage_event};
    ESP_RETURN_ON_ERROR(tinyusb_msc_install_driver(&driver), TAG, "msc driver");
    const tinyusb_msc_storage_config_t storage = {
        .medium.wl_handle = s_wl,
        .mount_point = TINYUSB_MSC_STORAGE_MOUNT_APP,
        .fat_fs = {
            .base_path = DRIVE_PATH,
            .config = {.max_files = 2, .format_if_mount_failed = true},
        },
    };
    atomic_store(&s_switcher, xTaskGetCurrentTaskHandle());
    const esp_err_t err = tinyusb_msc_new_storage_spiflash(&storage, &s_storage);
    atomic_store(&s_switcher, NULL);
    ESP_RETURN_ON_ERROR(err, TAG, "storage");
    set_label();
    return ESP_OK;
}

bool drive_is_ours(void)
{
    tinyusb_msc_mount_point_t owner;
    return s_storage && tinyusb_msc_get_storage_mount_point(s_storage, &owner) == ESP_OK
        && owner == TINYUSB_MSC_STORAGE_MOUNT_APP;
}

bool drive_was_released(void)
{
    return atomic_exchange(&s_released, false);
}

static esp_err_t switch_to(tinyusb_msc_mount_point_t owner)
{
    atomic_store(&s_switcher, xTaskGetCurrentTaskHandle());
    const esp_err_t err = tinyusb_msc_set_storage_mount_point(s_storage, owner);
    atomic_store(&s_switcher, NULL);
    return err;
}

esp_err_t drive_borrow(void)
{
    ESP_RETURN_ON_FALSE(s_storage, ESP_ERR_INVALID_STATE, TAG, "no drive");
    if (drive_is_ours()) {
        return ESP_OK;
    }
    s_borrowed = true;
    atomic_store(&s_pc_saw_no_disk, false);
    return switch_to(TINYUSB_MSC_STORAGE_MOUNT_APP);
}

void drive_offer(void)
{
    if (tud_mounted() && drive_is_ours()) {
        switch_to(TINYUSB_MSC_STORAGE_MOUNT_USB);
    }
}

void drive_return(void)
{
    if (s_borrowed) {
        s_borrowed = false;
        for (int waited = 0; waited < 5000 && !atomic_load(&s_pc_saw_no_disk); waited += 50) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        // Then give the desktop time to unmount it. Ubuntu keeps showing the old files if the
        // disk is back within about a second.
        if (tud_mounted()) {
            vTaskDelay(pdMS_TO_TICKS(UNMOUNT_TIME_MS));
        }
        switch_to(TINYUSB_MSC_STORAGE_MOUNT_USB);
    }
}
