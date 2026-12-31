// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

#include "sound.h"

#include <math.h>
#include <stdatomic.h>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sound";

// From Waveshare's board definition, like the rest of the pins.
#define PIN_MCLK 16
#define PIN_BCLK 9
#define PIN_WS   45
#define PIN_DOUT 8
#define PIN_AMP  46

#define RATE  16000
#define CHUNK 160   // 10 ms
#define RAMP  80    // samples of fade at either end of a note, against clicks
#define LEVEL 12000

typedef struct {
    int16_t hz, ms;  // 0 Hz is a pause
} note_t;

static const note_t notice[] = {{660, 120}, {880, 160}, {0, 0}};
static const note_t alarm_[] = {{880, 180}, {660, 180}, {880, 180}, {660, 180}, {880, 180}, {660, 260}, {0, 0}};

static esp_codec_dev_handle_t s_device;
static TaskHandle_t s_task;
static atomic_int s_volume = 60;
static int16_t s_sine[256];
static int16_t s_samples[2 * CHUNK];  // left and right

static void play_note(const note_t *note)
{
    const int total = note->ms * RATE / 1000 / CHUNK * CHUNK;
    const uint32_t step = (uint32_t)(((uint64_t)note->hz << 32) / RATE);
    uint32_t phase = 0;
    for (int n = 0; n < total;) {
        for (int i = 0; i < CHUNK; i++, n++, phase += step) {
            const int edge = n < total - 1 - n ? n : total - 1 - n;
            const int gain = edge < RAMP ? edge : RAMP;
            s_samples[2 * i] = s_samples[2 * i + 1] = note->hz ? (int16_t)(s_sine[phase >> 24] * gain / RAMP) : 0;
        }
        esp_codec_dev_write(s_device, s_samples, sizeof(s_samples));
    }
}

static void sound_task(void *arg)
{
    static const note_t silence = {0, 60};
    for (;;) {
        uint32_t sound;
        xTaskNotifyWait(0, UINT32_MAX, &sound, portMAX_DELAY);
        const int volume = atomic_load(&s_volume);
        if (volume == 0) {
            continue;
        }
        esp_codec_dev_set_out_vol(s_device, volume);
        play_note(&silence);
        gpio_set_level(PIN_AMP, 1);  // the amplifier hisses, so it is on only while needed
        for (const note_t *note = sound == SOUND_ALARM ? alarm_ : notice; note->ms; note++) {
            play_note(note);
        }
        play_note(&silence);
        vTaskDelay(pdMS_TO_TICKS(100));
        gpio_set_level(PIN_AMP, 0);
        xTaskNotifyStateClear(NULL);
    }
}

esp_err_t sound_init(i2c_master_bus_handle_t bus)
{
    for (int i = 0; i < 256; i++) {
        s_sine[i] = (int16_t)(LEVEL * sinf(i * 2 * (float)M_PI / 256));
    }
    const gpio_config_t amplifier = {.pin_bit_mask = 1ULL << PIN_AMP, .mode = GPIO_MODE_OUTPUT};
    ESP_RETURN_ON_ERROR(gpio_config(&amplifier), TAG, "amplifier");
    gpio_set_level(PIN_AMP, 0);

    i2s_chan_handle_t channel;
    i2s_chan_config_t channel_config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel_config.auto_clear = true;  // silence, not the last sample over and over, when idle
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel_config, &channel, NULL), TAG, "i2s");
    const i2s_std_config_t format = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = PIN_MCLK, .bclk = PIN_BCLK, .ws = PIN_WS, .dout = PIN_DOUT, .din = I2S_GPIO_UNUSED},
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(channel, &format), TAG, "i2s format");

    audio_codec_i2s_cfg_t data = {.port = I2S_NUM_0, .tx_handle = channel};
    audio_codec_i2c_cfg_t control = {.addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus};
    es8311_codec_cfg_t codec = {
        .ctrl_if = audio_codec_new_i2c_ctrl(&control),
        .gpio_if = audio_codec_new_gpio(),
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = -1,  // driven above
        .use_mclk = true,
    };
    ESP_RETURN_ON_FALSE(codec.ctrl_if, ESP_FAIL, TAG, "codec control");
    esp_codec_dev_cfg_t device = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = es8311_codec_new(&codec),
        .data_if = audio_codec_new_i2s_data(&data),
    };
    ESP_RETURN_ON_FALSE(device.codec_if && device.data_if, ESP_FAIL, TAG, "codec");
    esp_codec_dev_handle_t handle = esp_codec_dev_new(&device);
    esp_codec_dev_sample_info_t samples = {.sample_rate = RATE, .channel = 2, .bits_per_sample = 16};
    ESP_RETURN_ON_FALSE(handle && esp_codec_dev_open(handle, &samples) == ESP_CODEC_DEV_OK, ESP_FAIL, TAG, "codec open");
    s_device = handle;

    static StackType_t stack[3072];
    static StaticTask_t storage;
    s_task = xTaskCreateStaticPinnedToCore(sound_task, "sound", sizeof(stack), NULL, 3, stack, &storage, 0);
    return ESP_OK;
}

void sound_set_volume(int percent)
{
    atomic_store(&s_volume, percent);
}

void sound_play(sound_t sound)
{
    if (s_task) {
        xTaskNotify(s_task, sound, eSetValueWithoutOverwrite);
    }
}
