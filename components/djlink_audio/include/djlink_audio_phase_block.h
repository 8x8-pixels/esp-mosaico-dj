#pragma once
#include "djlink_audio_pcm_cached_engine.h"
#include "djlink_audio_phase_seek.h"
#include "djlink_rate_observation.h"

typedef struct {
    uint64_t reference_us,output_frame,source_micro;
    const djlink_audio_picola_stream_t *picola;
    uint32_t source_epoch,transport_epoch,origin,loops,rate_ppm;
    bool valid,paused;
} djlink_audio_phase_block_t;
/* Audio owner, before ordinary render. Failure clears validity. No time API,
 * allocation or metadata. reference_us pairs with the captured START head. */
bool djlink_audio_phase_block_capture(djlink_audio_phase_block_t *,const djlink_audio_pcm_cached_engine_t *,
    uint64_t reference_us,uint64_t output_frame);
/* Whole 256-frame block completed. Invalidates transition/short/unstable blocks. */
bool djlink_audio_phase_block_finish(djlink_audio_phase_block_t *,const djlink_audio_pcm_cached_engine_t *);
/* Goal generation/transport are local PCM IDs. Ignore goal.head/apply_us and
 * project from this captured block entry. Failure preserves target. */
bool djlink_audio_phase_block_target(const djlink_audio_phase_block_t *,const djlink_audio_phase_grid_t *,
    const djlink_audio_phase_request_t *goal,uint32_t *target);

/* Audio-private adoption record. Step 3 defines cross-thread publication. */
typedef struct {
    djlink_audio_rate_snapshot_t trace;
    const djlink_audio_picola_stream_t *picola;
    uint64_t reference_us,output_frame,stream_frame,source_micro;
    uint32_t source_epoch,transport_epoch,origin,loops,sample_rate,generation,sequence,start_rate_ppm;
    bool valid;
} djlink_audio_rate_block_t;
bool djlink_audio_rate_block_capture(djlink_audio_rate_block_t *,const djlink_audio_pcm_cached_engine_t *,
    uint64_t reference_us,uint64_t output_frame,unsigned sample_rate);
bool djlink_audio_rate_block_finish(djlink_audio_rate_block_t *,const djlink_audio_pcm_cached_engine_t *);
/* Floor to integer us, retaining exact output frame. Not a DAC timestamp.
 * Failure preserves outputs. Event index belongs to this completed block. */
bool djlink_audio_rate_block_event_time(const djlink_audio_rate_block_t *,unsigned index,
    uint64_t *output_frame,uint64_t *local_us);
/* Same owner; previous and out may alias. Invalid results retain the sequence
 * cursor, but never retain valid/phase_valid. No metadata or time APIs. */
bool djlink_audio_rate_block_observe(const djlink_audio_rate_block_t *,
    const djlink_rate_observation_t *previous,djlink_rate_observation_t *out);
/* Validated immutable grid only; phase is interpolated inside adjacent beats. */
bool djlink_audio_observation_phase(djlink_rate_observation_t *,const djlink_audio_phase_grid_t *);
/* Exact source at a past OUTPUT FRAME; no arrival-time interpolation. Reject
 * missing intermediate adoptions, except for the exact endpoint itself. */
bool djlink_audio_observation_between(const djlink_rate_observation_t *,const djlink_rate_observation_t *,
    uint64_t frame,uint64_t *source_micro);
/* Future source bounds in source-frame micro units. 'complete' certifies that
 * candidates include every possible rate request until query_local_us. */
bool djlink_audio_observation_project(const djlink_rate_observation_t *,uint64_t query_local_us,
    const unsigned *pending,unsigned count,bool complete,double *minimum_micro,double *maximum_micro);
typedef struct djlink_audio_local_history {
    djlink_rate_observation_t point;
    djlink_audio_rate_event_t events[DJLINK_AUDIO_RATE_EVENTS]; /* Absolute frame/source. */
    unsigned count;
} djlink_audio_local_history_t;
bool djlink_audio_history_append(const djlink_audio_rate_block_t *,const djlink_rate_observation_t *,
    djlink_audio_local_history_t *);
bool djlink_audio_history_at(const djlink_audio_local_history_t *,uint64_t local_us,uint64_t *source_micro);
bool djlink_audio_history_observe(const djlink_audio_local_history_t *,uint64_t local_us,djlink_rate_observation_t *);
