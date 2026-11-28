#pragma once
#include "djlink_audio_pcm_cache.h"
/* Owner-only seams for supply transport. Never called by the worker. */
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_loan_reserved(
    djlink_audio_pcm_cache_t *cache,djlink_audio_pcm_token_t token);
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_complete_loan(
    djlink_audio_pcm_cache_t *cache,djlink_audio_pcm_token_t token,
    bool success,uint32_t frames,bool keep_protection);

/* Single Audio owner. Sync once after completion collection, before queries.
 * Rebind invalidates snapshots. Pin/protection changes do not affect readiness. */
void djlink_audio_pcm_cache_catalog_sync(djlink_audio_pcm_cache_t *cache);
void djlink_audio_pcm_cache_catalog_range(djlink_audio_pcm_cache_t *cache,
    uint32_t first,uint32_t count,uint32_t *ready,uint32_t *occupied);
void djlink_audio_pcm_cache_catalog_main(djlink_audio_pcm_cache_t *cache,
    uint32_t first,uint32_t count,uint32_t *ready,uint32_t *occupied);
