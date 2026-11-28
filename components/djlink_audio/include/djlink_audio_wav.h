#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint8_t *data;
    size_t data_size;
    uint32_t sample_rate_hz;
    uint32_t frame_count;
    uint16_t channels;
    uint16_t bits_per_sample;
} djlink_audio_wav_t;

// Stereo 48 kHz PCM layout located from a file prefix; data may extend past the prefix.
typedef struct {
    uint64_t data_offset;
    uint64_t data_size;
    uint32_t frame_count;
    uint16_t bits_per_sample;
    uint16_t block_align;
} djlink_audio_wav_stream_t;

bool djlink_audio_wav_open(const uint8_t *bytes, size_t size, djlink_audio_wav_t *wav);
bool djlink_audio_wav_sample(const djlink_audio_wav_t *wav, uint32_t frame, unsigned channel,
                             int16_t *sample);
bool djlink_audio_wav_parse_stream(const uint8_t *prefix, size_t prefix_size, uint64_t file_size,
                                   djlink_audio_wav_stream_t *stream);
// Converts interleaved little-endian 16/24-bit PCM to int16; 24-bit keeps the upper 16 bits.
bool djlink_audio_pcm_to_s16(const uint8_t *source, size_t samples, uint16_t bits_per_sample,
                             int16_t *destination);
