#pragma once
#include <stddef.h>
#include "djlink_audio_phase_block.h"

#define DJLINK_SYNC_METADATA_MAX_BEATS 65535u
typedef struct { uint32_t frame,analysis_ms,bpm_x100; } djlink_sync_beat_t;
typedef struct {
    uint32_t count,duration,index_rate,skip_frames,id,source_epoch,geometry,reserved;
    djlink_sync_beat_t beats[];
} djlink_sync_metadata_t;
typedef bool (*djlink_sync_beat_reader_t)(void *,uint32_t,uint32_t *analysis_ms,uint32_t *bpm_x100);
size_t djlink_sync_metadata_bytes(uint32_t count);
/* Loader-only, caller-owned storage; failed builds have count=0. No allocation/IO. */
bool djlink_sync_metadata_build(djlink_sync_metadata_t *,size_t,uint32_t count,
    uint32_t duration,uint32_t index_rate,uint32_t skip_frames,uint32_t id,uint32_t source_epoch,
    djlink_sync_beat_reader_t,void *);
/* Immutable read, outside publication lock. Known BPM may coexist with invalid phase. */
bool djlink_sync_metadata_observe(const djlink_sync_metadata_t *,djlink_rate_observation_t *);

enum {
    DJLINK_SYNC_SOURCE_READY=1u, DJLINK_SYNC_SOURCE_PAUSED=2u,
    DJLINK_SYNC_SOURCE_SCRATCH=4u, DJLINK_SYNC_SOURCE_FAULT=8u,
    DJLINK_SYNC_SOURCE_CHANGING=16u
};
typedef struct djlink_sync_snapshot {
    djlink_audio_local_history_t history;
    uint32_t revision,source_epoch,transport_epoch,object_id,app_generation,request_id;
    uint32_t duration,sample_rate,position_frames,requested_rate_ppm,flags;
} djlink_sync_snapshot_t;
typedef struct {
    djlink_sync_snapshot_t snapshot;
    const djlink_sync_metadata_t *active,*retired,*prepared;
    uint32_t object_serial;
    uint32_t lease_serial[2];
    unsigned active_readers,retired_readers;
    bool preparing,changing,exhausted;
} djlink_sync_store_t;
typedef struct {
    const djlink_sync_metadata_t *object;
    uint32_t revision,source_epoch,transport_epoch,app_generation,request_id;
    unsigned reader;
    uint32_t ticket;
} djlink_sync_lease_t;
enum { DJLINK_SYNC_READER_CLOCK=1u, DJLINK_SYNC_READER_BLE=2u };
enum {
    DJLINK_SYNC_OBSERVE_OK, DJLINK_SYNC_OBSERVE_CONTEXT, DJLINK_SYNC_OBSERVE_STATE,
    DJLINK_SYNC_OBSERVE_HISTORY, DJLINK_SYNC_OBSERVE_FUTURE, DJLINK_SYNC_OBSERVE_METADATA
};
/* Pure query on pinned metadata and copied values, outside publication lock.
 * time=0 means original END point. State errors may retain nominal BPM only. */
unsigned djlink_sync_snapshot_observe(const djlink_sync_snapshot_t *,const djlink_sync_metadata_t *,
    uint64_t local_us,djlink_rate_observation_t *);

/* State machine only: caller serializes ALL store operations under the SAME short
 * publication lock. No SDK locks, allocation, free, callback, or time source here.
 * Never reinitialize a live store. Each owner has one non-reentrant, initially
 * zeroed lease. Do not copy or overwrite a live lease.
 * Returned detached pointers are freed by lifecycle OUTSIDE that lock. */
void djlink_sync_store_init(djlink_sync_store_t *);
uint32_t djlink_sync_store_prepare_begin(djlink_sync_store_t *);
bool djlink_sync_store_prepare_set(djlink_sync_store_t *,const djlink_sync_metadata_t *);
/* During a destructive change, discard metadata but retain the reservation so
 * a fault/close commit can finish that change. Before change_begin, cancel it. */
const djlink_sync_metadata_t *djlink_sync_store_prepare_abort(djlink_sync_store_t *);
/* Reserve retirement capacity BEFORE destructive lifecycle work. BUSY preserves
 * old playback/context. A successful begin invalidates old publications. */
bool djlink_sync_store_change_begin(djlink_sync_store_t *,const djlink_sync_metadata_t **detached);
/* NULL prepared metadata permits ordinary playback after optional metadata OOM.
 * source_epoch=0 is a terminal close. Initial history/app binding are cleared. */
bool djlink_sync_store_change_commit(djlink_sync_store_t *,const djlink_sync_snapshot_t *source);
bool djlink_sync_store_bind(djlink_sync_store_t *,uint32_t revision,uint32_t source_epoch,
    uint32_t request_id,uint32_t app_generation);
bool djlink_sync_store_invalidate(djlink_sync_store_t *,uint32_t transport_epoch,uint32_t flags);
/* Audio cannot clear an operation gate or change state flags through publish;
 * operation completion first invalidates to its new transport/state context. */
bool djlink_sync_store_publish(djlink_sync_store_t *,const djlink_sync_snapshot_t *);
bool djlink_sync_store_acquire(djlink_sync_store_t *,unsigned reader,
    djlink_sync_snapshot_t *scratch,djlink_sync_lease_t *);
/* Also drops stale leases; false means the computed result must be discarded. */
bool djlink_sync_store_release(djlink_sync_store_t *,djlink_sync_lease_t *);
const djlink_sync_metadata_t *djlink_sync_store_reap(djlink_sync_store_t *);
