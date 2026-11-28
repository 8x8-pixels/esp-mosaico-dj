#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Audio-owner only. No allocation, I/O, atomics or worker in this layer.
 * External PCM remains bound through quiescent rebind. Step 2 owns transport. */
enum { DJLINK_PCM_CACHE_FRAMES=8192, DJLINK_PCM_CACHE_PAGES=96,
       DJLINK_PCM_CACHE_PINS=4, DJLINK_PCM_CACHE_HINTS=8 };
typedef enum {
    DJLINK_PCM_CACHE_OK, DJLINK_PCM_CACHE_HIT, DJLINK_PCM_CACHE_PENDING,
    DJLINK_PCM_CACHE_MISS, DJLINK_PCM_CACHE_FULL, DJLINK_PCM_CACHE_BUSY,
    DJLINK_PCM_CACHE_STALE, DJLINK_PCM_CACHE_BAD_TOKEN, DJLINK_PCM_CACHE_LIMIT,
    DJLINK_PCM_CACHE_FAULT
} djlink_audio_pcm_cache_result_t;
enum { DJLINK_PCM_PAGE_FREE, DJLINK_PCM_PAGE_RESERVED, DJLINK_PCM_PAGE_LOANED,
       DJLINK_PCM_PAGE_READY };
enum { DJLINK_PCM_PROTECT_CUE=1, DJLINK_PCM_PROTECT_ACTIVE=2 };
typedef struct { int16_t *pcm; uint32_t pages; } djlink_audio_pcm_binding_t;
typedef struct { uint32_t epoch,lease,request_id,page_id; } djlink_audio_pcm_token_t;
typedef struct { djlink_audio_pcm_token_t page; uint32_t id; } djlink_audio_pcm_pin_token_t;
typedef struct {
    const int16_t *pcm; /* First frame. Advance by direction*2 int16 samples. */
    uint32_t frames;
    int direction;
    djlink_audio_pcm_pin_token_t token;
} djlink_audio_pcm_span_t;
typedef struct {
    uint32_t epoch,chunk,lease,state_pins,valid_frames,lru_rank,protect_mask,request_id;
} djlink_audio_pcm_page_t;
typedef struct {
    uint32_t epoch,interest_revision,first_chunk,chunk_count;
    int32_t direction;
    uint32_t priority; /* CUE or ACTIVE. Overlapping hints combine protection. */
    uint64_t deadline_us; /* Scheduler-owned; cache only applies protection. */
} djlink_audio_pcm_hint_t;
typedef struct {
    djlink_audio_pcm_page_t pages[DJLINK_PCM_CACHE_PAGES];
    djlink_audio_pcm_binding_t bindings[3];
    djlink_audio_pcm_pin_token_t pins[DJLINK_PCM_CACHE_PINS];
    uint32_t epoch,duration,page_count,last_request_id,next_pin_id;
    uint32_t catalog_dirty[3]; /* Owner-only slot bitmap; consumer retains previous slot/chunk mapping. */
    uint32_t catalog_slots[DJLINK_PCM_CACHE_PAGES]; /* packed chunk*4 + state */
    uint8_t catalog_order[DJLINK_PCM_CACHE_PAGES]; /* sorted occupied slot IDs */
    uint32_t catalog_count,catalog_epoch;
    uint32_t catalog_base,catalog_length,catalog_ready,catalog_occupied;
    uint32_t catalog_reads,catalog_queries,catalog_rebuilds; /* bounded-work verification */
    bool protection_dirty; /* Audio owner; clear only after ACTIVE and Cue protection. */
} djlink_audio_pcm_cache_t;

/* Fresh/quiescent object only. Invalid arguments leave it unchanged.
 * Bindings may be empty; total pages must be 1..96 and ranges must not overlap. */
bool djlink_audio_pcm_cache_init(djlink_audio_pcm_cache_t *cache,
    const djlink_audio_pcm_binding_t bindings[3],uint32_t epoch,uint32_t duration);
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_reserve(djlink_audio_pcm_cache_t *cache,
    uint32_t chunk,uint32_t request_id,djlink_audio_pcm_token_t *token);
/* Owner's short-lived eviction exclusion, not another PCM borrow. READY pages
 * in [guard_first,guard_first+guard_count) cannot become victims in this call. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_reserve_guarded(djlink_audio_pcm_cache_t *cache,
    uint32_t chunk,uint32_t request_id,uint32_t guard_first,uint32_t guard_count,
    djlink_audio_pcm_token_t *token);
/* Same operation, reports a replaced READY chunk; UINT32_MAX means none.
 * Lets the owner invalidate Cue readiness in the very same block. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_reserve_guarded_report(djlink_audio_pcm_cache_t *cache,
    uint32_t chunk,uint32_t request_id,uint32_t guard_first,uint32_t guard_count,
    djlink_audio_pcm_token_t *token,uint32_t *evicted_chunk);
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_abort_reserved(djlink_audio_pcm_cache_t *cache,
    djlink_audio_pcm_token_t token);
/* Synchronous supplier seam for Step 1. Caller relinquishes the writable pointer
 * before publish. Never use this seam for a worker-owned LOANED page. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_reserved_buffer(djlink_audio_pcm_cache_t *cache,
    djlink_audio_pcm_token_t token,int16_t **pcm,uint32_t *frames);
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_publish_reserved(djlink_audio_pcm_cache_t *cache,
    djlink_audio_pcm_token_t token,uint32_t valid_frames);
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_pin(djlink_audio_pcm_cache_t *cache,
    uint32_t frame,int direction,uint32_t max_frames,djlink_audio_pcm_span_t *span);
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_unpin(djlink_audio_pcm_cache_t *cache,
    djlink_audio_pcm_pin_token_t token);
/* Replaces all soft protection atomically from the owner's perspective. Invalid
 * hints or >24 ACTIVE / >32 CUE pages leave the previous masks unchanged. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_protect(djlink_audio_pcm_cache_t *cache,
    const djlink_audio_pcm_hint_t *hints,uint32_t count);
/* Quiescent cache-only epoch transition. Requires no reservations/loans/pins.
 * Step 2 retirement must ALSO drain transport before calling this helper. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_rebind(djlink_audio_pcm_cache_t *cache,
    uint32_t next_epoch,uint32_t duration);
uint32_t djlink_audio_pcm_cache_state(const djlink_audio_pcm_page_t *page);
uint32_t djlink_audio_pcm_cache_pin_count(const djlink_audio_pcm_page_t *page);
