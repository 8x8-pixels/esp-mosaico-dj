#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct { unsigned backend, volume, brightness; bool dirty, quantize; unsigned quantize_divisor;
    bool snap; unsigned snap_divisor; } djlink_settings_t;
esp_err_t djlink_settings_init(void);
djlink_settings_t djlink_settings_get(void);
bool djlink_settings_set(unsigned backend, unsigned volume, unsigned brightness);
bool djlink_settings_set_quantize(bool enabled, unsigned divisor);
bool djlink_settings_set_snap(bool enabled, unsigned divisor);
esp_err_t djlink_settings_save(void);
// Consume the old one-shot boot key for compatibility; the current UI never writes it.
esp_err_t djlink_settings_take_msc(bool *requested);
