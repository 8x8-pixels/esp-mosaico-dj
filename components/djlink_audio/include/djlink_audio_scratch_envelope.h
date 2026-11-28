#pragma once
#include <stdbool.h>
#include <stdint.h>
/* Audio-owner de-click envelope, independent of cache/cursor motion. Zero-init. */
typedef struct {int16_t last,anchor;unsigned remaining;bool sounding;} djlink_audio_scratch_envelope_t;
int16_t djlink_audio_scratch_envelope(djlink_audio_scratch_envelope_t *state,bool sounding,int16_t sample);
