#ifndef DJLINK_AUDIO_MONO_H
#define DJLINK_AUDIO_MONO_H

#include <stddef.h>
#include <stdint.h>

/* Equal-weight L/R average, truncating toward zero. Forward in-place allowed. */
void djlink_audio_stereo_to_mono(const int16_t *stereo, int16_t *mono, size_t frames);
/* Buffers must not overlap. */
void djlink_audio_mono_to_stereo(const int16_t *mono, int16_t *stereo, size_t frames);

#endif
