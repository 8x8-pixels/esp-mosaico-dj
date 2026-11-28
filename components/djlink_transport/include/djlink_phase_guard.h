#pragma once
#include "djlink_sync_v3.h"
enum { DJLINK_PHASE_REJECT, DJLINK_PHASE_ACCEPT, DJLINK_PHASE_UPDATE,
       DJLINK_PHASE_DUPLICATE, DJLINK_PHASE_ACK };
typedef struct {
    uint32_t session,generation,token,epoch,state;
    djlink_sync_v3_context_t context;
    djlink_sync_v3_phase_t phase;
    uint64_t capture_deadline_us,applied_us,reference_us;
    uint32_t source_frame,post_epoch;
} djlink_phase_guard_t;
/* Single owner only; this is not the control/audio concurrent mailbox.
 * Rebind only for a genuinely new local SYNC token/session, never on retransmit. */
bool djlink_phase_guard_init(djlink_phase_guard_t *,uint32_t session,uint32_t generation,
    uint32_t token,uint32_t epoch,uint64_t capture_deadline_us);
unsigned djlink_phase_guard_receive(djlink_phase_guard_t *,const djlink_sync_v3_t *,uint64_t now_us);
void djlink_phase_guard_cancel(djlink_phase_guard_t *);
bool djlink_phase_guard_commit(djlink_phase_guard_t *,uint32_t revision,uint32_t current_epoch,
    uint64_t now_us,uint64_t reference_us,uint32_t source_frame,uint32_t post_epoch);
