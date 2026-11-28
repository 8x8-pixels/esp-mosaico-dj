#pragma once
#include "djlink_phase_mailbox.h"
#include "djlink_phase_guard.h"
#include "djlink_audio_pcm_cached_engine.h"

/* Audio-owner composition: target PCM staged, old continuation rendered.
 * now/reference are Follower local us.
 * sender is a valid NONE header for this follower, with an unused sequence.
 * No waits/I/O/allocation. False preserves PCM output and never sets APPLIED.
 * Unexpected DSP failure after reset faults engine and marks guard FAILED. */
bool djlink_phase_audio_commit(djlink_phase_mailbox_t *,uint32_t mailbox_generation,
    djlink_phase_guard_t *,djlink_audio_pcm_phase_t *,djlink_audio_pcm_cached_engine_t *,
    int16_t output[DJLINK_PCM_CACHED_BLOCK*2],uint32_t produced,
    uint64_t now_us,uint64_t reference_us,const djlink_sync_v3_t *sender);
