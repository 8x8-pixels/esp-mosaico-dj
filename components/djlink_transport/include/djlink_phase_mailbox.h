#pragma once
#include "djlink_sync_v3.h"
#include "djlink_recapture.h"
#include <stdatomic.h>
typedef struct { djlink_capture_bind_t bind;uint32_t reason;bool preparation_failed; } djlink_phase_detail_t;

#define DJLINK_PHASE_MAILBOX_GENERATIONS 0x3fffffffu
typedef struct {
    atomic_uint command_state,result_state,gate;
    djlink_sync_v3_t command,result;
    djlink_phase_detail_t command_detail,result_detail,active_detail;
    uint32_t command_generation;
    bool committing; /* Audio owner only. */
} djlink_phase_mailbox_t;
/* Quiescent init only. All subsequent calls are bounded and allocation-free. */
void djlink_phase_mailbox_init(djlink_phase_mailbox_t *);
/* Single control producer; false means busy/closed/invalid, never overwrite. */
bool djlink_phase_mailbox_send(djlink_phase_mailbox_t *,const djlink_sync_v3_t *);
bool djlink_phase_mailbox_send_detail(djlink_phase_mailbox_t *,const djlink_sync_v3_t *,const djlink_phase_detail_t *);
/* Control owner; independent of command slot. Saturation closes permanently. */
bool djlink_phase_mailbox_cancel(djlink_phase_mailbox_t *);
/* Audio owner; stale generation may be returned and must fail begin(). */
bool djlink_phase_mailbox_take(djlink_phase_mailbox_t *,djlink_sync_v3_t *,uint32_t *generation);
bool djlink_phase_mailbox_take_detail(djlink_phase_mailbox_t *,djlink_sync_v3_t *,uint32_t *,djlink_phase_detail_t *);
bool djlink_phase_mailbox_current(const djlink_phase_mailbox_t *,uint32_t generation);
/* Reserve RESULT slot and linearize commit vs cancellation. No PCM change yet. */
bool djlink_phase_mailbox_begin(djlink_phase_mailbox_t *,uint32_t generation);
/* Audio owner: reclaim only this capture's unread progress notification. */
bool djlink_phase_mailbox_begin_capture(djlink_phase_mailbox_t *,uint32_t generation,uint32_t session,uint32_t capture);
/* Audio owner, only after old guard is terminal, before accepting a newer ID.
 * Never steals a slot from the control reader or an in-flight commit. */
bool djlink_phase_mailbox_discard(djlink_phase_mailbox_t *,uint32_t session,uint32_t capture);
/* Audio owner after begin; valid RESULT required. Invalid leaves reservation
 * owned, so caller may correct the record or abort. End never erases a cancel. */
bool djlink_phase_mailbox_finish(djlink_phase_mailbox_t *,const djlink_sync_v3_t *result);
void djlink_phase_mailbox_abort(djlink_phase_mailbox_t *);
/* Single control consumer; keeps terminal result until successful retrieval. */
bool djlink_phase_mailbox_result(djlink_phase_mailbox_t *,djlink_sync_v3_t *);
bool djlink_phase_mailbox_result_detail(djlink_phase_mailbox_t *,djlink_sync_v3_t *,djlink_phase_detail_t *);
/* Audio-only notification of an already terminal guard. No PCM/claim;
 * cancellation of the command gate must not prevent its terminal RESULT. */
bool djlink_phase_mailbox_report(djlink_phase_mailbox_t *,const djlink_sync_v3_t *,const djlink_phase_detail_t *);
