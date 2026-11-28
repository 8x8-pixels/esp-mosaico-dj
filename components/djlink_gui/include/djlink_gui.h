#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "djlink_gui_cost.h"

// Main-task-only boot UI; ownership ends when normal GUI starts.
esp_err_t djlink_gui_boot_progress(unsigned percent, const char *stage);
void djlink_gui_boot_close(void);

esp_err_t djlink_gui_start(void);
esp_err_t djlink_gui_start_msc(void);
void djlink_gui_leave_msc(void); // queued console request; ignored outside the USB screen
esp_err_t djlink_gui_show_mock(unsigned scene);
// Loader-only synchronous request. Render applies it after the last LCD DMA completes.
esp_err_t djlink_gui_set_brightness(unsigned percent);

// Existing main loop only; drain at most 32 GUI trace records, after start.
void djlink_gui_diagnostics_poll(void);

typedef struct {
    uint32_t published, received, receive_timeouts, receive_us;
    uint32_t updates, frames, pixels, bands, transfer_wait_us;
    uint32_t scene_us, refresh_us, timer_us, timer_calls;
    uint32_t build_us, raster_us, build_calls, raster_calls, draw_errors;
    djlink_gui_cost_counters_t cost;
} djlink_gui_counters_t;

// Cumulative modulo-32-bit counters. Each field is sampled independently.
bool djlink_gui_read_counters(djlink_gui_counters_t *out);
