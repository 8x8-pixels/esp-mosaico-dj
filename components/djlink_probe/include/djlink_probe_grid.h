#pragma once

#include "djlink_deck.h"

typedef struct {
    uint32_t session, generation, revision, epoch, bpm_milli;
    uint64_t beat_index, target_us, effective_us, period_q16, until_us;
    bool rebase;
} djlink_probe_grid_plan_t;

typedef struct {
    bool valid, armed;
    uint64_t previous_rise_us;
    djlink_probe_grid_plan_t plan;
} djlink_probe_grid_slot_t;

typedef enum {
    DJLINK_GRID_WAIT, DJLINK_GRID_ARMED, DJLINK_GRID_REJECTED,
} djlink_probe_grid_result_t;

bool djlink_probe_grid_prepare(djlink_probe_grid_slot_t *slot, const djlink_probe_grid_plan_t *plan,
                               uint64_t now_us, uint64_t armed_us);
bool djlink_probe_grid_plan_valid(const djlink_probe_grid_plan_t *plan);
bool djlink_probe_grid_reserve_validated(djlink_probe_grid_slot_t *slot, const djlink_probe_grid_plan_t *plan,
                                         uint64_t now_us, uint64_t armed_us);
void djlink_probe_grid_invalidate(djlink_probe_grid_slot_t *slot, uint32_t session, uint32_t generation);
djlink_probe_grid_result_t djlink_probe_grid_arm(djlink_probe_grid_slot_t *slot, uint32_t session,
                                                uint32_t generation, uint64_t next_index, uint64_t next_us,
                                                uint64_t now_us, uint64_t last_rise_us);
bool djlink_probe_grid_commit(djlink_probe_grid_slot_t *slot, uint32_t session, uint32_t generation,
                              uint64_t scheduled_us, uint64_t actual_us, djlink_probe_grid_plan_t *applied);
