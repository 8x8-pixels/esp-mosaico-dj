#include "djlink_audio_mono.h"

void djlink_audio_stereo_to_mono(const int16_t *stereo, int16_t *mono, size_t frames)
{
    for (size_t i = 0; i < frames; ++i) {
        mono[i] = (int16_t)(((int32_t)stereo[2 * i] + stereo[2 * i + 1]) / 2);
    }
}

void djlink_audio_mono_to_stereo(const int16_t *mono, int16_t *stereo, size_t frames)
{
    for (size_t i = 0; i < frames; ++i) stereo[2 * i] = stereo[2 * i + 1] = mono[i];
}
