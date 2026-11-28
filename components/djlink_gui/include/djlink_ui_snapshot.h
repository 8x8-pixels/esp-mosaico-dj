#pragma once

#include <stddef.h>
#include "djlink_ui_model.h"
#include "djlink_audio_grid.h"

typedef enum {
    DJLINK_UI_LINK_LOCAL = 0, DJLINK_UI_LINK_SEARCHING, DJLINK_UI_LINK_CONNECTING,
    DJLINK_UI_LINK_VERIFYING, DJLINK_UI_LINK_APPROVAL, DJLINK_UI_LINK_CONNECTED,
    DJLINK_UI_LINK_FAILED,
} djlink_ui_link_state_t;

typedef enum {
    DJLINK_UI_SYNC_OFF = 0, DJLINK_UI_SYNC_WAITING, DJLINK_UI_SYNC_ACQUIRING,
    DJLINK_UI_SYNC_SYNCED, DJLINK_UI_SYNC_MASTER, DJLINK_UI_SYNC_RANGE,
} djlink_ui_sync_state_t;

typedef struct {
    bool ready, paused, fault, scratching;
    uint32_t position_frames, duration_frames, requested_rate, active_rate;
    uint32_t requested_rate_ppm, active_rate_ppm;
    uint32_t native_bpm_x100;
    bool quantize_available;
    djlink_audio_grid_t beatgrid;
    bool preview_valid;
    uint32_t preview_count;
    unsigned char preview[DJLINK_UI_WAVE_CUE_WIDTH];
    uint32_t output_backend;
    uint32_t hotcue_mask,hotcue_ready_mask,hotcue_positions[8],underruns,errors;
} djlink_ui_audio_view_t;

typedef struct {
    djlink_ui_model_t model;
    djlink_ui_audio_view_t audio;
    uint32_t sequence, input_drops, epoch, mock_scene;
    bool busy;
    unsigned library_phase,library_done,library_total;
    uint32_t library_bytes;
    djlink_ui_link_state_t link_state;
    djlink_ui_sync_state_t sync_state;
    bool sync_requested;
    uint32_t display_rate_ppm;
    uint32_t link_attempt;
    uint8_t link_peer[6];
    bool hotcue_committed; // GO switched; continuation worker may still be busy.
    uint32_t repeat_epoch_floor, repeat_slot_plus_one;
    unsigned setting_backend, setting_volume, setting_brightness;
    bool settings_dirty;
    bool setting_quantize;
    unsigned setting_quantize_divisor;
    bool setting_snap;
    unsigned setting_snap_divisor;
    bool seek_preview;
    bool cue_sampling;
    uint32_t cue_position;
    uint32_t seek_frames;
    int last_error;
    char rows[4][128];
    uint32_t row_tracks[4];
    unsigned char row_kinds[4]; // 0 empty, 1 track, 2 folder, 3 playlist, 4 parent
    char playlist_title[64];
    uint32_t row_bpm_x100[4];
    char row_keys[4][8];
    char playing_title[128];
    char selected_title[128];
} djlink_ui_snapshot_t;

void djlink_ui_snapshot_init(djlink_ui_snapshot_t *snapshot, const djlink_ui_model_t *model, uint32_t sequence);
bool djlink_ui_snapshot_generation(const djlink_ui_snapshot_t *snapshot, uint32_t generation);
void djlink_ui_text_copy(char *destination, size_t capacity, const char *source);
void djlink_ui_track_details(char *destination, size_t capacity, unsigned bpm_x100, const char *key);
const char *djlink_ui_link_text(djlink_ui_link_state_t link, djlink_ui_sync_state_t sync);
