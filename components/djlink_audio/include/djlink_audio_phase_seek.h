#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "djlink_rate_observation.h"

#define DJLINK_PHASE_GRID_MAX 65536u
/* Caller owns immutable storage until all audio references have been retired.
 * Init is loader-only O(n); target is audio-safe O(log n), with no allocation. */
typedef struct {
    const uint32_t *frames;
    uint32_t count,duration,generation,transport_epoch;
} djlink_audio_phase_grid_t;
typedef struct {
    uint32_t generation,transport_epoch;
    uint64_t reference_us,apply_us,expires_us;
    double head,phase,effective_bpm;
} djlink_audio_phase_request_t;
bool djlink_audio_phase_grid_init(djlink_audio_phase_grid_t *,const uint32_t *,
    uint32_t count,uint32_t duration,uint32_t generation,uint32_t transport_epoch);
/* Validated descriptor only. Failure preserves target. No edge clamping. */
bool djlink_audio_phase_target(const djlink_audio_phase_grid_t *,
    const djlink_audio_phase_request_t *,uint32_t *target);
bool djlink_audio_observation_phase(djlink_rate_observation_t *,const djlink_audio_phase_grid_t *);
