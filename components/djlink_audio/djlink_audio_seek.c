#include "djlink_audio_seek.h"

bool djlink_audio_analysis_time_ms(uint32_t position, unsigned rate, unsigned metadata_frames, uint32_t *time_ms)
{
    if (!time_ms || (rate != 44100 && rate != 48000) || metadata_frames > 1) return false;
    uint64_t native_scaled = (uint64_t)position * rate + (uint64_t)metadata_frames * 1152 * 48000;
    *time_ms = (uint32_t)(native_scaled * 1000 / (48000ULL * rate));
    return true;
}

djlink_audio_block_result_t djlink_audio_seek_forward_channels(djlink_audio_block_reader_t reader,
    void *context, uint32_t target, const int16_t **samples, size_t *frames, unsigned channels)
{
    if (!reader || !samples || !frames || (channels!=1 && channels!=2)) return DJLINK_AUDIO_BLOCK_ERROR;
    for (;;) {
        djlink_audio_block_result_t result = reader(context, samples, frames);
        if (result != DJLINK_AUDIO_BLOCK_OK) return result;
        if (!*samples || !*frames || *frames>SIZE_MAX/(channels*sizeof(int16_t))) return DJLINK_AUDIO_BLOCK_ERROR;
        if (target < *frames) {
            *samples += (size_t)target * channels;
            *frames -= target;
            return DJLINK_AUDIO_BLOCK_OK;
        }
        target -= (uint32_t)*frames;
    }
}

djlink_audio_block_result_t djlink_audio_seek_forward(djlink_audio_block_reader_t reader,
    void *context, uint32_t target, const int16_t **samples, size_t *frames)
{ return djlink_audio_seek_forward_channels(reader,context,target,samples,frames,1); }

uint32_t djlink_audio_position_advance(uint64_t *position_milli, unsigned produced,
    unsigned rate, uint32_t duration)
{
    *position_milli += (uint64_t)produced * rate;
    if (duration) *position_milli %= (uint64_t)duration * 1000;
    return (uint32_t)(*position_milli / 1000);
}
