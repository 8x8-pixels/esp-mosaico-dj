#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    unsigned phase;
    int16_t previous, previous_right;
    bool initialized;
} djlink_audio_resample_t;

uint32_t djlink_audio_resample_restart(djlink_audio_resample_t *state, unsigned source_rate, uint32_t native_sample);

/* Capacity/produced are frames; output has capacity*2 s16 entries. Mono input is duplicated. */
bool djlink_audio_resample_stereo(djlink_audio_resample_t *state, unsigned source_rate,
    const int16_t *input, size_t frames, unsigned channels, int16_t *output, size_t capacity, size_t *produced);

bool djlink_audio_resample_mono(djlink_audio_resample_t *state, unsigned source_rate,
                                const int16_t *input, size_t frames, unsigned channels,
                                int16_t *output, size_t capacity, size_t *produced);
