#include "djlink_rate.h"
#include "djlink_audio_picola.h"
#include "djlink_audio_picola_internal.h"
#include <string.h>

bool djlink_audio_picola_cycle(const int16_t *input, size_t input_frames,
                              int16_t *output, size_t output_capacity,
                              unsigned rate_permille, unsigned min_lag, unsigned max_lag,
                              djlink_audio_picola_result_t *result)
{
    if (!input || !output || !result || rate_permille < DJLINK_ENGINE_RATE_MIN || rate_permille > DJLINK_ENGINE_RATE_MAX ||
        min_lag < 96 || max_lag > 960 || min_lag > max_lag) {
        return false;
    }
    if (rate_permille == 1000) {
        if (output_capacity < input_frames || input_frames > SIZE_MAX / sizeof(*input)) {
            return false;
        }
        memcpy(output, input, input_frames * sizeof(*input));
        *result = (djlink_audio_picola_result_t){input_frames, input_frames, 0};
        return true;
    }
    if (input_frames < 2 * max_lag) {
        return false;
    }
    /* Equal-length AMDF windows; 64-bit sum covers full-scale s16 differences.
     * Strict comparison selects the shortest lag on ties (including silence).
     */
    size_t period = djlink_audio_picola_period(input, min_lag, max_lag);
    unsigned delta = rate_permille > 1000 ? rate_permille - 1000 : 1000 - rate_permille;
    size_t produced = (period * 1000 + delta / 2) / delta;
    size_t consumed = rate_permille > 1000 ? produced + period : produced - period;
    if (input_frames < consumed || output_capacity < produced) {
        return false;
    }
    if (rate_permille > 1000) {
        for (size_t i = 0; i < period; ++i) {
            output[i] = djlink_audio_picola_blend(input[i], input[i + period], i, period);
        }
        memcpy(output + period, input + 2 * period, (produced - period) * sizeof(*input));
    } else {
        memcpy(output, input, period * sizeof(*input));
        for (size_t i = 0; i < period; ++i) {
            output[i + period] = djlink_audio_picola_blend(input[i + period], input[i], i, period);
        }
        memcpy(output + 2 * period, input + period, (produced - 2 * period) * sizeof(*input));
    }
    *result = (djlink_audio_picola_result_t){consumed, produced, period};
    return true;
}
