#include <limits.h>
#include <math.h>
#include <string.h>
#include "djlink_sync.h"
#include "djlink_time.h"

static bool add_time(uint64_t origin, uint64_t delta, uint64_t *result)
{
    if (origin > INT64_MAX || delta > (uint64_t)INT64_MAX - origin) { return false; }
    *result = origin + delta;
    return true;
}

static bool valid_period(uint32_t bpm, uint64_t period)
{
    uint64_t minimum, maximum;
    return djlink_deck_period(bpm, 500000, 0, &minimum) && djlink_deck_period(bpm, -500000, 0, &maximum) &&
        period >= minimum && period <= maximum;
}

bool djlink_beat_fields_valid(const djlink_beat_frame_t *frame)
{
    if (frame == NULL || frame->session == 0 || frame->sequence == 0 || frame->epoch == 0) { return false; }
    if (frame->kind == DJLINK_BEAT_INVALIDATE) { return frame->reason == 1 || frame->reason == 2; }
    return frame->kind == DJLINK_BEAT_STATE && frame->model_sequence != 0 &&
        frame->flags == 0 && frame->beat_index != UINT64_MAX && frame->master_beat_us <= INT64_MAX &&
        frame->slave_beat_us <= INT64_MAX && frame->valid_until_us <= INT64_MAX && frame->projected_at_us <= INT64_MAX &&
        frame->projected_at_us < frame->slave_beat_us && frame->slave_beat_us < frame->valid_until_us &&
        valid_period(frame->bpm_milli, frame->period_q16);
}

bool djlink_beat_mtu_supported(uint16_t mtu)
{
    return mtu >= DJLINK_BEAT_MIN_MTU;
}

bool djlink_beat_encode(uint8_t *bytes, size_t capacity, const djlink_beat_frame_t *frame)
{
    if (bytes == NULL || !djlink_beat_fields_valid(frame)) { return false; }
    size_t length = frame->kind == DJLINK_BEAT_STATE ? DJLINK_BEAT_STATE_SIZE : DJLINK_BEAT_INVALIDATE_SIZE;
    if (capacity < length) { return false; }
    bytes[0] = 'D'; bytes[1] = 'J'; bytes[2] = DJLINK_BEAT_VERSION; bytes[3] = frame->kind;
    djlink_put_u32(bytes + 4, 1); djlink_put_u32(bytes + 8, frame->session);
    djlink_put_u32(bytes + 12, frame->sequence); djlink_put_u32(bytes + 16, frame->epoch);
    if (frame->kind == DJLINK_BEAT_INVALIDATE) {
        djlink_put_u32(bytes + 20, frame->reason);
    } else {
        djlink_put_u32(bytes + 20, frame->bpm_milli);
        djlink_put_u64(bytes + 24, frame->beat_index); djlink_put_u64(bytes + 32, frame->master_beat_us);
        djlink_put_u64(bytes + 40, frame->slave_beat_us); djlink_put_u64(bytes + 48, frame->period_q16);
        djlink_put_u64(bytes + 56, frame->valid_until_us); djlink_put_u64(bytes + 64, frame->projected_at_us);
        djlink_put_u32(bytes + 72, frame->model_sequence); djlink_put_u32(bytes + 76, frame->flags);
    }
    return true;
}

bool djlink_beat_decode(const uint8_t *bytes, size_t length, djlink_beat_frame_t *frame)
{
    if (bytes == NULL || frame == NULL || length < 16 || bytes[0] != 'D' || bytes[1] != 'J' ||
        bytes[2] != DJLINK_BEAT_VERSION || djlink_get_u32(bytes + 4) != 1) { return false; }
    if (!((bytes[3] == DJLINK_BEAT_STATE && length == DJLINK_BEAT_STATE_SIZE) ||
          (bytes[3] == DJLINK_BEAT_INVALIDATE && length == DJLINK_BEAT_INVALIDATE_SIZE))) { return false; }
    djlink_beat_frame_t decoded = {
        .kind = bytes[3], .session = djlink_get_u32(bytes + 8), .sequence = djlink_get_u32(bytes + 12),
        .epoch = djlink_get_u32(bytes + 16),
    };
    if (decoded.kind == DJLINK_BEAT_INVALIDATE) { decoded.reason = djlink_get_u32(bytes + 20); }
    else {
        decoded.bpm_milli = djlink_get_u32(bytes + 20); decoded.beat_index = djlink_get_u64(bytes + 24);
        decoded.master_beat_us = djlink_get_u64(bytes + 32); decoded.slave_beat_us = djlink_get_u64(bytes + 40);
        decoded.period_q16 = djlink_get_u64(bytes + 48); decoded.valid_until_us = djlink_get_u64(bytes + 56);
        decoded.projected_at_us = djlink_get_u64(bytes + 64); decoded.model_sequence = djlink_get_u32(bytes + 72);
        decoded.flags = djlink_get_u32(bytes + 76);
    }
    if (!djlink_beat_fields_valid(&decoded)) { return false; }
    *frame = decoded;
    return true;
}

bool djlink_beat_grid(uint64_t origin_us, uint64_t beat_index, uint64_t *target_us)
{
    if (target_us == NULL || origin_us > INT64_MAX || beat_index == UINT64_MAX ||
        beat_index > ((uint64_t)INT64_MAX - origin_us) / DJLINK_BEAT_PERIOD_US) { return false; }
    *target_us = origin_us + beat_index * DJLINK_BEAT_PERIOD_US;
    return true;
}

bool djlink_beat_next(uint64_t origin_us, uint64_t now_us, uint64_t *beat_index, uint64_t *target_us)
{
    uint64_t earliest;
    if (beat_index == NULL || target_us == NULL || !add_time(now_us, 100000, &earliest)) { return false; }
    uint64_t index = 0;
    if (earliest > origin_us) {
        uint64_t elapsed = earliest - origin_us;
        index = elapsed / DJLINK_BEAT_PERIOD_US + (elapsed % DJLINK_BEAT_PERIOD_US != 0);
    }
    uint64_t target;
    if (!djlink_beat_grid(origin_us, index, &target) || target - now_us > 1000000) { return false; }
    *beat_index = index; *target_us = target;
    return true;
}

bool djlink_beat_project(const djlink_clock_t *clock, uint64_t origin_us, uint64_t now_us,
                         uint32_t sequence, uint32_t model_sequence, djlink_beat_frame_t *frame)
{
    if (frame == NULL) { return false; }
    djlink_clock_estimate_t estimate = djlink_clock_snapshot(clock, now_us);
    if (estimate.quality != DJLINK_CLOCK_VALID || !estimate.fit_available || !isfinite(estimate.a) ||
        fabs(estimate.a - 1) > 0.000500000001) { return false; }
    djlink_beat_frame_t projected = {
        .kind = DJLINK_BEAT_STATE, .session = estimate.session, .sequence = sequence, .epoch = 1,
        .bpm_milli = 120000, .model_sequence = model_sequence,
    };
    uint64_t expiry_master, expiry_slave;
    uint64_t oldest_update = clock->last_t4 < estimate.newest_master_rx_us ? clock->last_t4 : estimate.newest_master_rx_us;
    if (!add_time(oldest_update, DJLINK_CLOCK_STALE_US, &expiry_master) ||
        !add_time(estimate.newest_slave_us, DJLINK_CLOCK_STALE_US, &expiry_slave) ||
        !djlink_beat_next(origin_us, now_us, &projected.beat_index, &projected.master_beat_us) ||
        !djlink_clock_to_slave(clock, now_us, now_us, &projected.projected_at_us) ||
        !djlink_clock_to_slave(clock, projected.master_beat_us, now_us, &projected.slave_beat_us)) { return false; }
    double remaining = (double)(expiry_master - now_us) / estimate.a;
    if (!isfinite(remaining) || remaining < 0 || remaining > 4000000) { return false; }
    uint64_t model_deadline;
    if (!add_time(projected.projected_at_us, (uint64_t)floor(remaining), &model_deadline)) { return false; }
    projected.valid_until_us = model_deadline < expiry_slave ? model_deadline : expiry_slave;
    projected.period_q16 = (uint64_t)llround((double)(DJLINK_BEAT_PERIOD_US * DJLINK_BEAT_Q16) / estimate.a);
    if (!djlink_beat_fields_valid(&projected)) { return false; }
    *frame = projected;
    return true;
}

bool djlink_beat_advance(uint64_t rise_us, uint64_t period_q16, uint16_t fraction,
                         uint64_t *next_us, uint16_t *next_fraction)
{
    if (next_us == NULL || next_fraction == NULL || period_q16 == 0 || period_q16 > UINT64_MAX - fraction) { return false; }
    uint64_t accumulated = period_q16 + fraction;
    uint64_t target;
    if (!add_time(rise_us, accumulated / DJLINK_BEAT_Q16, &target) || target <= rise_us) { return false; }
    *next_us = target; *next_fraction = (uint16_t)(accumulated % DJLINK_BEAT_Q16);
    return true;
}

void djlink_sync_reset(djlink_sync_t *sync, uint32_t session)
{
    *sync = (djlink_sync_t){.session = session, .period_q16 = DJLINK_BEAT_PERIOD_US * DJLINK_BEAT_Q16,
        .grid = {.epoch = 1, .bpm_milli = 120000}};
}

void djlink_sync_bind_session(djlink_sync_t *sync, uint32_t session)
{
    sync->session = session; sync->sequence = sync->model_sequence = 0;
    sync->has_projection = false; sync->seen_follow = false; sync->has_index = false;
    sync->locked_count = 0;
    sync->grid_pending = false; sync->grid_known = false;
    sync->grid = (djlink_deck_snapshot_t){.epoch = 1, .bpm_milli = 120000};
    if (sync->state != DJLINK_SYNC_FREE_RUN) { sync->state = DJLINK_SYNC_HOLDOVER; }
}

djlink_sync_state_t djlink_sync_tick(djlink_sync_t *sync, uint64_t now_us)
{
    if (now_us > INT64_MAX || (sync->seen_time && now_us < sync->now_us)) {
        sync->has_projection = false;
        sync->grid_pending = false;
        sync->locked_count = 0;
        if (sync->state != DJLINK_SYNC_FREE_RUN) { sync->state = DJLINK_SYNC_HOLDOVER; }
        return sync->state;
    }
    sync->seen_time = true; sync->now_us = now_us;
    if (sync->grid_pending && now_us >= sync->staged_grid_until_us) { sync->grid_pending = false; }
    if (sync->has_projection && now_us >= sync->projection.valid_until_us) {
        sync->has_projection = false; sync->locked_count = 0; sync->state = DJLINK_SYNC_HOLDOVER;
    }
    if (sync->state == DJLINK_SYNC_HOLDOVER && now_us >= sync->last_valid_us &&
        now_us - sync->last_valid_us >= 10000000) { sync->state = DJLINK_SYNC_FREE_RUN; }
    return sync->state;
}

void djlink_sync_disconnect(djlink_sync_t *sync, uint64_t now_us)
{
    djlink_sync_tick(sync, now_us);
    djlink_sync_bind_session(sync, 0);
}

djlink_sync_result_t djlink_sync_receive(djlink_sync_t *sync, const djlink_beat_frame_t *frame, uint64_t now_us)
{
    bool reversed = now_us > INT64_MAX || (sync->seen_time && now_us < sync->now_us);
    djlink_sync_tick(sync, now_us);
    if (reversed) { return DJLINK_SYNC_REVERSED_TIME; }
    if (!djlink_beat_fields_valid(frame)) { return DJLINK_SYNC_BAD_FRAME; }
    if (frame->session != sync->session || sync->session == 0) { return DJLINK_SYNC_WRONG_SESSION; }
    if (frame->sequence <= sync->sequence) { return DJLINK_SYNC_OLD_SEQUENCE; }
    if (frame->epoch != sync->grid.epoch ||
        (frame->kind == DJLINK_BEAT_STATE && frame->bpm_milli != sync->grid.bpm_milli)) { return DJLINK_SYNC_BAD_TARGET; }
    if (frame->kind == DJLINK_BEAT_INVALIDATE) {
        sync->sequence = frame->sequence; sync->has_projection = false; sync->locked_count = 0;
        sync->grid_pending = false;
        if (sync->state != DJLINK_SYNC_FREE_RUN) { sync->state = DJLINK_SYNC_HOLDOVER; }
        return DJLINK_SYNC_ACCEPTED;
    }
    if (frame->model_sequence <= sync->model_sequence) { return DJLINK_SYNC_OLD_MODEL; }
    if (now_us >= frame->valid_until_us) { return DJLINK_SYNC_EXPIRED; }
    if (now_us < frame->projected_at_us || now_us - frame->projected_at_us >= 1000000) { return DJLINK_SYNC_OLD_PROJECTION; }
    if (frame->slave_beat_us < now_us || frame->slave_beat_us - now_us < DJLINK_BEAT_GUARD_US ||
        frame->slave_beat_us - now_us > DJLINK_BEAT_HORIZON_US) { return DJLINK_SYNC_BAD_TARGET; }
    if (sync->grid_known) {
        uint64_t expected;
        if ((sync->model_sequence != 0 && sync->projection.epoch == frame->epoch &&
             frame->beat_index < sync->projection.beat_index) ||
            !djlink_deck_grid_at(&sync->grid, frame->beat_index, &expected) ||
            expected != frame->master_beat_us) { return DJLINK_SYNC_BAD_TARGET; }
    } else if (sync->model_sequence != 0) {
        uint64_t expected;
        if (frame->beat_index < sync->projection.beat_index ||
            !djlink_beat_grid(sync->projection.master_beat_us, frame->beat_index - sync->projection.beat_index, &expected) ||
            expected != frame->master_beat_us) { return DJLINK_SYNC_BAD_TARGET; }
    }
    bool initial = sync->model_sequence == 0;
    sync->projection = *frame; sync->sequence = frame->sequence; sync->model_sequence = frame->model_sequence;
    sync->has_projection = true; sync->last_valid_us = now_us;
    if (initial) { sync->state = DJLINK_SYNC_ACQUIRING; }
    else if (sync->state == DJLINK_SYNC_FREE_RUN) { sync->state = DJLINK_SYNC_FOLLOWING; }
    else if (sync->state == DJLINK_SYNC_HOLDOVER) { sync->state = DJLINK_SYNC_FOLLOWING; }
    return DJLINK_SYNC_ACCEPTED;
}

bool djlink_sync_target(const djlink_sync_t *sync, uint64_t beat_index, uint64_t *target_us)
{
    if (target_us == NULL || !sync->has_projection || sync->now_us >= sync->projection.valid_until_us ||
        beat_index < sync->projection.beat_index || beat_index == UINT64_MAX) { return false; }
    uint64_t steps = beat_index - sync->projection.beat_index;
    if (steps > UINT32_MAX) { return false; }
    uint64_t whole = sync->projection.period_q16 / DJLINK_BEAT_Q16;
    uint64_t fraction = sync->projection.period_q16 % DJLINK_BEAT_Q16;
    uint64_t target;
    if (!add_time(sync->projection.slave_beat_us, steps * whole + steps * fraction / DJLINK_BEAT_Q16, &target) ||
        target >= sync->projection.valid_until_us) { return false; }
    *target_us = target;
    return true;
}

bool djlink_sync_correction(const djlink_sync_t *sync, uint64_t beat_index, uint64_t predicted_us,
                            uint64_t now_us, djlink_sync_correction_t *result)
{
    uint64_t target;
    if (result == NULL || now_us > INT64_MAX || now_us < sync->now_us || predicted_us > INT64_MAX || predicted_us < now_us ||
        !sync->has_projection || now_us >= sync->projection.valid_until_us ||
        predicted_us - now_us < DJLINK_BEAT_GUARD_US ||
        (sync->has_index && beat_index <= sync->last_beat_index) ||
        !djlink_sync_target(sync, beat_index, &target) || target < now_us ||
        target - now_us < DJLINK_BEAT_GUARD_US) { return false; }
    int64_t phase = (int64_t)target - (int64_t)predicted_us;
    int64_t correction = phase / 8;
    if (correction > 1000) { correction = 1000; }
    if (correction < -1000) { correction = -1000; }
    if ((correction > 0 && predicted_us > (uint64_t)(INT64_MAX - correction)) ||
        (correction < 0 && predicted_us < (uint64_t)-correction)) { return false; }
    uint64_t corrected_us = (uint64_t)((int64_t)predicted_us + correction);
    if (corrected_us >= sync->projection.valid_until_us) { return false; }
    uint64_t proposed_period = (uint64_t)((int64_t)sync->projection.period_q16 + correction * (int64_t)DJLINK_BEAT_Q16);
    *result = (djlink_sync_correction_t){.target_us = target, .predicted_us = predicted_us,
        .period_q16 = proposed_period, .phase_us = phase};
    return true;
}

bool djlink_sync_follow(djlink_sync_t *sync, uint64_t beat_index, uint64_t predicted_us,
                        uint64_t now_us, uint64_t *period_q16)
{
    djlink_sync_tick(sync, now_us);
    djlink_sync_correction_t correction;
    if (period_q16 == NULL || (sync->seen_follow && beat_index <= sync->follow_index) ||
        !djlink_sync_correction(sync, beat_index, predicted_us, now_us, &correction)) { return false; }
    if (sync->seen_follow && beat_index - sync->follow_index != 1) { sync->locked_count = 0; }
    int64_t phase = correction.phase_us;
    if (phase >= -5000 && phase <= 5000) { if (sync->locked_count < 3) { ++sync->locked_count; } }
    else { sync->locked_count = 0; }
    sync->state = sync->locked_count >= 3 ? DJLINK_SYNC_LOCKED : DJLINK_SYNC_FOLLOWING;
    sync->follow_index = beat_index; sync->seen_follow = true;
    *period_q16 = correction.period_q16;
    return true;
}

bool djlink_sync_acquire(const djlink_sync_t *sync, uint64_t now_us, uint64_t *beat_index, uint64_t *target_us)
{
    uint64_t earliest;
    if (beat_index == NULL || target_us == NULL || !sync->has_projection || now_us < sync->now_us ||
        now_us >= sync->projection.valid_until_us || !add_time(now_us, DJLINK_BEAT_GUARD_US, &earliest)) { return false; }
    if (sync->has_rise) {
        uint64_t spacing;
        if (!add_time(sync->last_rise_us, 250000, &spacing)) { return false; }
        if (spacing > earliest) { earliest = spacing; }
    }
    uint64_t index = sync->projection.beat_index;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        uint64_t target;
        if (!djlink_sync_target(sync, index, &target)) { return false; }
        if (target >= earliest && (!sync->has_index || index > sync->last_beat_index)) {
            if (target - now_us > DJLINK_BEAT_HORIZON_US) { return false; }
            *beat_index = index; *target_us = target;
            return true;
        }
        if (index == UINT64_MAX - 1) { return false; }
        ++index;
    }
    return false;
}

bool djlink_sync_commit(djlink_sync_t *sync, uint64_t beat_index, uint64_t actual_rise_us, uint64_t applied_period_q16)
{
    if (beat_index == UINT64_MAX || actual_rise_us > INT64_MAX ||
        applied_period_q16 < 250100 * DJLINK_BEAT_Q16 || applied_period_q16 > 1502000 * DJLINK_BEAT_Q16 ||
        (sync->has_index && beat_index <= sync->last_beat_index) || (sync->has_rise &&
        (actual_rise_us < sync->last_rise_us || actual_rise_us - sync->last_rise_us < 250000))) { return false; }
    sync->last_rise_us = actual_rise_us; sync->last_beat_index = beat_index; sync->has_rise = sync->has_index = true;
    sync->period_q16 = applied_period_q16;
    return true;
}
