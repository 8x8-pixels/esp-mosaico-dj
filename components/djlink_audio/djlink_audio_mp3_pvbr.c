#include "djlink_audio_mp3_pvbr.h"

#include <string.h>

static bool id3_end(djlink_mp3_read_at_t read_at, void *context, uint32_t file_bytes, uint32_t *end)
{
    uint8_t header[10];
    *end = 0;
    if (file_bytes < sizeof(header) || !read_at(context, 0, header, sizeof(header))) return false;
    if (memcmp(header, "ID3", 3)) return true;
    if (header[3] < 2 || header[3] > 4 || header[4] == 255) return false;
    unsigned allowed_flags = header[3] == 2 ? 0xc0 : header[3] == 3 ? 0xe0 : 0xf0;
    if (header[5] & ~allowed_flags) return false;
    uint32_t bytes = 0;
    for (unsigned position = 6; position < 10; position++) {
        if (header[position] & 0x80) return false;
        bytes = (bytes << 7) | header[position];
    }
    uint32_t total = bytes + 10 + (header[3] == 4 && (header[5] & 0x10) ? 10 : 0);
    if (total > file_bytes) return false;
    *end = total;
    return true;
}

bool djlink_mp3_pvbr_build(djlink_mp3_read_at_t read_at, void *context, uint32_t file_bytes,
    const uint32_t *offsets, djlink_mp3_pvbr_t *result)
{
    if (!read_at || !offsets || !result) return false;
    memset(result, 0, sizeof(*result));
    for (unsigned entry = 1; entry < DJLINK_MP3_PVBR_ENTRIES; entry++) {
        if (offsets[entry] < offsets[entry - 1]) return false;
    }
    if (offsets[0] == offsets[DJLINK_MP3_PVBR_ENTRIES - 1]) return false;
    uint32_t tag_end;
    if (!id3_end(read_at, context, file_bytes, &tag_end)) return false;
    uint32_t origins[2] = {0, tag_end};
    unsigned matched[2] = {0, 0};
    bool valid[2] = {true, tag_end != 0};
    uint32_t cursor = tag_end;
    uint32_t physical_frames = 0;
    uint32_t metadata_frames = 0;
    uint32_t rate = 0, channels = 0, audio_start = 0;
    while (cursor < file_bytes) {
        uint8_t header[4];
        if (file_bytes - cursor < sizeof(header) || !read_at(context, cursor, header, sizeof(header))) return false;
        if (file_bytes - cursor == 128 && !memcmp(header, "TAG", 3)) break;
        djlink_mp3_frame_t frame;
        if (!djlink_mp3_frame_parse(header, &frame) || frame.bytes > file_bytes - cursor) return false;
        if (!physical_frames) {
            rate = frame.rate;
            channels = frame.channels;
            uint8_t marker[4];
            if (!read_at(context, cursor + frame.main_offset, marker, sizeof(marker))) return false;
            metadata_frames = !memcmp(marker, "Xing", 4) || !memcmp(marker, "Info", 4);
            if (frame.bytes >= 40) {
                if (!read_at(context, cursor + 36, marker, sizeof(marker)) || !memcmp(marker, "VBRI", 4)) return false;
            }
            audio_start = cursor + (metadata_frames ? frame.bytes : 0);
        }
        if (frame.rate != rate || frame.channels != channels) return false;
        uint32_t logical_frame = physical_frames > metadata_frames ? physical_frames - metadata_frames : 0;
        for (unsigned origin = 0; origin < 2; origin++) {
            while (valid[origin] && matched[origin] < DJLINK_MP3_PVBR_ENTRIES) {
                unsigned entry = matched[origin];
                uint64_t requested = (uint64_t)origins[origin] + offsets[entry];
                if (requested < cursor || requested >= file_bytes) { valid[origin] = false; break; }
                if (requested != cursor) break;
                if (origin) result->offsets[entry] = logical_frame;
                else result->frame_numbers[entry] = logical_frame;
                matched[origin]++;
            }
        }
        physical_frames++;
        if (physical_frames > DJLINK_MP3_INDEX_MAX_FRAMES + metadata_frames) return false;
        cursor += frame.bytes;
    }
    valid[0] = valid[0] && matched[0] == DJLINK_MP3_PVBR_ENTRIES;
    valid[1] = valid[1] && matched[1] == DJLINK_MP3_PVBR_ENTRIES;
    if (valid[0] == valid[1] || physical_frames <= metadata_frames) {
        memset(result, 0, sizeof(*result));
        return false;
    }
    unsigned origin = valid[1] ? 1 : 0;
    if (origin) memcpy(result->frame_numbers, result->offsets, sizeof(result->frame_numbers));
    for (unsigned entry = 0; entry < DJLINK_MP3_PVBR_ENTRIES; entry++) result->offsets[entry] = origins[origin] + offsets[entry];
    result->rate = rate;
    result->channels = channels;
    result->frames = physical_frames - metadata_frames;
    result->metadata_frames = metadata_frames;
    result->start = audio_start;
    result->end = cursor;
    return true;
}

bool djlink_mp3_pvbr_anchor(const djlink_mp3_pvbr_t *index, uint32_t target_frame,
    uint32_t *frame, uint32_t *offset)
{
    if (!index || !frame || !offset || !index->frames || target_frame >= index->frames) return false;
    uint32_t limit = target_frame > DJLINK_MP3_PREROLL_FRAMES ? target_frame - DJLINK_MP3_PREROLL_FRAMES : 0;
    *frame = 0;
    *offset = index->start;
    for (unsigned entry = 0; entry < DJLINK_MP3_PVBR_ENTRIES; entry++) {
        uint32_t candidate = index->frame_numbers[entry];
        if (candidate > limit) break;
        if (candidate && candidate >= *frame) {
            *frame = candidate;
            *offset = index->offsets[entry];
        }
    }
    return true;
}
