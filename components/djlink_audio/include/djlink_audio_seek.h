#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

bool djlink_audio_analysis_time_ms(uint32_t position, unsigned rate, unsigned metadata_frames, uint32_t *time_ms);

typedef enum {
    DJLINK_AUDIO_BLOCK_OK, DJLINK_AUDIO_BLOCK_EOF, DJLINK_AUDIO_BLOCK_ERROR,
} djlink_audio_block_result_t;

typedef djlink_audio_block_result_t (*djlink_audio_block_reader_t)(void *context,
    const int16_t **samples, size_t *frames);

djlink_audio_block_result_t djlink_audio_seek_forward_channels(djlink_audio_block_reader_t reader,
    void *context, uint32_t target, const int16_t **samples, size_t *frames, unsigned channels);
djlink_audio_block_result_t djlink_audio_seek_forward(djlink_audio_block_reader_t reader,
    void *context, uint32_t target, const int16_t **samples, size_t *frames);
uint32_t djlink_audio_position_advance(uint64_t *position_milli, unsigned produced,
    unsigned rate, uint32_t duration);
