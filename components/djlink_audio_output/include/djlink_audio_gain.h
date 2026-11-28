#pragma once
#include <stddef.h>
#include <stdint.h>

// Audio task owns gain. One block ramps both channels identically; 100% is bit exact.
static inline void djlink_audio_gain(int16_t *stereo, size_t frames, unsigned target_percent, int32_t *gain)
{
    if (!stereo || !gain || !frames || target_percent > 100) return;
    int32_t target = (int32_t)(target_percent * 65536u / 100u), initial = *gain;
    if (initial == target) {
        if (target == 65536) return;
        for (size_t sample = 0; sample < frames * 2; sample++)
            stereo[sample] = target ? (int16_t)((int32_t)stereo[sample] * target / 65536) : 0;
        return;
    }
    for (size_t frame = 0; frame < frames; frame++) {
        int32_t next = initial + (int32_t)((int64_t)(target - initial) * (int64_t)(frame + 1) / (int64_t)frames);
        stereo[frame * 2] = (int16_t)((int32_t)stereo[frame * 2] * next / 65536);
        stereo[frame * 2 + 1] = (int16_t)((int32_t)stereo[frame * 2 + 1] * next / 65536);
    }
    *gain = target;
}
