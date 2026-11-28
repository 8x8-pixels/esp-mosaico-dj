#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "djlink_clock.h"
#include "djlink_time.h"

static int compare_double(const void *left, const void *right)
{
    double left_value = *(const double *)left;
    double right_value = *(const double *)right;
    return (left_value > right_value) - (left_value < right_value);
}

static double median(double *values, size_t count)
{
    qsort(values, count, sizeof(values[0]), compare_double);
    return count % 2 ? values[count / 2] : (values[count / 2 - 1] + values[count / 2]) / 2;
}

static bool regress(djlink_clock_t *clock, size_t count, bool masked, double *slope, double *intercept)
{
    double slave_mean = 0, offset_mean = 0;
    size_t used = 0;
    for (size_t index = 0; index < count; ++index) {
        if (masked && !clock->inlier[index]) { continue; }
        slave_mean += clock->relative_slave[index];
        offset_mean += clock->relative_offset[index];
        ++used;
    }
    if (used < 2) { return false; }
    slave_mean /= used; offset_mean /= used;
    double variance = 0, covariance = 0;
    for (size_t index = 0; index < count; ++index) {
        if (masked && !clock->inlier[index]) { continue; }
        double slave_delta = clock->relative_slave[index] - slave_mean;
        variance += slave_delta * slave_delta;
        covariance += slave_delta * (clock->relative_offset[index] - offset_mean);
    }
    if (variance <= 0 || !isfinite(variance) || !isfinite(covariance)) { return false; }
    *slope = covariance / variance;
    *intercept = offset_mean - *slope * slave_mean;
    return isfinite(*slope) && isfinite(*intercept);
}

static void refit(djlink_clock_t *clock, uint64_t bucket)
{
    djlink_clock_estimate_t result = {.quality = DJLINK_CLOCK_ACQUIRING, .min_rtt_us = UINT32_MAX};
    for (size_t index = 0; index < DJLINK_CLOCK_BUCKETS; ++index) {
        djlink_clock_point_t *point = &clock->points[index];
        if (!point->occupied || bucket < point->bucket || bucket - point->bucket >= DJLINK_CLOCK_BUCKETS) { continue; }
        ++result.buckets;
        if (point->rtt_us < result.min_rtt_us) { result.min_rtt_us = point->rtt_us; }
    }
    for (size_t index = 0; index < DJLINK_CLOCK_BUCKETS; ++index) {
        const djlink_clock_point_t *point = &clock->points[index];
        if (!point->occupied || bucket < point->bucket || bucket - point->bucket >= DJLINK_CLOCK_BUCKETS ||
            point->rtt_us > result.min_rtt_us + DJLINK_CLOCK_RTT_BAND_US) { continue; }
        clock->chosen[result.candidates++] = (uint16_t)index;
    }
    if (result.candidates < 2) { clock->estimate = result; return; }
    const djlink_clock_point_t *origin = &clock->points[clock->chosen[0]];
    result.master_ref_us = origin->master_mid;
    result.slave_ref_us = origin->slave_mid;
    for (size_t index = 0; index < result.candidates; ++index) {
        const djlink_clock_point_t *point = &clock->points[clock->chosen[index]];
        double slave = (double)((int64_t)point->slave_mid - (int64_t)origin->slave_mid) + point->slave_half * 0.5;
        double master = (double)((int64_t)point->master_mid - (int64_t)origin->master_mid) + point->master_half * 0.5;
        clock->relative_slave[index] = slave;
        clock->relative_offset[index] = master - slave;
    }
    double slope, intercept;
    if (!regress(clock, result.candidates, false, &slope, &intercept)) { clock->estimate = result; return; }
    for (size_t index = 0; index < result.candidates; ++index) {
        clock->residual[index] = clock->relative_offset[index] - (intercept + slope * clock->relative_slave[index]);
        clock->scratch[index] = clock->residual[index];
    }
    double center = median(clock->scratch, result.candidates);
    for (size_t index = 0; index < result.candidates; ++index) { clock->scratch[index] = fabs(clock->residual[index] - center); }
    double threshold = fmax(250.0, 4.5 * 1.4826 * median(clock->scratch, result.candidates));
    uint64_t first_master_rx = UINT64_MAX;
    result.oldest_slave_us = UINT64_MAX;
    for (size_t index = 0; index < result.candidates; ++index) {
        clock->inlier[index] = fabs(clock->residual[index] - center) <= threshold;
        if (!clock->inlier[index]) { continue; }
        const djlink_clock_point_t *point = &clock->points[clock->chosen[index]];
        ++result.used;
        if (point->master_rx < first_master_rx) { first_master_rx = point->master_rx; }
        if (point->master_rx > result.newest_master_rx_us) { result.newest_master_rx_us = point->master_rx; }
        if (point->slave_mid < result.oldest_slave_us) { result.oldest_slave_us = point->slave_mid; }
        if (point->slave_mid > result.newest_slave_us) { result.newest_slave_us = point->slave_mid; }
    }
    result.residual_rejected = result.candidates - result.used;
    if (!regress(clock, result.candidates, true, &slope, &intercept)) { clock->estimate = result; return; }
    result.fit_available = true;
    result.a = 1 + slope;
    result.drift_ppm = slope * 1000000;
    result.correction_us = intercept;
    result.span_us = result.newest_master_rx_us - first_master_rx;
    double sum_squared = 0;
    for (size_t index = 0; index < result.candidates; ++index) {
        if (!clock->inlier[index]) { continue; }
        double residual = clock->relative_offset[index] - (intercept + slope * clock->relative_slave[index]);
        sum_squared += residual * residual;
    }
    result.residual_rms_us = sqrt(sum_squared / result.used);
    result.b_approx_us = (double)((int64_t)result.master_ref_us - (int64_t)result.slave_ref_us) - slope * (double)result.slave_ref_us + intercept;
    double latest_relative = (double)((int64_t)result.newest_slave_us - (int64_t)result.slave_ref_us);
    result.offset_approx_us = (double)((int64_t)result.master_ref_us - (int64_t)result.slave_ref_us) + slope * latest_relative + intercept;
    if (result.used >= DJLINK_CLOCK_MIN_POINTS && result.span_us >= DJLINK_CLOCK_MIN_SPAN_US) {
        result.quality = result.a > 0 && isfinite(result.a) && fabs(result.drift_ppm) <= 500 &&
            isfinite(result.residual_rms_us) && result.residual_rms_us <= 750 ? DJLINK_CLOCK_VALID : DJLINK_CLOCK_DEGRADED;
    }
    clock->estimate = result;
}

void djlink_clock_reset(djlink_clock_t *clock, uint32_t session)
{
    memset(clock, 0, sizeof(*clock));
    clock->session = session;
    clock->estimate.quality = DJLINK_CLOCK_EMPTY;
}

bool djlink_clock_add(djlink_clock_t *clock, const djlink_clock_sample_t *sample)
{
    djlink_time_pending_t pending = {.pending = true, .session = clock->session, .sequence = sample->sequence, .t1 = sample->t1};
    djlink_time_frame_t frame = {.kind = DJLINK_TIME_RESP, .session = sample->session, .sequence = sample->sequence,
        .t1 = sample->t1, .t2 = sample->t2, .t3 = sample->t3};
    if (clock->session == 0 || sample->sequence == 0 || !djlink_time_observation_valid(&pending, &frame, sample->t4) ||
        (clock->seen && (sample->sequence <= clock->last_sequence || sample->t1 <= clock->last_t1 ||
                        sample->t2 <= clock->last_t2 || sample->t4 <= clock->last_t4))) {
        ++clock->invalid;
        return false;
    }
    clock->seen = true;
    ++clock->observations;
    clock->last_sequence = sample->sequence;
    clock->last_t1 = sample->t1; clock->last_t2 = sample->t2; clock->last_t4 = sample->t4;
    uint64_t bucket = sample->t4 / DJLINK_CLOCK_BUCKET_US;
    djlink_clock_point_t *point = &clock->points[bucket % DJLINK_CLOCK_BUCKETS];
    uint32_t rtt = djlink_time_metrics(&frame, sample->t4).rtt_us;
    if (!point->occupied || point->bucket != bucket || rtt < point->rtt_us) {
        *point = (djlink_clock_point_t) {
            .occupied = true, .bucket = bucket, .rtt_us = rtt, .master_rx = sample->t4,
            .master_mid = sample->t1 + (sample->t4 - sample->t1) / 2,
            .slave_mid = sample->t2 + (sample->t3 - sample->t2) / 2,
            .master_half = (sample->t4 - sample->t1) % 2, .slave_half = (sample->t3 - sample->t2) % 2,
        };
    }
    refit(clock, bucket);
    return true;
}

djlink_clock_estimate_t djlink_clock_snapshot(const djlink_clock_t *clock, uint64_t master_now_us)
{
    djlink_clock_estimate_t result = clock->estimate;
    result.session = clock->session; result.observations = clock->observations; result.invalid = clock->invalid;
    if (!clock->seen) { return result; }
    if (master_now_us > INT64_MAX || master_now_us < clock->last_t4 ||
        (result.fit_available && master_now_us < result.newest_master_rx_us)) {
        result.quality = DJLINK_CLOCK_STALE; result.age_us = UINT64_MAX; return result;
    }
    result.age_us = master_now_us - clock->last_t4;
    if (result.fit_available && master_now_us - result.newest_master_rx_us > result.age_us) {
        result.age_us = master_now_us - result.newest_master_rx_us;
    }
    if (result.age_us >= DJLINK_CLOCK_STALE_US) { result.quality = DJLINK_CLOCK_STALE; }
    return result;
}

bool djlink_clock_to_master(const djlink_clock_t *clock, uint64_t slave_us, uint64_t master_now_us, uint64_t *master_us)
{
    djlink_clock_estimate_t result = djlink_clock_snapshot(clock, master_now_us);
    if (result.quality != DJLINK_CLOCK_VALID || slave_us > INT64_MAX || slave_us < result.oldest_slave_us ||
        (slave_us > result.newest_slave_us && slave_us - result.newest_slave_us > DJLINK_CLOCK_STALE_US)) { return false; }
    double relative = (double)((int64_t)slave_us - (int64_t)result.slave_ref_us);
    double delta = result.a * relative + result.correction_us;
    if (!isfinite(delta) || fabs(delta) > 2.0 * DJLINK_CLOCK_BUCKETS * DJLINK_CLOCK_BUCKET_US) { return false; }
    int64_t rounded = llround(delta);
    if ((rounded > 0 && result.master_ref_us > (uint64_t)(INT64_MAX - rounded)) ||
        (rounded < 0 && result.master_ref_us < (uint64_t)-rounded)) { return false; }
    *master_us = (uint64_t)((int64_t)result.master_ref_us + rounded);
    return true;
}

bool djlink_clock_to_slave(const djlink_clock_t *clock, uint64_t master_us, uint64_t master_now_us, uint64_t *slave_us)
{
    djlink_clock_estimate_t result = djlink_clock_snapshot(clock, master_now_us);
    if (slave_us == NULL || result.quality != DJLINK_CLOCK_VALID || !result.fit_available ||
        master_us > INT64_MAX || !isfinite(result.a) || result.a <= 0 || !isfinite(result.correction_us)) { return false; }
    double relative = (double)((int64_t)master_us - (int64_t)result.master_ref_us);
    double delta = (relative - result.correction_us) / result.a;
    if (!isfinite(delta) || fabs(delta) > 2.0 * DJLINK_CLOCK_BUCKETS * DJLINK_CLOCK_BUCKET_US) { return false; }
    int64_t rounded = llround(delta);
    if ((rounded > 0 && result.slave_ref_us > (uint64_t)(INT64_MAX - rounded)) ||
        (rounded < 0 && result.slave_ref_us < (uint64_t)-rounded)) { return false; }
    uint64_t converted = (uint64_t)((int64_t)result.slave_ref_us + rounded);
    if (converted < result.oldest_slave_us ||
        (converted > result.newest_slave_us && converted - result.newest_slave_us > DJLINK_CLOCK_STALE_US)) { return false; }
    *slave_us = converted;
    return true;
}

const char *djlink_clock_quality_name(djlink_clock_quality_t quality)
{
    switch (quality) {
    case DJLINK_CLOCK_EMPTY: return "empty";
    case DJLINK_CLOCK_ACQUIRING: return "acquiring";
    case DJLINK_CLOCK_VALID: return "valid";
    case DJLINK_CLOCK_DEGRADED: return "degraded";
    case DJLINK_CLOCK_STALE: return "stale";
    default: return "unknown";
    }
}
