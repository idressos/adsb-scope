#include "board.h"

#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_io_expander_tca9554.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_sh8601.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "board";

// Pins, addresses and init sequences are from Waveshare's own board definition
// (component waveshare/waveshare_boards 0.4.1, esp32_s3_touch_amoled_1_8).
#define PIN_I2C_SDA  15
#define PIN_I2C_SCL  14
#define PIN_LCD_CS   12
#define PIN_LCD_SCK  11
#define PIN_LCD_D0   4
#define PIN_LCD_D1   5
#define PIN_LCD_D2   6
#define PIN_LCD_D3   7
#define LCD_HOST     SPI2_HOST

#define EXIO_LCD_RST   IO_EXPANDER_PIN_NUM_0
#define EXIO_PANEL_PWR IO_EXPANDER_PIN_NUM_1
#define EXIO_TOUCH_RST IO_EXPANDER_PIN_NUM_2
#define EXIO_PWR_BTN   IO_EXPANDER_PIN_NUM_4
#define EXIO_SD_CS     IO_EXPANDER_PIN_NUM_7

#define TOUCH_ADDR_V1 0x38  // FT3168
#define TOUCH_ADDR_V2 0x15  // CST820

#define V2_COLUMN_OFFSET 16

#define FILL_ROWS 16

static const sh8601_lcd_init_cmd_t v1_init[] = {
    {0x11, NULL, 0, 120},
    {0x44, (const uint8_t[]){0x01, 0xD1}, 2, 0},
    {0x35, (const uint8_t[]){0x00}, 1, 0},
    {0x53, (const uint8_t[]){0x20}, 1, 10},
    {0x2A, (const uint8_t[]){0x00, 0x00, 0x01, 0x6F}, 4, 0},
    {0x2B, (const uint8_t[]){0x00, 0x00, 0x01, 0xBF}, 4, 0},
    {0x51, (const uint8_t[]){0x00}, 1, 10},
    {0x29, NULL, 0, 10},
};

static const co5300_lcd_init_cmd_t v2_init[] = {
    {0xFE, (const uint8_t[]){0x00}, 1, 0},
    {0xC4, (const uint8_t[]){0x80}, 1, 0},
    {0x3A, (const uint8_t[]){0x55}, 1, 0},
    {0x35, (const uint8_t[]){0x00}, 1, 0},
    {0x53, (const uint8_t[]){0x20}, 1, 0},
    {0x51, (const uint8_t[]){0x00}, 1, 0},
    {0x63, (const uint8_t[]){0xFF}, 1, 0},
    {0x2A, (const uint8_t[]){0x00, 0x00, 0x01, 0x6F}, 4, 0},
    {0x2B, (const uint8_t[]){0x00, 0x00, 0x01, 0xBF}, 4, 0},
    {0x11, NULL, 0, 100},
    {0x29, NULL, 0, 0},
};

static i2c_master_bus_handle_t s_i2c;
static esp_io_expander_handle_t s_expander;
static esp_lcd_panel_io_handle_t s_panel_io;
static esp_lcd_panel_handle_t s_panel;
static board_revision_t s_revision;

static StaticSemaphore_t s_flush_done_storage;
static SemaphoreHandle_t s_flush_done;
static DMA_ATTR uint16_t s_fill_buf[BOARD_LCD_W * FILL_ROWS];

static bool IRAM_ATTR on_flush_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_flush_done, &woken);
    return woken == pdTRUE;
}

static esp_err_t init_expander(void)
{
    const i2c_master_bus_config_t bus = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus, &s_i2c), TAG, "i2c bus");
    ESP_RETURN_ON_ERROR(esp_io_expander_new_i2c_tca9554(s_i2c, ESP_IO_EXPANDER_I2C_TCA9554_ADDRESS_000, &s_expander),
                        TAG, "io expander");
    ESP_RETURN_ON_ERROR(esp_io_expander_set_dir(s_expander, EXIO_PWR_BTN, IO_EXPANDER_INPUT), TAG, "power button");
    ESP_RETURN_ON_ERROR(esp_io_expander_set_dir(s_expander, EXIO_SD_CS, IO_EXPANDER_OUTPUT), TAG, "sd select dir");
    ESP_RETURN_ON_ERROR(esp_io_expander_set_level(s_expander, EXIO_SD_CS, 1), TAG, "sd select");

    const uint32_t resets = EXIO_LCD_RST | EXIO_PANEL_PWR | EXIO_TOUCH_RST;
    ESP_RETURN_ON_ERROR(esp_io_expander_set_dir(s_expander, resets, IO_EXPANDER_OUTPUT), TAG, "reset dir");
    ESP_RETURN_ON_ERROR(esp_io_expander_set_level(s_expander, resets, 0), TAG, "reset assert");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(esp_io_expander_set_level(s_expander, resets, 1), TAG, "reset release");
    vTaskDelay(pdMS_TO_TICKS(150));
    return ESP_OK;
}

// The panel cannot be identified over QSPI, but each revision has its own touch chip.
// TODO(phase 8): remember the last revision in NVS so a dead touch chip does not also
// take the display down.
static esp_err_t detect_revision(void)
{
    if (i2c_master_probe(s_i2c, TOUCH_ADDR_V2, 100) == ESP_OK) {
        s_revision = BOARD_REV_V2;
    } else if (i2c_master_probe(s_i2c, TOUCH_ADDR_V1, 100) == ESP_OK) {
        s_revision = BOARD_REV_V1;
    } else {
        ESP_LOGE(TAG, "no touch chip at 0x%02x or 0x%02x, cannot tell which panel is fitted",
                 TOUCH_ADDR_V1, TOUCH_ADDR_V2);
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "%s", board_revision_name());
    return ESP_OK;
}

static esp_err_t init_panel(void)
{
    s_flush_done = xSemaphoreCreateBinaryStatic(&s_flush_done_storage);

    const spi_bus_config_t bus = SH8601_PANEL_BUS_QSPI_CONFIG(
        PIN_LCD_SCK, PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3, sizeof(s_fill_buf));
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "spi bus");

    const esp_lcd_panel_io_spi_config_t io = SH8601_PANEL_IO_QSPI_CONFIG(PIN_LCD_CS, on_flush_done, NULL);
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io, &s_panel_io), TAG, "panel io");

    esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    if (s_revision == BOARD_REV_V1) {
        sh8601_vendor_config_t vendor = {
            .init_cmds = v1_init,
            .init_cmds_size = sizeof(v1_init) / sizeof(v1_init[0]),
            .flags.use_qspi_interface = 1,
        };
        dev.vendor_config = &vendor;
        ESP_RETURN_ON_ERROR(esp_lcd_new_panel_sh8601(s_panel_io, &dev, &s_panel), TAG, "sh8601");
    } else {
        co5300_vendor_config_t vendor = {
            .init_cmds = v2_init,
            .init_cmds_size = sizeof(v2_init) / sizeof(v2_init[0]),
            .flags.use_qspi_interface = 1,
        };
        dev.vendor_config = &vendor;
        ESP_RETURN_ON_ERROR(esp_lcd_new_panel_co5300(s_panel_io, &dev, &s_panel), TAG, "co5300");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, V2_COLUMN_OFFSET, 0), TAG, "gap");
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");

    // Panel RAM is random at power-up. Clear it while the brightness is still zero.
    ESP_RETURN_ON_ERROR(board_fill_rect(0, 0, BOARD_LCD_W, BOARD_LCD_H, 0), TAG, "clear");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "display on");
    return board_set_brightness(0xFF);
}

esp_err_t board_init(void)
{
    ESP_RETURN_ON_ERROR(init_expander(), TAG, "expander");
    ESP_RETURN_ON_ERROR(detect_revision(), TAG, "revision");
    return init_panel();
}

board_revision_t board_revision(void)
{
    return s_revision;
}

const char *board_revision_name(void)
{
    switch (s_revision) {
    case BOARD_REV_V1: return "board V1 (SH8601 + FT3168)";
    case BOARD_REV_V2: return "board V2 (CO5300 + CST820)";
    default:           return "board revision unknown";
    }
}

esp_err_t board_set_brightness(uint8_t level)
{
    // Over QSPI a register write is opcode 0x02, then the register in the middle byte.
    return esp_lcd_panel_io_tx_param(s_panel_io, (0x02 << 24) | (0x51 << 8), &level, 1);
}

esp_err_t board_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    ESP_RETURN_ON_FALSE(((x | y | w | h) & 1) == 0 && w > 0 && h > 0 && x >= 0 && y >= 0
                        && x + w <= BOARD_LCD_W && y + h <= BOARD_LCD_H,
                        ESP_ERR_INVALID_ARG, TAG, "bad rect %d,%d %dx%d", x, y, w, h);
    for (int i = 0; i < w * FILL_ROWS; i++) {
        s_fill_buf[i] = color;
    }
    for (int row = 0; row < h; row += FILL_ROWS) {
        const int rows = h - row < FILL_ROWS ? h - row : FILL_ROWS;
        ESP_RETURN_ON_ERROR(esp_lcd_panel_draw_bitmap(s_panel, x, y + row, x + w, y + row + rows, s_fill_buf),
                            TAG, "draw");
        ESP_RETURN_ON_FALSE(xSemaphoreTake(s_flush_done, pdMS_TO_TICKS(200)) == pdTRUE, ESP_ERR_TIMEOUT, TAG, "flush");
    }
    return ESP_OK;
}
