#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

typedef struct {
    atomic_uint gate, request;
    unsigned generation; // audio owner only
} djlink_audio_hotcue_repeat_t;
void djlink_audio_hotcue_repeat_open(djlink_audio_hotcue_repeat_t *state, unsigned slot);
void djlink_audio_hotcue_repeat_close(djlink_audio_hotcue_repeat_t *state);
bool djlink_audio_hotcue_repeat_request(djlink_audio_hotcue_repeat_t *state, unsigned slot);
bool djlink_audio_hotcue_repeat_take(djlink_audio_hotcue_repeat_t *state);

#define DJLINK_AUDIO_HOTCUE_SLOTS 8U
#define DJLINK_AUDIO_HOTCUE_PREPARE_FRAMES 24000U

/* Metadata conversion; PCM preparation lives exclusively in the chunk pool. */
bool djlink_audio_hotcue_import_position(uint32_t time_ms,unsigned rate,unsigned metadata_frames,
    uint32_t duration,uint32_t *position);
