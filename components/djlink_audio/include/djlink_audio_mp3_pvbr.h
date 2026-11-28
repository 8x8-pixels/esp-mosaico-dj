#pragma once

#include "djlink_audio_mp3_index.h"

#define DJLINK_MP3_PVBR_ENTRIES 400U

typedef bool (*djlink_mp3_read_at_t)(void *context, uint32_t offset, void *data, size_t bytes);

typedef struct {
    uint32_t rate, channels, frames, start, end, metadata_frames;
    uint32_t offsets[DJLINK_MP3_PVBR_ENTRIES];
    uint32_t frame_numbers[DJLINK_MP3_PVBR_ENTRIES];
} djlink_mp3_pvbr_t;

bool djlink_mp3_pvbr_build(djlink_mp3_read_at_t read_at, void *context, uint32_t file_bytes,
    const uint32_t *offsets, djlink_mp3_pvbr_t *result);
bool djlink_mp3_pvbr_anchor(const djlink_mp3_pvbr_t *index, uint32_t target_frame,
    uint32_t *frame, uint32_t *offset);
