#include "djlink_settings.h"
#include <stdatomic.h>
#include "nvs.h"
#include "nvs_flash.h"

#define DEFAULT_VALUE (2u | 16u | (100u << 8) | (100u << 16) | (0x81u << 24))
static atomic_uint current = DEFAULT_VALUE, saved = DEFAULT_VALUE;
static atomic_bool saved_valid;

bool djlink_settings_set(unsigned backend, unsigned volume, unsigned brightness)
{
    if ((backend != 1 && backend != 2) || volume > 100 || brightness < 10 || brightness > 100) return false;
    unsigned quantum = atomic_load(&current) & 0xff00001cu;
    atomic_store(&current, backend | (volume << 8) | (brightness << 16) | quantum);
    return true;
}

bool djlink_settings_set_quantize(bool enabled, unsigned divisor)
{
    if (divisor != 1 && divisor != 2 && divisor != 4 && divisor != 8) return false;
    unsigned value = atomic_load(&current) & 0x00ffffffu;
    atomic_store(&current, value | ((divisor | (enabled ? 128u : 0)) << 24));
    return true;
}

djlink_settings_t djlink_settings_get(void)
{
    unsigned value = atomic_load(&current);
    return (djlink_settings_t){.backend = value & 3, .volume = (value >> 8) & 255,
        .brightness = (value >> 16) & 255, .dirty = !atomic_load(&saved_valid) || value != atomic_load(&saved),
        .quantize = (value >> 31) != 0, .quantize_divisor = (value >> 24) & 127,
        .snap = (value & 16) != 0, .snap_divisor = 1u << ((value >> 2) & 3)};
}

bool djlink_settings_set_snap(bool enabled, unsigned divisor)
{
    unsigned exponent;
    switch (divisor) { case 1: exponent = 0; break; case 2: exponent = 1; break;
        case 4: exponent = 2; break; case 8: exponent = 3; break; default: return false; }
    unsigned value = atomic_load(&current) & ~0x1cu;
    atomic_store(&current, value | (exponent << 2) | (enabled ? 16u : 0));
    return true;
}

esp_err_t djlink_settings_init(void)
{
    atomic_store(&current, DEFAULT_VALUE); atomic_store(&saved, DEFAULT_VALUE); atomic_store(&saved_valid, false);
    esp_err_t error = nvs_flash_init();
    if (error != ESP_OK) return error;
    nvs_handle_t handle;
    error = nvs_open("djlink_ui", NVS_READONLY, &handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (error != ESP_OK) return error;
    uint8_t bytes[8]; size_t size = sizeof(bytes);
    unsigned version = 3;
    error = nvs_get_blob(handle, "prefs_v3", bytes, &size);
    if (error == ESP_ERR_NVS_NOT_FOUND) { version = 2; size = 6; error = nvs_get_blob(handle, "prefs_v2", bytes, &size); }
    if (error == ESP_ERR_NVS_NOT_FOUND) { version = 1; size = 4; error = nvs_get_blob(handle, "prefs_v1", bytes, &size); }
    nvs_close(handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (error != ESP_OK) return error;
    if (size != (version == 1 ? 4u : version == 2 ? 6u : 8u) || bytes[0] != version ||
        (bytes[1] != 1 && bytes[1] != 2) || bytes[2] > 100 || bytes[3] < 10 || bytes[3] > 100 ||
        (version >= 2 && (bytes[4] > 1 || (bytes[5] != 1 && bytes[5] != 2 && bytes[5] != 4 && bytes[5] != 8))) ||
        (version == 3 && (bytes[6] > 1 || (bytes[7] != 1 && bytes[7] != 2 && bytes[7] != 4 && bytes[7] != 8))))
        return ESP_ERR_INVALID_RESPONSE;
    djlink_settings_set(bytes[1], bytes[2], bytes[3]);
    if (version >= 2) { djlink_settings_set_quantize(bytes[4] != 0, bytes[5]);
        djlink_settings_set_snap(version == 3 ? bytes[6] != 0 : bytes[4] != 0, version == 3 ? bytes[7] : bytes[5]); }
    atomic_store(&saved, atomic_load(&current)); atomic_store(&saved_valid, version == 3);
    return ESP_OK;
}

esp_err_t djlink_settings_save(void)
{
    unsigned value = atomic_load(&current);
    uint8_t bytes[] = {3, value & 3, (value >> 8) & 255, (value >> 16) & 255,
        value >> 31, (value >> 24) & 127, (value & 16) != 0, 1u << ((value >> 2) & 3)};
    nvs_handle_t handle;
    esp_err_t error = nvs_open("djlink_ui", NVS_READWRITE, &handle);
    if (error != ESP_OK) return error;
    error = nvs_set_blob(handle, "prefs_v3", bytes, sizeof(bytes));
    if (error == ESP_OK) error = nvs_commit(handle);
    nvs_close(handle);
    if (error == ESP_OK) { atomic_store(&saved, value); atomic_store(&saved_valid, true); }
    return error;
}

esp_err_t djlink_settings_take_msc(bool *requested)
{
    if (!requested) return ESP_ERR_INVALID_ARG;
    *requested = false;
    nvs_handle_t handle;
    esp_err_t error = nvs_open("djlink_ui", NVS_READWRITE, &handle);
    if (error != ESP_OK) return error;
    uint8_t mode = 0;
    error = nvs_get_u8(handle, "next_boot", &mode);
    if (error == ESP_OK) {
        error = nvs_erase_key(handle, "next_boot");
        if (error == ESP_OK) error = nvs_commit(handle);
        if (error == ESP_OK && mode == 1) *requested = true;
    } else if (error == ESP_ERR_NVS_NOT_FOUND) error = ESP_OK;
    nvs_close(handle);
    return error;
}
