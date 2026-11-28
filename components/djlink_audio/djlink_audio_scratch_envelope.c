#include "djlink_audio_scratch_envelope.h"
#include <stddef.h>

int16_t djlink_audio_scratch_envelope(djlink_audio_scratch_envelope_t *state,
    bool sounding, int16_t sample)
{
    if (!state) return 0;
    enum { transition_frames = 64 };
    if (sounding != state->sounding) {
        state->sounding = sounding;
        state->anchor = state->last;
        state->remaining = transition_frames;
    }
    if (!sounding) sample = 0;
    if (state->remaining) {
        unsigned old_weight = --state->remaining;
        sample = (int16_t)(((int32_t)state->anchor * (int32_t)old_weight +
            (int32_t)sample * (int32_t)(transition_frames - old_weight)) / transition_frames);
    }
    state->last = sample;
    return sample;
}

