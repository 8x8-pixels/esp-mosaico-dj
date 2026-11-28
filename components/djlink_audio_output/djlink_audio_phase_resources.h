#pragma once
#include "djlink_audio_pcm_cached_engine.h"
#include "djlink_audio_phase_seek.h"

typedef struct {
    djlink_audio_pcm_phase_t transaction;
    djlink_audio_phase_grid_t grid;
} djlink_audio_phase_bundle_t;
typedef struct {
    djlink_audio_picola_stream_t *primary; /* The sole PICOLA allocation; phase never swaps it. */
    _Atomic(djlink_audio_phase_bundle_t *) bundle;
} djlink_audio_phase_resources_t;
typedef void *(*djlink_audio_phase_alloc_t)(void *,size_t);
typedef void (*djlink_audio_phase_free_t)(void *,void *);
/* Fresh/quiescent only; caller still owns primary and its guide. */
void djlink_audio_phase_resources_init(djlink_audio_phase_resources_t *,djlink_audio_picola_stream_t *primary);
/* Serialized lifecycle owner. Audio may run while fresh bundle is built.
 * Optional grid must be a validated immutable source view; no scan or DSP access. */
bool djlink_audio_phase_resources_prepare(djlink_audio_phase_resources_t *,djlink_audio_phase_alloc_t,
    djlink_audio_phase_free_t,void *allocator_context,
    const djlink_audio_phase_grid_t *grid);
/* Audio owner: lifetime extends through stop/drain/retire. */
djlink_audio_pcm_phase_t *djlink_audio_phase_resources_candidate(djlink_audio_phase_resources_t *);
const djlink_audio_phase_grid_t *djlink_audio_phase_resources_grid(djlink_audio_phase_resources_t *);
/* Audio owner only. Bind immutable base to current engine source/transport;
 * no metadata lookup or repeated full-grid validation. Failure preserves out. */
bool djlink_audio_phase_resources_snapshot_grid(djlink_audio_phase_resources_t *,
    const djlink_audio_pcm_cached_engine_t *,djlink_audio_phase_grid_t *out);
/* Validate the sole DSP identity; no candidate/primary exchange. */
bool djlink_audio_phase_resources_sync(djlink_audio_phase_resources_t *,djlink_audio_pcm_cached_engine_t *,
    djlink_audio_picola_stream_t **active);
/* Quiescent lifecycle owner, engine already retired. Free PCM staging only;
 * primary PICOLA remains owned by output. Failure frees nothing. */
bool djlink_audio_phase_resources_release(djlink_audio_phase_resources_t *,djlink_audio_pcm_cached_engine_t *,
    djlink_audio_picola_stream_t **active,djlink_audio_phase_free_t,void *allocator_context);
