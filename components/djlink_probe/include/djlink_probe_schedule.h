#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <limits.h>

#define DJLINK_PROBE_PERIOD_US 500000ULL
#define DJLINK_PROBE_WIDTH_US 3000ULL
#define DJLINK_PROBE_ALARM_GUARD_US 100ULL

static inline bool djlink_probe_period_valid(uint64_t period_q16)
{
    return period_q16 >= 17022267924ULL && period_q16 <= 98418712588ULL;
}

static inline bool djlink_probe_control_matches(uint32_t candidate_generation, uint32_t current_generation,
                                                uint64_t candidate_beat, uint64_t armed_beat, uint64_t period_q16)
{
    return current_generation != 0 && candidate_generation == current_generation && candidate_beat == armed_beat &&
        djlink_probe_period_valid(period_q16);
}

static inline bool djlink_probe_earliest_tick(uint64_t now_tick, uint64_t actual_rise_tick, uint64_t *earliest)
{
    if (now_tick > INT64_MAX - 101 || actual_rise_tick > INT64_MAX - 250100) { return false; }
    uint64_t future = now_tick + 101;
    uint64_t spacing = actual_rise_tick + 250100;
    *earliest = future > spacing ? future : spacing;
    return true;
}

static inline bool djlink_probe_target_tick(uint64_t target_us, uint64_t origin_us, uint64_t now_tick,
                                            uint64_t last_rise_us, uint64_t *target_tick)
{
    if (target_us > INT64_MAX || target_us < origin_us || target_us < last_rise_us ||
        target_us - last_rise_us < 250100 || target_us - last_rise_us > 2000000 ||
        now_tick > INT64_MAX - 2000000) { return false; }
    uint64_t tick = target_us - origin_us;
    if (tick <= now_tick + DJLINK_PROBE_ALARM_GUARD_US || tick - now_tick > 2000000) { return false; }
    *target_tick = tick;
    return true;
}

static inline uint64_t djlink_probe_future_rise(uint64_t planned, uint64_t now, uint32_t *skipped)
{
    *skipped = 0;
    if (planned <= now + DJLINK_PROBE_ALARM_GUARD_US) {
        *skipped = (uint32_t)((now + DJLINK_PROBE_ALARM_GUARD_US - planned) / DJLINK_PROBE_PERIOD_US + 1);
        planned += (uint64_t)*skipped * DJLINK_PROBE_PERIOD_US;
    }
    return planned;
}
