#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "djlink_clock_sample.h"

#define DJLINK_CLOCK_BUCKETS 128
#define DJLINK_CLOCK_BUCKET_US 1000000ULL
#define DJLINK_CLOCK_MIN_POINTS 16
#define DJLINK_CLOCK_MIN_SPAN_US 30000000ULL
#define DJLINK_CLOCK_STALE_US 3000000ULL
#define DJLINK_CLOCK_RTT_BAND_US 2000U

typedef enum {
    DJLINK_CLOCK_EMPTY,
    DJLINK_CLOCK_ACQUIRING,
    DJLINK_CLOCK_VALID,
    DJLINK_CLOCK_DEGRADED,
    DJLINK_CLOCK_STALE,
} djlink_clock_quality_t;

typedef struct {
    bool occupied, master_half, slave_half;
    uint64_t bucket, master_mid, slave_mid, master_rx;
    uint32_t rtt_us;
} djlink_clock_point_t;

typedef struct {
    djlink_clock_quality_t quality;
    bool fit_available;
    uint32_t session, observations, invalid;
    size_t buckets, candidates, used, residual_rejected;
    uint32_t min_rtt_us;
    uint64_t master_ref_us, slave_ref_us, oldest_slave_us, newest_slave_us, newest_master_rx_us;
    uint64_t span_us, age_us;
    double a, correction_us, drift_ppm, residual_rms_us, b_approx_us, offset_approx_us;
} djlink_clock_estimate_t;

typedef struct {
    uint32_t session, last_sequence, observations, invalid;
    bool seen;
    uint64_t last_t1, last_t2, last_t4;
    djlink_clock_point_t points[DJLINK_CLOCK_BUCKETS];
    djlink_clock_estimate_t estimate;
    uint16_t chosen[DJLINK_CLOCK_BUCKETS];
    bool inlier[DJLINK_CLOCK_BUCKETS];
    double relative_slave[DJLINK_CLOCK_BUCKETS], relative_offset[DJLINK_CLOCK_BUCKETS];
    double residual[DJLINK_CLOCK_BUCKETS], scratch[DJLINK_CLOCK_BUCKETS];
} djlink_clock_t;

void djlink_clock_reset(djlink_clock_t *clock, uint32_t session);
bool djlink_clock_add(djlink_clock_t *clock, const djlink_clock_sample_t *sample);
djlink_clock_estimate_t djlink_clock_snapshot(const djlink_clock_t *clock, uint64_t master_now_us);
bool djlink_clock_to_master(const djlink_clock_t *clock, uint64_t slave_us, uint64_t master_now_us, uint64_t *master_us);
bool djlink_clock_to_slave(const djlink_clock_t *clock, uint64_t master_us, uint64_t master_now_us, uint64_t *slave_us);
const char *djlink_clock_quality_name(djlink_clock_quality_t quality);
