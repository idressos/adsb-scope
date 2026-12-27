// Phase 1: bring the board up, clear the panel, show that it worked.

#include <inttypes.h>

#include "board.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "scope_proto.h"

static const char *TAG = "main";

#define REPORT_PERIOD_MS 60000

// A cleared AMOLED is indistinguishable from a dead one, so draw a pattern whose
// faults are visible: a white edge on all four sides proves the window offset (V2
// panels start at column 16), and red, green, blue top to bottom proves byte order.
static esp_err_t draw_bringup_pattern(void)
{
    esp_err_t err = board_fill_rect(0, 0, BOARD_LCD_W, BOARD_LCD_H, BOARD_RGB565(255, 255, 255));
    if (err == ESP_OK) {
        err = board_fill_rect(2, 2, BOARD_LCD_W - 4, BOARD_LCD_H - 4, 0);
    }
    static const uint16_t bars[] = {
        BOARD_RGB565(255, 0, 0), BOARD_RGB565(0, 255, 0), BOARD_RGB565(0, 0, 255),
    };
    for (int i = 0; err == ESP_OK && i < 3; i++) {
        err = board_fill_rect(124, 164 + i * 40, 120, 40, bars[i]);
    }
    return err;
}

void app_main(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    ESP_LOGI(TAG, "adsb-scope %s, protocol v%d", app->version, SCOPE_PROTO_VERSION);

    // Any failure leaves the firmware running and logging. Rebooting would only
    // repeat the same fault, and a boot loop hides the reason for it.
    esp_err_t err = board_init();
    if (err == ESP_OK) {
        err = draw_bringup_pattern();
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "display up: %s", board_revision_name());
    } else {
        ESP_LOGE(TAG, "display unavailable: %s", esp_err_to_name(err));
    }

    for (;;) {
        ESP_LOGI(TAG, "up %" PRId64 " s, internal free %u largest %u, psram free %u, stack spare %u",
                 esp_timer_get_time() / 1000000,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)uxTaskGetStackHighWaterMark(NULL));
        vTaskDelay(pdMS_TO_TICKS(REPORT_PERIOD_MS));
    }
}
