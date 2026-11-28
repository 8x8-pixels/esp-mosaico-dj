#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Value only. local_us and rate refer to the exact output_frame/source point.
 * Adoption time is separate, and unknown across a discontinuous frame mapping. */
typedef struct {
    uint64_t local_us,output_frame,source_micro,adoption_us,adoption_frame;
    uint32_t source_epoch,transport_epoch,journal_generation,adoption_sequence;
    uint32_t request_sequence,applied_request_sequence,sequence,rate_ppm,sample_rate;
    uint32_t phase_q32,bpm_x100;
    bool valid,adoption_known,phase_valid;
} djlink_rate_observation_t;
