// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-FileCopyrightText: 2026 Waveshare Team (pins and panel initialisation, see NOTICE)
// SPDX-License-Identifier: Apache-2.0

#include "board.h"

#include "driver/gpio.h"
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
#define PIN_BOOT     0
#define LCD_HOST     SPI2_HOST

#define EXIO_LCD_RST   IO_EXPANDER_PIN_NUM_0
#define EXIO_PANEL_PWR IO_EXPANDER_PIN_NUM_1
#define EXIO_TOUCH_RST IO_EXPANDER_PIN_NUM_2
#define EXIO_PWR_BTN   IO_EXPANDER_PIN_NUM_4
#define EXIO_SD_CS     IO_EXPANDER_PIN_NUM_7

#define TOUCH_ADDR_V1 0x38  // FT3168
#define TOUCH_ADDR_V2 0x15  // CST820

#define IMU_ADDR_A 0x6B
#define IMU_ADDR_B 0x6A

#define V2_COLUMN_OFFSET 16
#define I2C_TIMEOUT_MS   20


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
static i2c_master_dev_handle_t s_touch;
static i2c_master_dev_handle_t s_imu;
static esp_lcd_panel_io_handle_t s_panel_io;
static esp_lcd_panel_handle_t s_panel;
static board_revision_t s_revision;

static StaticSemaphore_t s_free_strips_storage;
static SemaphoreHandle_t s_free_strips;
static DMA_ATTR uint16_t s_strips[2][BOARD_STRIP_PIXELS];
static int s_next_strip;

static bool IRAM_ATTR on_flush_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_free_strips, &woken);
    return woken == pdTRUE;
}

static esp_err_t init_bus(void)
{
    const i2c_master_bus_config_t bus = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
    };
    return i2c_new_master_bus(&bus, &s_i2c);
}

static esp_err_t init_expander(void)
{
    if (!s_expander) {
        ESP_RETURN_ON_ERROR(esp_io_expander_new_i2c_tca9554(s_i2c, ESP_IO_EXPANDER_I2C_TCA9554_ADDRESS_000, &s_expander),
                            TAG, "io expander");
    }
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
    s_free_strips = xSemaphoreCreateCountingStatic(2, 2, &s_free_strips_storage);

    const spi_bus_config_t bus = SH8601_PANEL_BUS_QSPI_CONFIG(
        PIN_LCD_SCK, PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3, sizeof(s_strips[0]));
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

    // Panel RAM is random at power-up, so the brightness stays at zero until the caller has
    // drawn something.
    return esp_lcd_panel_disp_on_off(s_panel, true);
}

static esp_err_t write_register(i2c_master_dev_handle_t device, uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(device, data, sizeof(data), I2C_TIMEOUT_MS);
}

static esp_err_t read_registers(i2c_master_dev_handle_t device, uint8_t reg, uint8_t *out, size_t size)
{
    return i2c_master_transmit_receive(device, &reg, 1, out, size, I2C_TIMEOUT_MS);
}

static esp_err_t add_device(uint16_t address, i2c_master_dev_handle_t *device)
{
    const i2c_device_config_t config = {.device_address = address, .scl_speed_hz = 400000};
    return i2c_master_bus_add_device(s_i2c, &config, device);
}

static void configure_touch(void)
{
    if (s_revision == BOARD_REV_V2) {
        write_register(s_touch, 0xFE, 1);  // CST820: do not go to sleep, or it stops answering
    }
}

static esp_err_t init_inputs(void)
{
    const gpio_config_t button = {.pin_bit_mask = 1ULL << PIN_BOOT, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    ESP_RETURN_ON_ERROR(gpio_config(&button), TAG, "button");
    ESP_RETURN_ON_ERROR(add_device(s_revision == BOARD_REV_V1 ? TOUCH_ADDR_V1 : TOUCH_ADDR_V2, &s_touch), TAG, "touch");
    configure_touch();

    // The motion sensor is a convenience: without it the board still works.
    const uint16_t address = i2c_master_probe(s_i2c, IMU_ADDR_A, 100) == ESP_OK ? IMU_ADDR_A : IMU_ADDR_B;
    uint8_t id = 0;
    if (add_device(address, &s_imu) != ESP_OK || read_registers(s_imu, 0x00, &id, 1) != ESP_OK || id != 0x05) {
        ESP_LOGW(TAG, "no motion sensor");
        s_imu = NULL;
        return ESP_OK;
    }
    write_register(s_imu, 0x02, 0x60);  // CTRL1: step through registers when reading several
    write_register(s_imu, 0x03, 0x1D);  // CTRL2: 4 g full scale, 21 samples a second, low power
    write_register(s_imu, 0x08, 0x01);  // CTRL7: accelerometer on, gyroscope off
    return ESP_OK;
}

esp_err_t board_touch(bool *touching, int *x, int *y)
{
    // Number of points, then x and y of the first, high byte first with flags in its top
    // half. The FT3168 and the CST820 agree on this.
    uint8_t data[5];
    ESP_RETURN_ON_FALSE(s_touch, ESP_ERR_INVALID_STATE, TAG, "no touch");
    const esp_err_t err = read_registers(s_touch, 0x02, data, sizeof(data));
    if (err != ESP_OK) {
        return err;
    }
    *x = (data[1] & 0x0F) << 8 | data[2];
    *y = (data[3] & 0x0F) << 8 | data[4];
    const int points = data[0] & 0x0F;
    *touching = points >= 1 && points <= 5 && *x < BOARD_LCD_W && *y < BOARD_LCD_H;
    return ESP_OK;
}

void board_touch_reset(void)
{
    esp_io_expander_set_level(s_expander, EXIO_TOUCH_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    esp_io_expander_set_level(s_expander, EXIO_TOUCH_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(150));
    configure_touch();
}

esp_err_t board_acceleration(int16_t mg[3])
{
    uint8_t data[6];
    if (!s_imu) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    const esp_err_t err = read_registers(s_imu, 0x35, data, sizeof(data));
    for (int i = 0; i < 3 && err == ESP_OK; i++) {
        mg[i] = (int16_t)((int16_t)(data[2 * i + 1] << 8 | data[2 * i]) * 1000 / 8192);
    }
    return err;
}

bool board_boot_button(void)
{
    return gpio_get_level(PIN_BOOT) == 0;
}

// A chip can be left in the middle of a transfer when the processor is reset, and then holds
// the bus until it is clocked free. That, or a slow start, must not cost the display.
static esp_err_t find_chips(board_revision_t last_known)
{
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 5; attempt++) {
        if (attempt > 0) {
            ESP_LOGW(TAG, "chips not answering, attempt %d", attempt + 1);
            i2c_master_bus_reset(s_i2c);
            vTaskDelay(pdMS_TO_TICKS(300));
        }
        err = init_expander();
        if (err == ESP_OK) {
            err = detect_revision();
        }
        if (err == ESP_OK) {
            return ESP_OK;
        }
    }
    if (s_expander && last_known != BOARD_REV_UNKNOWN) {
        ESP_LOGW(TAG, "going by the revision found earlier; touch will not work");
        s_revision = last_known;
        return ESP_OK;
    }
    return err;
}

esp_err_t board_init(board_revision_t last_known)
{
    ESP_RETURN_ON_ERROR(init_bus(), TAG, "i2c bus");
    ESP_RETURN_ON_ERROR(find_chips(last_known), TAG, "chips");
    ESP_RETURN_ON_ERROR(init_inputs(), TAG, "inputs");
    return init_panel();
}

i2c_master_bus_handle_t board_i2c(void)
{
    return s_i2c;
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

uint16_t *board_strip(void)
{
    if (xSemaphoreTake(s_free_strips, pdMS_TO_TICKS(200)) != pdTRUE) {
        ESP_LOGE(TAG, "the panel did not finish in time");
        xSemaphoreGive(s_free_strips);  // carry on rather than wedge; the next push resynchronises
        xSemaphoreTake(s_free_strips, 0);
    }
    s_next_strip ^= 1;
    return s_strips[s_next_strip];
}

esp_err_t board_push(int x, int y, int w, int h)
{
    const esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, x, y, x + w, y + h, s_strips[s_next_strip]);
    if (err != ESP_OK) {
        xSemaphoreGive(s_free_strips);
    }
    return err;
}
