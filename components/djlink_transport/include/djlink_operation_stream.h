#pragma once
#include "djlink_recapture.h"
#include <stdatomic.h>
typedef struct { uint32_t parent;uint16_t reason;uint8_t stage; } djlink_operation_command_t;
/* Commands: loader -> Audio. Events: Audio -> link owner. Both bounded SPSC.
 * View fields are Audio-owned; callers must serialize their snapshot copy. */
typedef struct {
    djlink_operation_command_t commands[8];
    djlink_operation_event_t events[8];
    atomic_uint command_write,command_read,event_write,event_read;
    atomic_bool lost;
    atomic_uint desired_serial,desired_parent,desired_scratch;
    djlink_operation_view_t view;
    uint32_t active_parent,scratch_parent;
    uint32_t reset_serial,intent_parent,intent_token;
} djlink_operation_stream_t;
void djlink_operation_stream_init(djlink_operation_stream_t *);
bool djlink_operation_stream_command(djlink_operation_stream_t *,djlink_operation_command_t);
/* Audio owner, under view snapshot lock. COMPLETE waits for a stable block. */
void djlink_operation_stream_tick(djlink_operation_stream_t *,uint32_t epoch,uint64_t reference,
    uint64_t output_frame,bool stable);
bool djlink_operation_stream_pop(djlink_operation_stream_t *,djlink_operation_event_t *);
/* Audio owner only, after two-way baseline agreement. */
bool djlink_operation_stream_reset(djlink_operation_stream_t *,uint32_t current,bool quiet);

/* Value-only context path, used by the production Audio adapter. The low-level
 * tick entry remains available for queue tests. Caller serializes snapshots. */
typedef struct { uint32_t source,epoch;uint64_t gate; } djlink_operation_context_t;
typedef struct {
    djlink_operation_context_t context;
    uint64_t reference_us,output_frame;
    bool valid;
} djlink_operation_evidence_t;
typedef struct {
    uint32_t current_source;
    uint64_t current_gate,reference_us,output_frame;
    djlink_operation_context_t observed;
    djlink_operation_evidence_t phase,rate;
    bool owned;
} djlink_operation_observation_t;
typedef struct { djlink_operation_context_t last; } djlink_operation_context_state_t;
enum { DJLINK_OPERATION_KNOWN=1, DJLINK_OPERATION_COMPLETE_READY=2 };
/* Returns independent context/evidence flags. Unknown context never invents an
 * epoch; historical values are GAP-only and cannot certify a completion. */
unsigned djlink_operation_stream_observe(djlink_operation_stream_t *,djlink_operation_context_state_t *,
    const djlink_operation_observation_t *);
