#pragma once
#include "djlink_saved_pair.h"
#include "esp_err.h"

/* NVS is initialized by boot. Call load before host start, save only from a worker. */
esp_err_t djlink_pair_store_load(const uint8_t local[6], djlink_saved_pair_t *pair);
esp_err_t djlink_pair_store_save(const djlink_saved_pair_t *pair);
