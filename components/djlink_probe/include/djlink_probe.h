#pragma once

#include "esp_err.h"
#include "djlink_sync.h"

typedef struct {
    int out_gpio;
    int in_gpio;
    const char *board_name;
    bool master;
    bool disable_gpio; /* Keep beat scheduling, release physical probe pins. */
} djlink_probe_config_t;

esp_err_t djlink_probe_start(const djlink_probe_config_t *config);
uint64_t djlink_probe_grid_origin(void);
void djlink_probe_link(uint32_t session, uint32_t generation);
void djlink_probe_beat(const djlink_beat_frame_t *frame, uint32_t generation, uint64_t received_us);
bool djlink_probe_clock(uint32_t session, uint32_t generation, djlink_beat_frame_t *projection);
bool djlink_probe_stage_grid(const djlink_deck_snapshot_t *snapshot, const djlink_deck_context_t *context);
void djlink_probe_cancel_grid(uint32_t session, uint32_t generation, uint32_t revision);
void djlink_probe_master_grid(djlink_deck_snapshot_t *active, djlink_deck_snapshot_t *pending, bool *has_pending);
bool djlink_probe_grid_ready(const djlink_deck_snapshot_t *snapshot, uint32_t session, uint32_t generation, uint64_t now_us);
