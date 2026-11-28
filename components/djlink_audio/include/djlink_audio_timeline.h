#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DJLINK_AUDIO_Q32 4294967296ULL
#define DJLINK_AUDIO_MAX_CLOCK_CORRECTION_PPB 500000

typedef struct {
    uint32_t output_rate_hz;
    uint32_t source_rate_hz;
    uint32_t native_bpm_milli;
    uint32_t frames_per_beat;
    uint32_t track_frames;
} djlink_audio_config_t;

typedef struct {
    uint32_t session;
    uint32_t generation;
    uint32_t revision;
    uint32_t epoch;
    uint32_t bpm_milli;
    uint64_t position_q32;
    uint64_t cue_q32;
    uint64_t effective_output_frame;
    int32_t sample_clock_correction_ppb;
    bool playing;
    bool synchronized;
} djlink_audio_snapshot_t;

typedef struct {
    djlink_audio_config_t config;
    djlink_audio_snapshot_t snapshot;
    bool initialized;
} djlink_audio_timeline_t;

bool djlink_audio_timeline_init(djlink_audio_timeline_t *timeline,
                                const djlink_audio_config_t *config);
bool djlink_audio_timeline_apply(djlink_audio_timeline_t *timeline,
                                 const djlink_audio_snapshot_t *snapshot);
bool djlink_audio_timeline_position(const djlink_audio_timeline_t *timeline,
                                    uint64_t output_frame, uint64_t *position_q32,
                                    uint64_t *source_frame_q32);
bool djlink_audio_source_frame(const djlink_audio_config_t *config, uint64_t position_q32,
                               uint64_t *source_frame_q32);
bool djlink_audio_frame_at_local_time(uint64_t anchor_local_us, uint64_t anchor_output_frame,
                                      uint64_t target_local_us, uint32_t output_rate_hz,
                                      uint64_t *output_frame);
bool djlink_audio_transition_offset(uint64_t block_first_frame, size_t block_frames,
                                    uint64_t transition_frame, size_t *offset);
int16_t djlink_audio_linear_sample(int16_t first, int16_t second, uint32_t fraction_q32);
