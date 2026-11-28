#pragma once
#include "djlink_audio_pcm_cached_view.h"
#include "djlink_audio_pcm_supply.h"
#include "djlink_audio_scratch_envelope.h"

enum { DJLINK_CACHED_BEGIN,DJLINK_CACHED_END,DJLINK_CACHED_PAUSE,DJLINK_CACHED_JUMP,
       DJLINK_CACHED_GO,DJLINK_CACHED_RATE,DJLINK_CACHED_LOOP,DJLINK_CACHED_QUIESCE };
enum { DJLINK_CACHED_OK,DJLINK_CACHED_PENDING,DJLINK_CACHED_MISS,DJLINK_CACHED_STALE,
       DJLINK_CACHED_BUSY,DJLINK_CACHED_ARGUMENT,DJLINK_CACHED_FAULT };
enum { DJLINK_CACHED_OP_NONE,DJLINK_CACHED_OP_PENDING,DJLINK_CACHED_OP_COMMITTED,
       DJLINK_CACHED_OP_FAILED,DJLINK_CACHED_OP_CANCELLED };
enum { DJLINK_CACHED_WAIT_NONE,DJLINK_CACHED_WAIT_PCM,DJLINK_CACHED_WAIT_TARGET,
       DJLINK_CACHED_WAIT_EOF,DJLINK_CACHED_WAIT_QUIESCE,DJLINK_CACHED_WAIT_FAULT,
       DJLINK_CACHED_WAIT_BUDGET };
typedef struct { uint32_t type,id,epoch,argument; } djlink_audio_pcm_cached_command_t;
typedef struct { uint32_t id,epoch,result; } djlink_audio_pcm_cached_reply_t;
typedef struct {
    uint32_t position,fraction,input_position,epoch,op_id,op_state,target,reason,loops,error;
    bool paused,scratching,moving,quiescing,quiesced,retired;
    uint32_t transport_epoch; /* Source-local discontinuity ID; zero disables phase sync. */
} djlink_audio_pcm_cached_status_t;
struct djlink_audio_pcm_prefetch;
typedef struct {
    djlink_audio_pcm_cached_view_t view;
    djlink_audio_pcm_supply_t *supply;
    djlink_audio_picola_stream_t *picola;
    djlink_audio_pcm_cached_command_t command;
    djlink_audio_pcm_cached_reply_t reply;
    atomic_uint command_state,status_sequence,snapshot[12];
    atomic_int speed;
    uint32_t last_submitted; /* Single control producer only. */
    /* Audio-owner state. No pointer or descriptor is published in status. */
    uint32_t epoch,origin,rate_ppm,op_id,op_state,target,reason,loops,error,ramp;
    uint32_t transport_epoch;
    int blocked_direction;
    int64_t pending_q16;
    float velocity;
    djlink_audio_scratch_envelope_t envelope[2];
    bool paused,scratching,was_paused,moving,pending,loop,loop_wait,was_starved;
    bool quiescing,quiesced,retired,fault;
    djlink_audio_pcm_completion_t completed[4]; /* One dequeue per render, for Step 5. */
    uint32_t completed_count;
    struct djlink_audio_pcm_prefetch *prefetch; /* Optional; audio owner only. */
} djlink_audio_pcm_cached_engine_t;

/* Quiescent only; cache/supply are already bound, PICOLA is external stereo state.
 * No PCM allocation or decoder; request generation requires explicit attach. */
bool djlink_audio_pcm_cached_engine_init(djlink_audio_pcm_cached_engine_t *engine,
    djlink_audio_pcm_cache_t *cache,djlink_audio_pcm_supply_t *supply,
    djlink_audio_picola_stream_t *picola,bool paused,bool loop);
/* One control producer; no ID reuse. Reply PENDING means latest target accepted;
 * completion is reported by status.op_id/op_state, not a second mailbox reply. */
bool djlink_audio_pcm_cached_engine_submit(djlink_audio_pcm_cached_engine_t *engine,djlink_audio_pcm_cached_command_t command);
bool djlink_audio_pcm_cached_engine_reply(djlink_audio_pcm_cached_engine_t *engine,djlink_audio_pcm_cached_reply_t *reply);
bool djlink_audio_pcm_cached_engine_cancel(djlink_audio_pcm_cached_engine_t *engine,uint32_t id);
bool djlink_audio_pcm_cached_engine_speed(djlink_audio_pcm_cached_engine_t *engine,int permille);
/* Audio owner before render: mirror external Pause without bypassing epoch.
 * Publication occurs with the following render's position/rate snapshot. */
void djlink_audio_pcm_cached_engine_observe_pause(djlink_audio_pcm_cached_engine_t *,bool paused);
bool djlink_audio_pcm_cached_engine_status(const djlink_audio_pcm_cached_engine_t *engine,djlink_audio_pcm_cached_status_t *status);
/* Audio owner, 1..256 frames. Claims command BEFORE collect/target commit.
 * Collects at most four, ends every borrow, and returns zero-filled remainder.
 * produced is source output count (scratch includes its de-click envelope). */
bool djlink_audio_pcm_cached_engine_render(djlink_audio_pcm_cached_engine_t *engine,
    int16_t *output,uint32_t frames,uint32_t *produced);
/* With an attached scheduler, caller supplies monotonic time. The legacy render
 * entry rejects attached schedulers instead of inventing wall-clock time. */
bool djlink_audio_pcm_cached_engine_render_at(djlink_audio_pcm_cached_engine_t *engine,
    int16_t *output,uint32_t frames,uint32_t *produced,uint64_t now_us);
/* Quiescent owner only, idle mailbox/no loans or pins. A non-NULL scheduler
 * must be freshly initialized for this source. NULL detaches under same rules. */
bool djlink_audio_pcm_cached_engine_attach_prefetch(djlink_audio_pcm_cached_engine_t *engine,
    struct djlink_audio_pcm_prefetch *prefetch);
/* Audio owner, between view blocks, idle mailbox. Same GO target/interest
 * contract as a command; PENDING is accepted, with no PCM pointer or allocation. */
/* Audio-owner JUMP preserves pause; unique execution ID, idle mailbox. */
bool djlink_audio_pcm_cached_engine_jump(djlink_audio_pcm_cached_engine_t *,uint32_t first,uint32_t id);
bool djlink_audio_pcm_cached_engine_go(djlink_audio_pcm_cached_engine_t *engine,uint32_t first);
/* After QUIESCE reply consumed AND supply stopped/drained. Rejects without
 * resetting engine/PICOLA on failure. Success invalidates future rendering. */
bool djlink_audio_pcm_cached_engine_retire(djlink_audio_pcm_cached_engine_t *engine,uint32_t next_epoch);

/* Single-PICOLA phase transaction, one audio owner. Prepare snapshots PCM only;
 * exactly one ordinary render produces the old continuation, then external
 * cancel/deadline claim precedes commit/reset. No pins survive prepare.
 * Normal rejection preserves the old engine/output; an unexpected DSP failure
 * after reset restores old output and faults the engine (no state rollback). */
enum { DJLINK_PCM_PHASE_INPUT_FRAMES=DJLINK_AUDIO_PICOLA_WINDOW+2*DJLINK_PCM_CACHED_BLOCK };
typedef struct {
    djlink_audio_pcm_cached_view_t view;
    djlink_audio_picola_stream_t *picola; /* Borrowed active identity, never another DSP. */
    djlink_audio_pcm_cached_engine_t *engine;
    uint32_t epoch,origin,loops,op_id,rate,last_submitted,sequence,ticket,target,new_rate,transport_epoch;
    uint32_t input_frames;
    int16_t output[DJLINK_PCM_CACHED_BLOCK*2]; /* Old, not previously played, output block. */
    int16_t pcm[DJLINK_PCM_PHASE_INPUT_FRAMES*2];
    bool ready;
} djlink_audio_pcm_phase_t;
/* Init may run on lifecycle control while audio runs; never reads active DSP. */
bool djlink_audio_pcm_phase_init(djlink_audio_pcm_phase_t *,djlink_audio_picola_stream_t *active);
bool djlink_audio_pcm_phase_prepare(djlink_audio_pcm_phase_t *,djlink_audio_pcm_cached_engine_t *,
    uint32_t ticket,uint32_t target,uint32_t base_rate_ppm);
void djlink_audio_pcm_phase_abort(djlink_audio_pcm_phase_t *);
/* old_output must be the disjoint, writable ordinary block from this engine.
 * False consumes ready and preserves old_output; normal rejection also
 * preserves engine. See fault-after-reset contract above. */
bool djlink_audio_pcm_phase_commit(djlink_audio_pcm_phase_t *,djlink_audio_pcm_cached_engine_t *,
    uint32_t ticket,int16_t old_output[DJLINK_PCM_CACHED_BLOCK*2],uint32_t produced);
