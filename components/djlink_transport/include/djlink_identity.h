#pragma once
#include <stdint.h>
#include "esp_err.h"
// Factory MAC-48, not the chip-dependent 6/8-byte default eFuse representation.
esp_err_t djlink_identity_read(uint8_t identity[6]);
