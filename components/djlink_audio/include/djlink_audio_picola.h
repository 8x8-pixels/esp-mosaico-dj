#ifndef DJLINK_AUDIO_PICOLA_H
#define DJLINK_AUDIO_PICOLA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Host reference: one complete PICOLA cycle, mono s16 at 48 kHz.
 * rate_permille is source/output speed (500..2000). Buffers must not overlap.
 * No allocation. On failure output and result are unchanged. Not a streaming API.
 * Unity copies the entire input exactly. Non-unity needs 2*max_lag for search
 * and enough input/output for the selected cycle; retry with a larger buffer.
 */
typedef struct {
    size_t consumed;
    size_t produced;
    size_t period;
} djlink_audio_picola_result_t;

bool djlink_audio_picola_cycle(const int16_t *input, size_t input_frames,
                              int16_t *output, size_t output_capacity,
                              unsigned rate_permille, unsigned min_lag, unsigned max_lag,
                              djlink_audio_picola_result_t *result);

#endif
