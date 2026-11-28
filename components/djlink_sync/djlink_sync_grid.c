#include <limits.h>
#include <math.h>
#include "djlink_sync.h"

bool djlink_beat_project_grid(const djlink_clock_t *clock, const djlink_deck_snapshot_t *grid, uint64_t now_us,
                              uint32_t sequence, uint32_t model_sequence, djlink_beat_frame_t *frame)
{
    if (clock == NULL || grid == NULL || frame == NULL || grid->epoch == 0 || now_us > INT64_MAX) { return false; }
    djlink_clock_estimate_t estimate = djlink_clock_snapshot(clock, now_us);
    if (estimate.quality != DJLINK_CLOCK_VALID || !estimate.fit_available || !isfinite(estimate.a) ||
        fabs(estimate.a - 1) > 0.000500000001) { return false; }
    uint64_t oldest = clock->last_t4 < estimate.newest_master_rx_us ? clock->last_t4 : estimate.newest_master_rx_us;
    if (oldest > INT64_MAX - DJLINK_CLOCK_STALE_US || estimate.newest_slave_us > INT64_MAX - DJLINK_CLOCK_STALE_US) { return false; }
    uint64_t master_until = oldest + DJLINK_CLOCK_STALE_US;
    if (now_us >= master_until) { return false; }
    djlink_beat_frame_t projected = {.kind = DJLINK_BEAT_STATE, .session = estimate.session,
        .sequence = sequence, .epoch = grid->epoch, .bpm_milli = grid->bpm_milli, .model_sequence = model_sequence};
    if (!djlink_deck_projection_target(grid, now_us, master_until, &projected.beat_index, &projected.master_beat_us) ||
        !djlink_clock_to_slave(clock, now_us, now_us, &projected.projected_at_us) ||
        !djlink_clock_to_slave(clock, projected.master_beat_us, now_us, &projected.slave_beat_us)) { return false; }
    double remaining = (double)(master_until - now_us) / estimate.a;
    if (!isfinite(remaining) || remaining <= 0 || remaining > 4000000) { return false; }
    uint64_t delta = (uint64_t)floor(remaining);
    if (projected.projected_at_us > (uint64_t)INT64_MAX - delta) { return false; }
    uint64_t until = projected.projected_at_us + delta;
    uint64_t cap = estimate.newest_slave_us + DJLINK_CLOCK_STALE_US;
    projected.valid_until_us = until < cap ? until : cap;
    projected.period_q16 = (uint64_t)llround(60000000000.0 * DJLINK_BEAT_Q16 / grid->bpm_milli / estimate.a);
    if (!djlink_beat_fields_valid(&projected)) { return false; }
    *frame = projected;
    return true;
}

static bool same_grid(const djlink_deck_snapshot_t *left, const djlink_deck_snapshot_t *right)
{
    return left->epoch == right->epoch && left->bpm_milli == right->bpm_milli &&
        left->grid_index == right->grid_index && left->grid_master_us == right->grid_master_us;
}

bool djlink_sync_stage_grid(djlink_sync_t *sync, const djlink_deck_snapshot_t *previous,
                            const djlink_deck_snapshot_t *next, uint32_t session, uint64_t now_us,
                            uint64_t valid_until_us, uint64_t armed_local_us)
{
    if (sync == NULL || previous == NULL || next == NULL || session == 0 || session != sync->session ||
        now_us > INT64_MAX || (sync->seen_time && now_us < sync->now_us) || valid_until_us > INT64_MAX ||
        previous->revision == 0 || next->bpm_milli == previous->bpm_milli ||
        previous->epoch != sync->grid.epoch || previous->bpm_milli != sync->grid.bpm_milli ||
        (sync->grid_known && !same_grid(previous, &sync->grid))) { return false; }
    if (sync->grid_pending && now_us >= sync->staged_grid_until_us) { sync->grid_pending = false; return false; }
    uint64_t boundary;
    if (next->kind != DJLINK_DECK_SCHEDULED || next->effective_master_us != next->grid_master_us ||
        !djlink_deck_transition_at(previous, next, next->grid_index, &boundary) ||
        boundary != next->effective_master_us || next->effective_slave_us <= now_us ||
        next->effective_slave_us - now_us < DJLINK_DECK_STAGE_US ||
        armed_local_us >= next->effective_slave_us || next->effective_slave_us >= valid_until_us ||
        (sync->has_index && next->grid_index <= sync->last_beat_index)) { return false; }
    if (sync->has_projection && sync->projection.valid_until_us < valid_until_us) { valid_until_us = sync->projection.valid_until_us; }
    if (next->effective_slave_us >= valid_until_us) { return false; }
    if (sync->grid_pending) {
        if (!same_grid(next, &sync->staged_grid) || next->revision != sync->staged_grid.revision ||
            next->effective_slave_us != sync->staged_grid.effective_slave_us) { return false; }
        if (valid_until_us < sync->staged_grid_until_us) { sync->staged_grid_until_us = valid_until_us; }
        return true;
    }
    sync->grid = *previous; sync->grid_known = true;
    sync->staged_grid = *next; sync->staged_grid_until_us = valid_until_us; sync->grid_pending = true;
    return true;
}

bool djlink_sync_commit_grid(djlink_sync_t *sync, uint32_t session, uint64_t beat_index, uint64_t actual_rise_us)
{
    if (sync == NULL || !sync->grid_pending || session == 0 || session != sync->session ||
        beat_index != sync->staged_grid.grid_index || actual_rise_us > INT64_MAX ||
        (sync->seen_time && actual_rise_us < sync->now_us) ||
        actual_rise_us < sync->staged_grid.effective_slave_us) { return false; }
    if (actual_rise_us >= sync->staged_grid_until_us ||
        actual_rise_us - sync->staged_grid.effective_slave_us > DJLINK_DECK_APPLY_LATE_US ||
        (sync->has_rise && (actual_rise_us < sync->last_rise_us || actual_rise_us - sync->last_rise_us < 250100)) ||
        (sync->has_index && beat_index <= sync->last_beat_index)) {
        sync->grid_pending = false;
        return false;
    }
    sync->grid = sync->staged_grid; sync->grid_pending = false; sync->has_projection = false;
    sync->seen_follow = false; sync->locked_count = 0; sync->state = DJLINK_SYNC_ACQUIRING;
    return true;
}
