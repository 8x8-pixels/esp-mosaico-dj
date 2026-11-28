#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "djlink_phase_guard.h"

enum { DJLINK_OP_NONE, DJLINK_OP_SYNC, DJLINK_OP_PLAY, DJLINK_OP_SCRATCH,
    DJLINK_OP_SEEK, DJLINK_OP_HOTCUE, DJLINK_OP_PAUSE, DJLINK_OP_LOAD,
    DJLINK_OP_ENGINE, DJLINK_OP_ROLE, DJLINK_OP_OTHER, DJLINK_OP_BEAT_JUMP };
enum { DJLINK_OP_NO_STAGE, DJLINK_OP_BEGIN, DJLINK_OP_COMPLETE, DJLINK_OP_ABORT };
typedef struct {
    uint32_t sequence,parent,epoch;
    uint16_t reason;
    uint8_t stage;
    uint64_t reference_us,output_frame;
} djlink_operation_event_t;
bool djlink_operation_valid(const djlink_operation_event_t *);
bool djlink_operation_equal(const djlink_operation_event_t *,const djlink_operation_event_t *);
/* Single-owner retained journal. Cross-task SPSC publication belongs to the
 * production adapter, not this non-concurrent value container. */
typedef struct {
    djlink_operation_event_t events[8];
    uint32_t current,acknowledged;
    unsigned head,count;
    bool gap,exhausted;
} djlink_operation_journal_t;
bool djlink_operation_append(djlink_operation_journal_t *,djlink_operation_event_t *);
bool djlink_operation_front(const djlink_operation_journal_t *,djlink_operation_event_t *);
bool djlink_operation_ack(djlink_operation_journal_t *,uint32_t sequence);
bool djlink_operation_baseline(djlink_operation_journal_t *,uint32_t current,bool both_quiet,bool peer_agreed);

typedef struct { uint32_t current,barrier,epoch;bool active,scratch,gap;uint32_t intent_token,intent_sequence; } djlink_operation_view_t;
typedef struct { uint32_t sequence[2],barrier[2]; } djlink_capture_bind_t;
typedef struct {
    uint32_t seen,parent,begin,reason,scratch_parent,scratch_begin,blocked,highest_parent;
    djlink_operation_event_t last;
    bool gap;
} djlink_operation_tracker_t;
enum { DJLINK_RECAP_IDLE, DJLINK_RECAP_WAIT, DJLINK_RECAP_PREPARING, DJLINK_RECAP_RUNNING };
typedef struct {
    djlink_operation_tracker_t deck[2];
    djlink_operation_view_t view[2];
    djlink_capture_bind_t bind;
    uint32_t session,highest,id,reason,state,result_state;
    uint64_t deadline_us;
    bool pending,cancel,exhausted;
} djlink_recapture_t;
typedef struct { uint32_t id,reason;djlink_capture_bind_t bind;uint64_t deadline_us; } djlink_capture_grant_t;
void djlink_recapture_reset(djlink_recapture_t *,uint32_t session);
/* Baseline requires adapter's two-way acknowledgement; it never creates a
 * movement right. A fresh explicit SYNC may be queued separately. */
bool djlink_recapture_baseline(djlink_recapture_t *,unsigned deck,uint32_t sequence,bool agreed);
void djlink_recapture_view(djlink_recapture_t *,unsigned deck,djlink_operation_view_t);
bool djlink_recapture_event(djlink_recapture_t *,unsigned deck,const djlink_operation_event_t *);
void djlink_recapture_sync(djlink_recapture_t *);
void djlink_recapture_invalidate(djlink_recapture_t *);
bool djlink_recapture_step(djlink_recapture_t *,uint64_t follower_now,bool eligible,djlink_capture_grant_t *);
bool djlink_recapture_result(djlink_recapture_t *,uint32_t id,uint32_t state);
bool djlink_capture_bind_equal(const djlink_capture_bind_t *,const djlink_capture_bind_t *);
/* Reusable per-capture guard: monotonic accepted IDs survive rebind. */
typedef struct {
    djlink_phase_guard_t phase;
    djlink_capture_bind_t bind;
    uint32_t session,highest;
} djlink_recapture_guard_t;
bool djlink_recapture_guard_open(djlink_recapture_guard_t *,const djlink_capture_grant_t *,
    uint32_t session,uint32_t generation,uint32_t token,uint32_t epoch);
unsigned djlink_recapture_guard_receive(djlink_recapture_guard_t *,const djlink_sync_v3_t *,
    const djlink_capture_bind_t *packet_bind,const djlink_capture_bind_t *latest,uint64_t now);
bool djlink_recapture_guard_commit(djlink_recapture_guard_t *,const djlink_capture_bind_t *latest,
    uint32_t revision,uint32_t epoch,uint64_t now,uint64_t reference,uint32_t frame,uint32_t post_epoch);
void djlink_recapture_guard_cancel(djlink_recapture_guard_t *);
