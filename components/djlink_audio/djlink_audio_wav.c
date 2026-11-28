#include <limits.h>
#include <string.h>
#include "djlink_audio_wav.h"

static uint16_t read_u16(const uint8_t *bytes)
{
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static uint32_t read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

bool djlink_audio_wav_open(const uint8_t *bytes, size_t size, djlink_audio_wav_t *wav)
{
    if (bytes == NULL || wav == NULL || size < 12 || memcmp(bytes, "RIFF", 4) != 0 ||
        memcmp(bytes + 8, "WAVE", 4) != 0 || read_u32(bytes + 4) != size - 8) { return false; }
    bool have_format = false;
    const uint8_t *data = NULL;
    size_t data_size = 0;
    for (size_t offset = 12; offset <= size - 8;) {
        uint32_t chunk_size = read_u32(bytes + offset + 4);
        size_t payload = offset + 8;
        if (chunk_size > size - payload) { return false; }
        if (memcmp(bytes + offset, "fmt ", 4) == 0) {
            if (have_format || chunk_size != 16 || read_u16(bytes + payload) != 1 ||
                read_u16(bytes + payload + 2) != 2 || read_u32(bytes + payload + 4) != 48000 ||
                read_u32(bytes + payload + 8) != 192000 || read_u16(bytes + payload + 12) != 4 ||
                read_u16(bytes + payload + 14) != 16) { return false; }
            have_format = true;
        } else if (memcmp(bytes + offset, "data", 4) == 0) {
            if (data != NULL || chunk_size == 0 || chunk_size % 4 != 0) { return false; }
            data = bytes + payload;
            data_size = chunk_size;
        }
        size_t padded = (size_t)chunk_size + (chunk_size & 1U);
        if (padded > size - payload) { return false; }
        offset = payload + padded;
    }
    if (!have_format || data == NULL || data_size / 4 > UINT32_MAX) { return false; }
    *wav = (djlink_audio_wav_t){.data = data, .data_size = data_size, .sample_rate_hz = 48000,
        .frame_count = (uint32_t)(data_size / 4), .channels = 2, .bits_per_sample = 16};
    return true;
}

static bool parse_stream_format(const uint8_t *format, uint32_t size, uint16_t *bits_per_sample)
{
    static const uint8_t pcm_subformat[16] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                              0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71};
    if (size != 16 && size != 18 && size != 40) { return false; }
    uint16_t tag = read_u16(format);
    uint16_t bits = read_u16(format + 14);
    uint16_t block_align = (uint16_t)(2U * bits / 8U);
    if (read_u16(format + 2) != 2 || read_u32(format + 4) != 48000 ||
        (bits != 16 && bits != 24) || read_u16(format + 12) != block_align ||
        read_u32(format + 8) != 48000U * block_align) { return false; }
    if (tag == 0xfffe) {
        if (size != 40 || read_u16(format + 16) != 22 || read_u16(format + 18) != bits ||
            memcmp(format + 24, pcm_subformat, sizeof(pcm_subformat)) != 0) { return false; }
    } else if (tag != 1) {
        return false;
    }
    *bits_per_sample = bits;
    return true;
}

bool djlink_audio_wav_parse_stream(const uint8_t *prefix, size_t prefix_size, uint64_t file_size,
                                   djlink_audio_wav_stream_t *stream)
{
    if (prefix == NULL || stream == NULL || prefix_size < 12 || prefix_size > file_size ||
        memcmp(prefix, "RIFF", 4) != 0 || memcmp(prefix + 8, "WAVE", 4) != 0) { return false; }
    uint64_t riff_end = 8 + (uint64_t)read_u32(prefix + 4);
    if (riff_end > file_size) { return false; }
    uint16_t bits = 0;
    for (uint64_t offset = 12; offset + 8 <= riff_end;) {
        if (offset + 8 > prefix_size) { return false; }
        uint32_t chunk_size = read_u32(prefix + offset + 4);
        uint64_t payload = offset + 8;
        if (chunk_size > riff_end - payload) { return false; }
        if (memcmp(prefix + offset, "fmt ", 4) == 0) {
            if (bits != 0 || payload + chunk_size > prefix_size ||
                !parse_stream_format(prefix + payload, chunk_size, &bits)) { return false; }
        } else if (memcmp(prefix + offset, "data", 4) == 0) {
            uint16_t block_align = (uint16_t)(2U * bits / 8U);
            if (bits == 0 || chunk_size == 0 || chunk_size % block_align != 0) { return false; }
            *stream = (djlink_audio_wav_stream_t){.data_offset = payload, .data_size = chunk_size,
                .frame_count = chunk_size / block_align, .bits_per_sample = bits,
                .block_align = block_align};
            return true;
        }
        offset = payload + chunk_size + (chunk_size & 1U);
    }
    return false;
}

bool djlink_audio_pcm_to_s16(const uint8_t *source, size_t samples, uint16_t bits_per_sample,
                             int16_t *destination)
{
    if (source == NULL || destination == NULL) { return false; }
    if (bits_per_sample == 16) {
        for (size_t index = 0; index < samples; ++index) {
            destination[index] = (int16_t)read_u16(source + index * 2);
        }
    } else if (bits_per_sample == 24) {
        for (size_t index = 0; index < samples; ++index) {
            destination[index] = (int16_t)read_u16(source + index * 3 + 1);
        }
    } else {
        return false;
    }
    return true;
}

bool djlink_audio_wav_sample(const djlink_audio_wav_t *wav, uint32_t frame, unsigned channel,
                             int16_t *sample)
{
    if (wav == NULL || sample == NULL || wav->data == NULL || frame >= wav->frame_count || channel >= 2) {
        return false;
    }
    const uint8_t *bytes = wav->data + ((size_t)frame * 2 + channel) * 2;
    *sample = (int16_t)read_u16(bytes);
    return true;
}
