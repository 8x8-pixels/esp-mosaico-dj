#pragma once
#include "djlink_audio_phase_hook.h"
#include "djlink_phase_guard.h"
typedef struct {
    djlink_phase_mailbox_t mailbox;
    union { djlink_phase_guard_t guard;djlink_recapture_guard_t recapture; };
    djlink_phase_detail_t detail;
    atomic_uint context_serial,latest_sequence[2],latest_barrier[2];
    uint32_t mailbox_generation,source_epoch,highest_generation,highest_token,sequence;
    bool staged,report;
} djlink_phase_driver_t;
void djlink_phase_driver_init(djlink_phase_driver_t *);
void djlink_phase_driver_context(djlink_phase_driver_t *,const djlink_capture_bind_t *);
bool djlink_phase_driver_render(void *,const djlink_audio_phase_frame_t *);
