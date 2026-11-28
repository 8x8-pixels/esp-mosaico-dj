#ifndef DJLINK_AUDIO_PICOLA_SEARCH_H
#define DJLINK_AUDIO_PICOLA_SEARCH_H

#include <stddef.h>
#include <stdint.h>

/* Computes four partial SAD sums over a nonzero multiple of four samples.
 * Pointers are 16-byte aligned. Samples have already been widened from s16.
 * Each lane sum is <= 240*65535, safely within signed 32-bit arithmetic.
 */
typedef void (*djlink_audio_picola_sad32_t)(const int32_t *first, const int32_t *second,
                                           uint32_t *sums, size_t count);

typedef struct {
    _Alignas(16) int32_t first[960];
    _Alignas(16) int32_t shifted[1920];
    _Alignas(16) uint32_t sums[4];
    djlink_audio_picola_sad32_t sad;
} djlink_audio_picola_search_workspace_t;

/* Period-search callback for the stream API. Context is a persistent aligned
 * workspace with sad set. All bounds are validated by stream init.
 */
size_t djlink_audio_picola_search_wide(const int16_t *input, unsigned min_lag,
                                      unsigned max_lag, void *context);

/* Bounded approximate search: stride8 AMDF at every lag, four separated coarse
 * minima, full-resolution +/-4 refinement and both endpoints. Same validated
 * 96..960 bounds/workspace/backend as wide, no allocation or retained history.
 * Exact full-range AMDF equality is not promised. Ties choose the smaller lag. */
size_t djlink_audio_picola_search_quick(const int16_t *input, unsigned min_lag,
                                      unsigned max_lag, void *context);

#endif
