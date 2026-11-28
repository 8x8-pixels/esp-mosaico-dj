#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DJLINK_MP3_INDEX_HEADER 64U
#define DJLINK_MP3_INDEX_MAX_FRAMES 262144U
#define DJLINK_MP3_PREROLL_FRAMES 32U

typedef struct {
    unsigned rate, channels, bytes, main_offset;
} djlink_mp3_frame_t;

typedef struct {
    const uint8_t *offsets;
    uint32_t file_crc, rate, channels, frames, start, end;
} djlink_mp3_index_t;

typedef struct {
    const char *reason;
    uint32_t expected, actual;
} djlink_mp3_index_diagnostic_t;

uint32_t djlink_mp3_crc32(uint32_t crc, const void *data, size_t bytes);
bool djlink_mp3_frame_parse(const uint8_t *header, djlink_mp3_frame_t *frame);
bool djlink_mp3_index_parse(const uint8_t *data, size_t bytes, uint32_t file_bytes, djlink_mp3_index_t *index);
bool djlink_mp3_index_parse_checked(const uint8_t *data, size_t bytes, uint32_t file_bytes,
    djlink_mp3_index_t *index, djlink_mp3_index_diagnostic_t *diagnostic);
uint32_t djlink_mp3_index_offset(const djlink_mp3_index_t *index, unsigned frame);
uint32_t djlink_mp3_index_duration(const djlink_mp3_index_t *index);
uint32_t djlink_mp3_index_target_frame(const djlink_mp3_index_t *index, uint32_t target);
