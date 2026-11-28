#ifndef DJLINK_AUDIO_PICOLA_INTERNAL_H
#define DJLINK_AUDIO_PICOLA_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

/* Caller supplies a validated 2*max_lag input window. */
static inline size_t djlink_audio_picola_period(const int16_t *input,
                                               unsigned min_lag, unsigned max_lag)
{
    uint64_t best = UINT64_MAX;
    size_t period = min_lag;
    for (size_t lag = min_lag; lag <= max_lag; ++lag) {
        uint64_t error = 0;
        for (size_t i = 0; i < max_lag; ++i) {
            int32_t difference = (int32_t)input[i] - input[i + lag];
            error += (uint32_t)(difference < 0 ? -difference : difference);
        }
        if (error < best) {
            best = error;
            period = lag;
        }
    }
    return period;
}

static inline int16_t djlink_audio_picola_blend(int16_t first, int16_t second,
                                               size_t index, size_t period)
{
    int64_t value = (int64_t)first * (int64_t)(period - index) +
                    (int64_t)second * (int64_t)index;
    return (int16_t)(value / (int64_t)period);
}

#endif
