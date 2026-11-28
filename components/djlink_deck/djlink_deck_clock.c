#include <limits.h>
#include <math.h>
#include "djlink_deck_clock.h"

bool djlink_deck_master_context(const djlink_clock_t *clock, uint32_t session, uint32_t generation,
                                uint64_t planned_us, uint64_t now_us, uint64_t target_us,
                                djlink_deck_context_t *context)
{
    if (context == NULL) { return false; }
    *context = (djlink_deck_context_t){.session = session, .generation = generation, .connected = session != 0 && generation != 0,
        .master_now_us = planned_us, .mapped_master_us = target_us};
    if (clock == NULL || session == 0 || generation == 0 || clock->session != session || now_us < planned_us ||
        now_us - planned_us >= 500000 || target_us <= now_us || target_us > INT64_MAX) { return false; }
    djlink_clock_estimate_t estimate = djlink_clock_snapshot(clock, now_us);
    uint64_t oldest = clock->last_t4 < estimate.newest_master_rx_us ? clock->last_t4 : estimate.newest_master_rx_us;
    if (estimate.quality != DJLINK_CLOCK_VALID || !estimate.fit_available || !isfinite(estimate.a) || estimate.a <= 0 ||
        oldest > INT64_MAX - DJLINK_CLOCK_STALE_US || estimate.newest_slave_us > INT64_MAX - DJLINK_CLOCK_STALE_US) { return false; }
    uint64_t until = oldest + DJLINK_CLOCK_STALE_US;
    if (target_us >= until || until - target_us <= 100000 ||
        !djlink_clock_to_slave(clock, target_us, now_us, &context->mapped_slave_us) ||
        !djlink_clock_to_slave(clock, now_us, now_us, &context->slave_now_us)) { return false; }
    double remaining = (double)(until - now_us) / estimate.a;
    if (!isfinite(remaining) || remaining <= 0 || remaining > 4000000) { return false; }
    uint64_t delta = (uint64_t)floor(remaining);
    if (context->slave_now_us > (uint64_t)INT64_MAX - delta) { return false; }
    uint64_t deadline = context->slave_now_us + delta;
    uint64_t slave_cap = estimate.newest_slave_us + DJLINK_CLOCK_STALE_US;
    if (deadline > slave_cap) { deadline = slave_cap; }
    context->master_valid_until_us = until;
    context->slave_valid_until_us = deadline;
    context->clock_valid = deadline > context->mapped_slave_us && deadline - context->mapped_slave_us > 100000;
    return context->clock_valid;
}

static bool slave_to_master(const djlink_deck_beat_t *projection, uint64_t slave_us, uint64_t *master_us)
{
    if (slave_us > INT64_MAX || projection->master_us > INT64_MAX || projection->slave_us > INT64_MAX ||
        projection->period_q16 == 0) { return false; }
    bool forward = slave_us >= projection->slave_us;
    uint64_t delta = forward ? slave_us - projection->slave_us : projection->slave_us - slave_us;
    if (delta > 4000000) { return false; }
    uint64_t nominal;
    if (!djlink_deck_period(projection->bpm_milli, 0, 0, &nominal)) { return false; }
    uint64_t converted = (delta * nominal + projection->period_q16 / 2) / projection->period_q16;
    if (forward) {
        if (projection->master_us > (uint64_t)INT64_MAX - converted) { return false; }
        *master_us = projection->master_us + converted;
    } else {
        if (projection->master_us < converted) { return false; }
        *master_us = projection->master_us - converted;
    }
    return true;
}

bool djlink_deck_slave_context(const djlink_deck_beat_t *projection, const djlink_deck_snapshot_t *snapshot,
                               uint32_t session, uint32_t generation, uint64_t now_us,
                               djlink_deck_context_t *context)
{
    if (context == NULL || snapshot == NULL) { return false; }
    *context = (djlink_deck_context_t){.session = session, .generation = generation, .connected = session != 0 && generation != 0,
        .slave_now_us = now_us, .mapped_master_us = snapshot->effective_master_us, .mapped_slave_us = snapshot->effective_slave_us};
    uint64_t minimum, maximum, mapped;
    if (projection == NULL || session == 0 || generation == 0 || projection->model_sequence == 0 ||
        projection->projected_at_us > now_us || now_us >= projection->valid_until_us || projection->valid_until_us > INT64_MAX ||
        snapshot->effective_slave_us >= projection->valid_until_us ||
        !djlink_deck_period(projection->bpm_milli, 500000, 0, &minimum) ||
        !djlink_deck_period(projection->bpm_milli, -500000, 0, &maximum) ||
        projection->period_q16 < minimum || projection->period_q16 > maximum ||
        !slave_to_master(projection, now_us, &context->master_now_us) ||
        !slave_to_master(projection, projection->valid_until_us, &context->master_valid_until_us) ||
        !slave_to_master(projection, snapshot->effective_slave_us, &mapped)) { return false; }
    uint64_t difference = mapped > snapshot->effective_master_us ? mapped - snapshot->effective_master_us : snapshot->effective_master_us - mapped;
    if (difference > 5000) { return false; }
    context->slave_valid_until_us = projection->valid_until_us; context->clock_valid = true;
    return true;
}
