#pragma once

#include "djlink_clock.h"
#include "djlink_deck.h"

#define DJLINK_BEAT_VERSION 4
#define DJLINK_BEAT_STATE 5
#define DJLINK_BEAT_INVALIDATE 6
#define DJLINK_BEAT_STATE_SIZE 80
#define DJLINK_BEAT_INVALIDATE_SIZE 24
#define DJLINK_BEAT_MIN_MTU 123
#define DJLINK_BEAT_PERIOD_US 500000ULL
#define DJLINK_BEAT_Q16 65536ULL
#define DJLINK_BEAT_GUARD_US 20000ULL
#define DJLINK_BEAT_HORIZON_US 2000000ULL

typedef struct {
    uint8_t kind;
    uint32_t session, sequence, epoch, bpm_milli, model_sequence, flags, reason;
    uint64_t beat_index, master_beat_us, slave_beat_us, period_q16, valid_until_us, projected_at_us;
} djlink_beat_frame_t;

typedef enum {
    DJLINK_SYNC_FREE_RUN, DJLINK_SYNC_ACQUIRING, DJLINK_SYNC_FOLLOWING,
    DJLINK_SYNC_LOCKED, DJLINK_SYNC_HOLDOVER,
} djlink_sync_state_t;

typedef enum {
    DJLINK_SYNC_ACCEPTED, DJLINK_SYNC_BAD_FRAME, DJLINK_SYNC_WRONG_SESSION,
    DJLINK_SYNC_OLD_SEQUENCE, DJLINK_SYNC_OLD_MODEL, DJLINK_SYNC_EXPIRED,
    DJLINK_SYNC_OLD_PROJECTION, DJLINK_SYNC_BAD_TARGET, DJLINK_SYNC_REVERSED_TIME,
} djlink_sync_result_t;

typedef struct {
    uint64_t target_us, predicted_us, period_q16;
    int64_t phase_us;
} djlink_sync_correction_t;

typedef struct {
    uint32_t session, sequence, model_sequence;
    djlink_sync_state_t state;
    djlink_beat_frame_t projection;
    bool seen_time, has_projection, has_rise, has_index, seen_follow;
    uint64_t now_us, last_valid_us, period_q16, last_rise_us, last_beat_index, follow_index;
    unsigned locked_count;
    bool grid_known, grid_pending;
    djlink_deck_snapshot_t grid, staged_grid;
    uint64_t staged_grid_until_us;
} djlink_sync_t;

bool djlink_beat_fields_valid(const djlink_beat_frame_t *frame);
bool djlink_beat_mtu_supported(uint16_t mtu);
bool djlink_beat_encode(uint8_t *bytes, size_t capacity, const djlink_beat_frame_t *frame);
bool djlink_beat_decode(const uint8_t *bytes, size_t length, djlink_beat_frame_t *frame);
bool djlink_beat_grid(uint64_t origin_us, uint64_t beat_index, uint64_t *target_us);
bool djlink_beat_next(uint64_t origin_us, uint64_t now_us, uint64_t *beat_index, uint64_t *target_us);
bool djlink_beat_project(const djlink_clock_t *clock, uint64_t origin_us, uint64_t now_us,
                         uint32_t sequence, uint32_t model_sequence, djlink_beat_frame_t *frame);
bool djlink_beat_project_grid(const djlink_clock_t *clock, const djlink_deck_snapshot_t *grid, uint64_t now_us,
                              uint32_t sequence, uint32_t model_sequence, djlink_beat_frame_t *frame);
bool djlink_sync_stage_grid(djlink_sync_t *sync, const djlink_deck_snapshot_t *previous,
                            const djlink_deck_snapshot_t *next, uint32_t session, uint64_t now_us,
                            uint64_t valid_until_us, uint64_t armed_local_us);
bool djlink_sync_commit_grid(djlink_sync_t *sync, uint32_t session, uint64_t beat_index, uint64_t actual_rise_us);
bool djlink_beat_advance(uint64_t rise_us, uint64_t period_q16, uint16_t fraction,
                         uint64_t *next_us, uint16_t *next_fraction);
void djlink_sync_reset(djlink_sync_t *sync, uint32_t session);
void djlink_sync_bind_session(djlink_sync_t *sync, uint32_t session);
djlink_sync_state_t djlink_sync_tick(djlink_sync_t *sync, uint64_t now_us);
void djlink_sync_disconnect(djlink_sync_t *sync, uint64_t now_us);
djlink_sync_result_t djlink_sync_receive(djlink_sync_t *sync, const djlink_beat_frame_t *frame, uint64_t now_us);
bool djlink_sync_target(const djlink_sync_t *sync, uint64_t beat_index, uint64_t *target_us);
bool djlink_sync_correction(const djlink_sync_t *sync, uint64_t beat_index, uint64_t predicted_us,
                            uint64_t now_us, djlink_sync_correction_t *correction);
bool djlink_sync_acquire(const djlink_sync_t *sync, uint64_t now_us, uint64_t *beat_index, uint64_t *target_us);
bool djlink_sync_follow(djlink_sync_t *sync, uint64_t beat_index, uint64_t predicted_us,
                        uint64_t now_us, uint64_t *period_q16);
bool djlink_sync_commit(djlink_sync_t *sync, uint64_t beat_index, uint64_t actual_rise_us, uint64_t applied_period_q16);
