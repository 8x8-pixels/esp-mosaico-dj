// Hardware configuration checked against esp-mosaico-bsp a4bfb426 (Apache-2.0).
// KO-mosaico audio.cpp is a read-only reference; no synthesizer code is imported.
#include "djlink_audio_onboard.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static esp_codec_dev_handle_t device;
static const audio_codec_ctrl_if_t *control;
static const audio_codec_data_if_t *data;
static const audio_codec_gpio_if_t *gpio;
static const audio_codec_if_t *codec;

void djlink_audio_onboard_close(void)
{
    if (device) { esp_codec_dev_set_out_mute(device, true); esp_codec_dev_close(device); esp_codec_dev_delete(device); }
    device = NULL;
    if (codec) audio_codec_delete_codec_if(codec);
    if (data) audio_codec_delete_data_if(data);
    if (control) audio_codec_delete_ctrl_if(control);
    if (gpio) audio_codec_delete_gpio_if(gpio);
    codec = NULL; data = NULL; control = NULL; gpio = NULL;
    gpio_config_t safe = {.pin_bit_mask = 1ULL << 45, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&safe);
    gpio_set_level(GPIO_NUM_45, 0);
}

esp_err_t djlink_audio_onboard_open(i2s_chan_handle_t channel)
{
    i2c_master_bus_handle_t bus;
    uint16_t version = 0;
    esp_err_t error = esp_efuse_read_field_blob(ESP_EFUSE_USER_DATA, &version, 16);
    if (error != ESP_OK) return error;
    if (version != 0x0100 && version != 0x0101 && version != 0x0102) return ESP_ERR_NOT_SUPPORTED;
    if (i2c_master_get_bus_handle(I2C_NUM_0, &bus) != ESP_OK) return ESP_ERR_INVALID_STATE;
    if (version == 0x0100) {
        gpio_config_t power = {.pin_bit_mask = 1ULL << 56, .mode = GPIO_MODE_OUTPUT};
        if ((error = gpio_config(&power)) != ESP_OK) return error;
        if ((error = gpio_set_level(GPIO_NUM_56, 1)) != ESP_OK) return error;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    audio_codec_i2c_cfg_t i2c = {.port = I2C_NUM_0, .addr = 0x19 << 1, .bus_handle = bus};
    control = audio_codec_new_i2c_ctrl(&i2c);
    audio_codec_i2s_cfg_t i2s = {.port = I2S_NUM_0, .tx_handle = channel};
    data = audio_codec_new_i2s_data(&i2s);
    gpio_reset_pin(GPIO_NUM_45);
    gpio = audio_codec_new_gpio();
    if (!control || !data || !gpio) goto fail;
    es8311_codec_cfg_t config = {.ctrl_if = control, .gpio_if = gpio,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC, .use_mclk = true, .pa_pin = 45,
        .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f}, .no_dac_ref = true, .mclk_div = 256};
    codec = es8311_codec_new(&config);
    if (!codec) goto fail;
    esp_codec_dev_cfg_t dev = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec, .data_if = data};
    device = esp_codec_dev_new(&dev);
    if (!device) goto fail;
    esp_codec_dev_sample_info_t format = {.bits_per_sample = 16, .channel = 2,
        .channel_mask = 3, .sample_rate = 48000, .mclk_multiple = 256};
    if (esp_codec_dev_open(device, &format) != ESP_CODEC_DEV_OK ||
        esp_codec_dev_set_out_vol(device, 60) != ESP_CODEC_DEV_OK ||
        esp_codec_dev_set_out_mute(device, false) != ESP_CODEC_DEV_OK) goto fail;
    return ESP_OK;
fail:
    djlink_audio_onboard_close();
    return ESP_FAIL;
}
