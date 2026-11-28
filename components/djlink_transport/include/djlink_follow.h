#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    double phase, age_us, native_bpm, effective_bpm;
    unsigned rate_ppm;
    bool playing, phase_valid;
} djlink_follow_anchor_t;
typedef struct {
    unsigned base_rate_ppm;
    bool available, range_error;
} djlink_follow_result_t;
/* Stateless musical tempo ratio only. No phase correction or LOCK proof. */
djlink_follow_result_t djlink_follow_base(const djlink_follow_anchor_t *master,
    const djlink_follow_anchor_t *follower);
