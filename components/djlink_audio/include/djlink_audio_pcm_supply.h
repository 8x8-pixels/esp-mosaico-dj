#pragma once
#include "djlink_audio_pcm_cache.h"
#include <stdatomic.h>

enum { DJLINK_PCM_SUPPLY_CAPACITY=16, DJLINK_PCM_SUPPLY_QUANTUM=4096 };
typedef enum {
    DJLINK_PCM_SUPPLY_OK, DJLINK_PCM_SUPPLY_CANCELLED, DJLINK_PCM_SUPPLY_IO_ERROR,
    DJLINK_PCM_SUPPLY_DECODE_ERROR, DJLINK_PCM_SUPPLY_PROTOCOL_ERROR
} djlink_audio_pcm_supply_result_t;
typedef struct {
    uint32_t epoch,lease,request_id,page_id,chunk,interest_revision,batch_id,flags;
} djlink_audio_pcm_request_t;
typedef struct {
    uint32_t epoch,lease,request_id,page_id,result,valid_frames,next_frame,interest_revision;
} djlink_audio_pcm_completion_t;
typedef struct {
    atomic_uint write,read;
    uint32_t slots[DJLINK_PCM_SUPPLY_CAPACITY][8];
} djlink_audio_pcm_supply_fifo_t;
typedef struct {
    void *context;
    /* One private context, not a decoder per page. prepare may own resources
     * even on failure; close must clean them and be safe on an empty context. */
    djlink_audio_pcm_supply_result_t (*prepare)(void *context,uint32_t first);
    djlink_audio_pcm_supply_result_t (*copy)(void *context,int16_t *pcm,uint32_t frames);
    bool (*close)(void *context); /* False retains cleanup responsibility; no stop ACK. */
} djlink_audio_pcm_source_ops_t;
enum { DJLINK_PCM_SUPPLY_IDLE, DJLINK_PCM_SUPPLY_WORK, DJLINK_PCM_SUPPLY_RETURNED,
       DJLINK_PCM_SUPPLY_BLOCKED, DJLINK_PCM_SUPPLY_STOPPED,
       DJLINK_PCM_SUPPLY_CLOSE_FAILED, DJLINK_PCM_SUPPLY_FAULT };
enum { DJLINK_PCM_WORKER_IDLE, DJLINK_PCM_WORKER_PREPARE,
       DJLINK_PCM_WORKER_COPY, DJLINK_PCM_WORKER_RETURN };
typedef struct {
    djlink_audio_pcm_supply_fifo_t requests,completions;
    /* Immutable through worker stop; worker never accesses cache descriptors. */
    djlink_audio_pcm_binding_t bindings[3];
    uint32_t epoch,duration,page_count;
    atomic_uint interest_revision,quiesced,stop_requested,stop_ack,protocol_fault;
    uint32_t outstanding; /* Audio owner: submitted minus matching completions. */
    /* Worker-private fields below. Read only after stop ACK / at quiescence. */
    djlink_audio_pcm_request_t current;
    djlink_audio_pcm_completion_t returning;
    uint32_t phase,copied,count,next_frame;
    bool opened,position_valid,stop_closed;
} djlink_audio_pcm_supply_t;

/* Fresh/quiescent only. Must not erase live queues or replace callback context.
 * A new source needs a new cache epoch after retirement and a quiescent init. */
bool djlink_audio_pcm_supply_init(djlink_audio_pcm_supply_t *supply,
    const djlink_audio_pcm_cache_t *cache,uint32_t interest);
/* Audio owner. Monotonic revision, latest-wins; never edits queued payloads. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_supply_set_interest(
    djlink_audio_pcm_supply_t *supply,uint32_t interest);
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_submit(djlink_audio_pcm_cache_t *cache,
    djlink_audio_pcm_supply_t *supply,djlink_audio_pcm_token_t token,
    uint32_t interest,uint32_t batch,uint32_t flags);
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_collect(djlink_audio_pcm_cache_t *cache,
    djlink_audio_pcm_supply_t *supply,uint32_t limit,uint32_t *collected);
/* Owner report of the same bounded dequeue. Inspect only on OK; FAULT may have
 * untrusted payloads. No second collect is needed by engine/scheduler. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_collect_results(djlink_audio_pcm_cache_t *cache,
    djlink_audio_pcm_supply_t *supply,uint32_t limit,uint32_t *collected,
    djlink_audio_pcm_completion_t results[4]);
/* Audio owner, after ending borrows/aborting unsent reservations. Success stops
 * all future submits but keeps collect available. This is the audio-side ACK. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_supply_quiesce(
    const djlink_audio_pcm_cache_t *cache,djlink_audio_pcm_supply_t *supply);
/* Control only, AFTER quiesce. Same stop ID is idempotent; other ID is BUSY.
 * Timeout belongs to caller: retain source/pages and continue draining. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_supply_request_stop(
    djlink_audio_pcm_supply_t *supply,uint32_t stop_id);
bool djlink_audio_pcm_supply_stopped(const djlink_audio_pcm_supply_t *supply,uint32_t stop_id);
/* Worker only. At most one callback OR one return per call; no spin/wait/heap.
 * ops/context remains the same until stop ACK. Each copy finishes synchronously
 * and relinquishes the destination pointer before returning. */
int djlink_audio_pcm_supply_step(djlink_audio_pcm_supply_t *supply,
    const djlink_audio_pcm_source_ops_t *ops,uint32_t quantum);
/* Audio/quiescent lifecycle. Worker ACK alone is insufficient: queues,
 * outstanding, reservations and pins must all be drained. Does not resume supply. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_retire(djlink_audio_pcm_cache_t *cache,
    djlink_audio_pcm_supply_t *supply,uint32_t next_epoch);
