#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

enum { DJLINK_PCM_TRACE_ACCEPT=1,DJLINK_PCM_TRACE_COMMIT,DJLINK_PCM_TRACE_SUPERSEDED,
    DJLINK_PCM_TRACE_FAILED,DJLINK_PCM_TRACE_REJECT,DJLINK_PCM_TRACE_CANCELLED,
    DJLINK_PCM_TRACE_TARGET,DJLINK_PCM_TRACE_PAUSED,
    DJLINK_PCM_TRACE_BEAT_BASE=16 };
typedef struct {
    uint32_t kind,epoch,id,from,target,result,interest_from,interest_to,batch,outstanding;
    uint32_t dispatch_us,wait_us,prepares,cancelled,miss_blocks,risk;
} djlink_audio_pcm_trace_event_t;
typedef struct {
    djlink_audio_pcm_trace_event_t events[16],active;
    atomic_uint write,read,dropped;
    uint32_t accepted_at,prepare_base,cancel_base,miss_base;
    bool pending,target_seen;
} djlink_audio_pcm_trace_t;
/* Fresh/quiescent only, or static zero initialization. Never reset at LOAD:
 * unread events retain their source epoch. Audio is sole producer/owner. */
void djlink_audio_pcm_trace_init(djlink_audio_pcm_trace_t *trace);
/* Audio producer only: a standalone reservation diagnostic, no pending mutation. */
void djlink_audio_pcm_trace_note(djlink_audio_pcm_trace_t *,djlink_audio_pcm_trace_event_t);
void djlink_audio_pcm_trace_begin(djlink_audio_pcm_trace_t *trace,djlink_audio_pcm_trace_event_t event,
    bool accepted,uint32_t now_us,uint32_t called_us,uint32_t prepares,uint32_t cancelled,uint32_t misses);
void djlink_audio_pcm_trace_finish(djlink_audio_pcm_trace_t *trace,uint32_t kind,uint32_t now_us,
    uint32_t prepares,uint32_t cancelled,uint32_t misses,uint32_t risk);
/* Target exists but playback has not supplied a complete output block yet.
 * Keep the operation open to include a post-seek PICOLA/input shortage. */
void djlink_audio_pcm_trace_target(djlink_audio_pcm_trace_t *trace,uint32_t now_us,
    uint32_t prepares,uint32_t cancelled,uint32_t misses,uint32_t risk);
/* Logger only. FULL drops the new diagnostic, never blocks or overwrites a slot
 * still being read. Unsigned FIFO indices and short elapsed times may wrap. */
bool djlink_audio_pcm_trace_read(djlink_audio_pcm_trace_t *trace,djlink_audio_pcm_trace_event_t *event);
