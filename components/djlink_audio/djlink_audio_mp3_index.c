#include "djlink_audio_mp3_index.h"

#include <string.h>

static uint32_t little32(const uint8_t *data)
{
    return (uint32_t)data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

uint32_t djlink_mp3_crc32(uint32_t crc, const void *data, size_t bytes)
{
    static const uint32_t table[16] = {0, 0x1db71064, 0x3b6e20c8, 0x26d930ac,
        0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344,
        0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
    const uint8_t *input = data;
    crc = ~crc;
    for (size_t offset = 0; offset < bytes; offset++) {
        crc ^= input[offset];
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return ~crc;
}

bool djlink_mp3_frame_parse(const uint8_t *header, djlink_mp3_frame_t *frame)
{
    if (!header || !frame || header[0] != 0xff || (header[1] & 0xfe) != 0xfa) return false;
    static const unsigned bitrates[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    unsigned rate_index = (header[2] >> 2) & 3;
    unsigned bitrate = bitrates[header[2] >> 4];
    if (!bitrate || rate_index > 1 || (header[3] & 3) == 2) return false;
    unsigned rate = rate_index ? 48000 : 44100;
    unsigned channels = (header[3] >> 6) == 3 ? 1 : 2;
    *frame = (djlink_mp3_frame_t){.rate = rate, .channels = channels,
        .bytes = 144000 * bitrate / rate + ((header[2] >> 1) & 1),
        .main_offset = 4 + (header[1] & 1 ? 0 : 2) + (channels == 1 ? 17 : 32)};
    return frame->bytes > frame->main_offset;
}

uint32_t djlink_mp3_index_offset(const djlink_mp3_index_t *index, unsigned frame)
{
    return little32(index->offsets + (size_t)frame * 4);
}

static bool reject(djlink_mp3_index_diagnostic_t *diagnostic, const char *reason, uint32_t expected, uint32_t actual)
{
    if (diagnostic) *diagnostic = (djlink_mp3_index_diagnostic_t){reason, expected, actual};
    return false;
}

bool djlink_mp3_index_parse_checked(const uint8_t *data, size_t bytes, uint32_t file_bytes,
    djlink_mp3_index_t *index, djlink_mp3_index_diagnostic_t *diagnostic)
{
    if (diagnostic) *diagnostic = (djlink_mp3_index_diagnostic_t){.reason = "ok"};
    if (!data || !index) return reject(diagnostic, "argument", 0, 0);
    if (bytes < DJLINK_MP3_INDEX_HEADER) return reject(diagnostic, "header_short", DJLINK_MP3_INDEX_HEADER, (uint32_t)bytes);
    if (memcmp(data, "DJMP3I01", 8)) {
        unsigned word = memcmp(data, "DJMP3I01", 4) ? 0 : 4;
        return reject(diagnostic, "magic", little32((const uint8_t *)"DJMP3I01" + word), little32(data + word));
    }
    if (little32(data + 8) != 1) return reject(diagnostic, "version", 1, little32(data + 8));
    if (little32(data + 12) != DJLINK_MP3_INDEX_HEADER)
        return reject(diagnostic, "header_size", DJLINK_MP3_INDEX_HEADER, little32(data + 12));
    if (little32(data + 16) != file_bytes) return reject(diagnostic, "mp3_size", little32(data + 16), file_bytes);
    if (little32(data + 32) != 1152) return reject(diagnostic, "samples_per_frame", 1152, little32(data + 32));
    if (little32(data + 48) != DJLINK_MP3_PREROLL_FRAMES)
        return reject(diagnostic, "preroll", DJLINK_MP3_PREROLL_FRAMES, little32(data + 48));
    if (little32(data + 56) > 1) return reject(diagnostic, "flags", 1, little32(data + 56));
    uint32_t header_crc = djlink_mp3_crc32(0, data, 60);
    if (header_crc != little32(data + 60)) return reject(diagnostic, "header_crc", little32(data + 60), header_crc);
    djlink_mp3_index_t parsed = {.offsets = data + DJLINK_MP3_INDEX_HEADER,
        .file_crc = little32(data + 20), .rate = little32(data + 24), .channels = little32(data + 28),
        .frames = little32(data + 36), .start = little32(data + 40), .end = little32(data + 44)};
    if (parsed.rate != 44100 && parsed.rate != 48000) return reject(diagnostic, "sample_rate", 48000, parsed.rate);
    if (!parsed.channels || parsed.channels > 2) return reject(diagnostic, "channels", 2, parsed.channels);
    if (!parsed.frames || parsed.frames > DJLINK_MP3_INDEX_MAX_FRAMES)
        return reject(diagnostic, "frame_count", DJLINK_MP3_INDEX_MAX_FRAMES, parsed.frames);
    if (parsed.start >= parsed.end) return reject(diagnostic, "audio_start", parsed.end, parsed.start);
    if (parsed.end > file_bytes) return reject(diagnostic, "audio_end", file_bytes, parsed.end);
    size_t expected_bytes = DJLINK_MP3_INDEX_HEADER + ((size_t)parsed.frames + 1) * 4;
    if (bytes != expected_bytes) return reject(diagnostic, "table_size", (uint32_t)expected_bytes, (uint32_t)bytes);
    uint32_t table_crc = djlink_mp3_crc32(0, parsed.offsets, bytes - DJLINK_MP3_INDEX_HEADER);
    if (table_crc != little32(data + 52)) return reject(diagnostic, "table_crc", little32(data + 52), table_crc);
    uint32_t first = djlink_mp3_index_offset(&parsed, 0), last = djlink_mp3_index_offset(&parsed, parsed.frames);
    if (first != parsed.start) return reject(diagnostic, "offset_start", parsed.start, first);
    if (last != parsed.end) return reject(diagnostic, "offset_end", parsed.end, last);
    uint32_t previous = parsed.start;
    for (unsigned frame = 1; frame <= parsed.frames; frame++) {
        uint32_t offset = djlink_mp3_index_offset(&parsed, frame);
        if (offset <= previous) return reject(diagnostic, "offset_order", previous, offset);
        if (offset > parsed.end) return reject(diagnostic, "offset_range", parsed.end, offset);
        if (offset - previous < 24 || offset - previous > 1441)
            return reject(diagnostic, "frame_length", offset - previous < 24 ? 24 : 1441, offset - previous);
        previous = offset;
    }
    *index = parsed;
    return true;
}

bool djlink_mp3_index_parse(const uint8_t *data, size_t bytes, uint32_t file_bytes, djlink_mp3_index_t *index)
{
    return djlink_mp3_index_parse_checked(data, bytes, file_bytes, index, NULL);
}

uint32_t djlink_mp3_index_duration(const djlink_mp3_index_t *index)
{
    uint64_t native = (uint64_t)index->frames * 1152;
    return index->rate == 48000 ? (uint32_t)native : (uint32_t)(((native - 1) * 48000 + index->rate - 1) / index->rate);
}

uint32_t djlink_mp3_index_target_frame(const djlink_mp3_index_t *index, uint32_t target)
{
    return (uint32_t)((uint64_t)target * index->rate / 48000 / 1152);
}
