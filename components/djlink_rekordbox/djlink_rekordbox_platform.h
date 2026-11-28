#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static inline void media_io_gate_begin(void) {}
static inline void media_io_gate_end(void) { vTaskDelay(1); }
static inline bool media_io_gate_is_available(void) { return true; }
static inline bool library_validation_gate_checkpoint(void) { return true; }
static inline void djlink_rekordbox_cooperate(void) { vTaskDelay(1); }

static inline void *djlink_rekordbox_alloc(size_t bytes)
{
    return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static inline void *djlink_rekordbox_calloc(size_t count, size_t bytes)
{
    return heap_caps_calloc(count, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
