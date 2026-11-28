#pragma once
#include "djlink_audio_phase_block.h"
#include "djlink_phase_mailbox.h"

typedef struct {
    bool after,local_operation;
    uint64_t now_us;
    djlink_audio_pcm_cached_engine_t *engine;
    djlink_audio_pcm_phase_t *candidate;
    const djlink_audio_phase_grid_t *grid;
    djlink_audio_phase_block_t *block;
    int16_t *output;
} djlink_audio_phase_frame_t;
/* PRE returns pending; POST returns committed. Audio owner only, bounded,
 * no allocation/I/O/waits. Registration is boot-only, before audio starts. */
typedef bool (*djlink_audio_phase_hook_t)(void *,const djlink_audio_phase_frame_t *);
bool djlink_audio_output_phase_register(djlink_audio_phase_hook_t,void *,djlink_phase_mailbox_t *);
#include "djlink_audio_phase_control.h"
