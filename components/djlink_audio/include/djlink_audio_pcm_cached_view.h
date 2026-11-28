#pragma once
#include "djlink_audio_pcm_cache.h"
#include "djlink_audio_picola_stream.h"

enum { DJLINK_PCM_CACHED_BLOCK=256, DJLINK_PCM_CACHED_LOOKUPS=8 };
typedef struct {
    djlink_audio_pcm_cache_t *cache;
    djlink_audio_pcm_span_t spans[2];
    uint32_t first[2],epoch,position;
    uint16_t fraction,picola_calls,process_limit;
    uint8_t lookups;
    bool active,starved,budget_exhausted;
} djlink_audio_pcm_cached_view_t;

bool djlink_audio_pcm_cached_view_init(djlink_audio_pcm_cached_view_t *view,djlink_audio_pcm_cache_t *cache);
bool djlink_audio_pcm_cached_view_begin(djlink_audio_pcm_cached_view_t *view);
/* Owner-only block finish retaining the current page, and explicit idle release. */
bool djlink_audio_pcm_cached_view_keep(djlink_audio_pcm_cached_view_t *view);
bool djlink_audio_pcm_cached_view_release(djlink_audio_pcm_cached_view_t *view);
bool djlink_audio_pcm_cached_view_end(djlink_audio_pcm_cached_view_t *view);
/* Transactional cursor change; failure may change cached spans, never cursor.
 * Interpolation requires frame+1 even at zero fraction, as scratch needs it. */
bool djlink_audio_pcm_cached_view_seek(djlink_audio_pcm_cached_view_t *view,
    uint32_t frame,uint16_t fraction,bool interpolation);
bool djlink_audio_pcm_cached_view_sample(djlink_audio_pcm_cached_view_t *view,int16_t pair[2]);
/* Synchronously copies input into PICOLA/output while pages are pinned. Output
 * is zero-filled beyond produced. Caller must end or keep the block on every exit. */
bool djlink_audio_pcm_cached_view_process(djlink_audio_pcm_cached_view_t *view,
    djlink_audio_picola_stream_t *picola,int16_t *output,uint32_t frames,
    uint32_t *produced,bool *done);
