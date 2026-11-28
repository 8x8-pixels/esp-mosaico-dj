#include "djlink_audio_resample.h"

uint32_t djlink_audio_resample_restart(djlink_audio_resample_t *state, unsigned source_rate, uint32_t native_sample)
{
    uint64_t scaled = (uint64_t)native_sample * 48000;
    uint32_t origin = (uint32_t)((scaled + source_rate - 1) / source_rate);
    *state = (djlink_audio_resample_t){.phase = (unsigned)((uint64_t)origin * source_rate - scaled)};
    return origin;
}

static bool resample(djlink_audio_resample_t *state, unsigned source_rate,
                                const int16_t *input, size_t frames, unsigned channels,
                                int16_t *output, size_t capacity, size_t *produced, unsigned out_channels)
{
    if (!state || !input || !output || !produced || (channels != 1 && channels != 2) ||
        (source_rate != 44100 && source_rate != 48000) || frames > SIZE_MAX / 4 || capacity > SIZE_MAX / 4 ||
        state->phase >= source_rate) return false;
    size_t required = source_rate == 48000 ? frames : frames + (frames + 146) / 147 * 13;
    if (required < frames || capacity < required) return false;
    size_t count = 0;
    for (size_t frame = 0; frame < frames; frame++) {
        int32_t value = input[frame * channels];
        int32_t right = channels==2 ? input[frame*2+1] : value;
        if (out_channels==1 && channels==2) value=(value+right)/2;
        if (source_rate == 48000) {
            output[count*out_channels] = (int16_t)value;
            if (out_channels==2) output[count*2+1]=(int16_t)right;
            ++count;
            continue;
        }
        if (!state->initialized) {
            state->previous = (int16_t)value;state->previous_right=(int16_t)right;
            state->initialized = true;
            continue;
        }
        while (state->phase < 48000) {
            int64_t mixed = (int64_t)state->previous * (48000 - state->phase) +
                            (int64_t)value * state->phase;
            output[count*out_channels] = (int16_t)(mixed / 48000);
            if (out_channels==2) output[count*2+1]=(int16_t)(((int64_t)state->previous_right*(48000-state->phase)+
                (int64_t)right*state->phase)/48000);
            ++count;
            state->phase += source_rate;
        }
        state->phase -= 48000;
        state->previous = (int16_t)value;state->previous_right=(int16_t)right;
    }
    *produced = count;
    return true;
}

bool djlink_audio_resample_mono(djlink_audio_resample_t *state, unsigned source_rate,
    const int16_t *input, size_t frames, unsigned channels, int16_t *output, size_t capacity, size_t *produced)
{ return resample(state,source_rate,input,frames,channels,output,capacity,produced,1); }

bool djlink_audio_resample_stereo(djlink_audio_resample_t *state, unsigned source_rate,
    const int16_t *input, size_t frames, unsigned channels, int16_t *output, size_t capacity, size_t *produced)
{ return resample(state,source_rate,input,frames,channels,output,capacity,produced,2); }
