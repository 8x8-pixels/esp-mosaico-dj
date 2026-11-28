#pragma once
#include "djlink_audio_pcm_cached_engine.h"

typedef struct { uint32_t prepare_us,decode_page_us,margin_us; } djlink_audio_pcm_prefetch_config_t;
enum { DJLINK_PREFETCH_NONE,DJLINK_PREFETCH_MAIN,DJLINK_PREFETCH_CUE,
       DJLINK_PREFETCH_LOOP,DJLINK_PREFETCH_HISTORY,DJLINK_PREFETCH_PREVIEW };
enum { DJLINK_PREFETCH_DEADLINE=1,DJLINK_PREFETCH_CAPACITY=2,DJLINK_PREFETCH_THROUGHPUT=4,
       DJLINK_PREFETCH_FIFO=8,DJLINK_PREFETCH_FAILURE=16 };
typedef struct { uint32_t chunk,failures;uint64_t retry_tick; } djlink_audio_pcm_retry_t;
typedef struct djlink_audio_pcm_prefetch {
    djlink_audio_pcm_hint_t hints[8];
    djlink_audio_pcm_retry_t errors[8];
    uint32_t cues[8],requests[8];
    uint32_t cue_first_chunk[8],cue_chunk_count[8];
    djlink_audio_pcm_prefetch_config_t config;
    uint32_t epoch,duration,interest,op_id,cue_mask,cue_cursor;
    uint32_t batch_first,batch_count,batch_cursor,batch_id,kind,setup_us;
    uint32_t decoder_next,risk,sent,hint_count,lead_pages,last_result;
    uint64_t tick,last_us,started_us,needed_deadline_us,needed_eta_us;
    uint32_t preview_first,preview_count,preview_hint;
    uint64_t preview_deadline_us;
    int direction;
    bool decoder_known,batch_started,failure_capacity,cues_dirty,protection_valid;
    uint32_t cue_ready_mask,cue_admitted_mask,urgent_slot; /* slot1..8, zero means none. */
} djlink_audio_pcm_prefetch_t;

/* Fresh/quiescent only. NULL config uses the conservative initial model:
 * prepare225ms, decode50ms/page, margin125ms. Model, not a device guarantee. */
bool djlink_audio_pcm_prefetch_init(djlink_audio_pcm_prefetch_t *prefetch,
    const djlink_audio_pcm_cache_t *cache,const djlink_audio_pcm_prefetch_config_t *config);
/* Audio owner, between blocks. Caller controls ready/prepared UI separately;
 * hints never claim that missing Cue PCM is ready. mask uses slots0..7. */
bool djlink_audio_pcm_prefetch_set_cues(djlink_audio_pcm_prefetch_t *prefetch,
    const uint32_t positions[8],uint32_t mask);
/* Called once by render_at after collect, before commit/read. No collect here.
 * At most2 reservations/submits, dirty-slot readiness updates, indexed range queries and at most one capacity pass. */
bool djlink_audio_pcm_prefetch_step(djlink_audio_pcm_prefetch_t *prefetch,
    djlink_audio_pcm_cached_engine_t *engine,uint64_t now_us);
/* Audio owner, bounded metadata only; preserve a useful active batch. */
bool djlink_audio_pcm_prefetch_retarget(djlink_audio_pcm_prefetch_t *,djlink_audio_pcm_cached_engine_t *,uint32_t target);
void djlink_audio_pcm_prefetch_preview(djlink_audio_pcm_prefetch_t *,uint32_t target,bool enabled,uint64_t deadline_us);
bool djlink_audio_pcm_prefetch_retry_pending(const djlink_audio_pcm_prefetch_t *prefetch,uint32_t chunk);
