/* Included after PCM declarations. Loader serializes mutation with lifecycle;
 * every store access is under stream_anchor_lock. Readers never take lifecycle. */
static djlink_sync_store_t sync_store={.snapshot.revision=1};
/* Control borrows this scratch only while store.changing excludes Audio. */
static djlink_sync_snapshot_t sync_audio_scratch;

static uint32_t sync_state_flags(void)
{
    return (atomic_load(&stream_mp3_ready)?DJLINK_SYNC_SOURCE_READY:0) |
        (atomic_load(&stream_paused)?DJLINK_SYNC_SOURCE_PAUSED:0) |
        (atomic_load(&scratch_active)?DJLINK_SYNC_SOURCE_SCRATCH:0) |
        ((atomic_load(&stream_source_fault)||atomic_load(&picola_fault))?DJLINK_SYNC_SOURCE_FAULT:0);
}
static void sync_invalidate_locked(void)
{
    if(!sync_store.changing)
        (void)djlink_sync_store_invalidate(&sync_store,sync_store.snapshot.transport_epoch,
            sync_state_flags()|DJLINK_SYNC_SOURCE_CHANGING);
}
static void sync_publish_locked(uint64_t epoch)
{
    if(epoch!=stream_anchor.epoch || sync_store.changing || !sync_store.snapshot.source_epoch ||
       sync_store.snapshot.source_epoch!=atomic_load(&pcm_generation)) return;
    uint32_t transport=pcm_rate_observation.valid?pcm_rate_observation.transport_epoch:pcm_block.transport_epoch;
    uint32_t flags=sync_state_flags();
    /* Only a fully validated block may clear an operation gate. A paused block
     * is also validated by the legacy capture, without touching freed engine state. */
    bool stable=pcm_rate_block.valid || pcm_block.valid;
    if(!stable) flags|=DJLINK_SYNC_SOURCE_CHANGING;
    if(!transport) transport=sync_store.snapshot.transport_epoch;
    if(sync_store.snapshot.flags!=flags || sync_store.snapshot.transport_epoch!=transport)
        (void)djlink_sync_store_invalidate(&sync_store,transport,flags);
    if(flags&DJLINK_SYNC_SOURCE_CHANGING) return;
    /* Header only: do not copy the previous history just to overwrite it. */
    memcpy(&sync_audio_scratch.revision,&sync_store.snapshot.revision,
        sizeof(sync_audio_scratch)-offsetof(djlink_sync_snapshot_t,revision));
    sync_audio_scratch.history=pcm_local_history;
    if(flags&(DJLINK_SYNC_SOURCE_PAUSED|DJLINK_SYNC_SOURCE_SCRATCH|DJLINK_SYNC_SOURCE_FAULT))
        sync_audio_scratch.history.point.valid=false;
    sync_audio_scratch.position_frames=atomic_load(&stream_position);
    sync_audio_scratch.requested_rate_ppm=atomic_load(&stream_rate_request_ppm);
    (void)djlink_sync_store_publish(&sync_store,&sync_audio_scratch);
}
static const djlink_sync_metadata_t *sync_detach_retired(void)
{
    portENTER_CRITICAL(&stream_anchor_lock);
    const djlink_sync_metadata_t *m=djlink_sync_store_reap(&sync_store);
    portEXIT_CRITICAL(&stream_anchor_lock);
    return m;
}
static void sync_reap(void) {heap_caps_free((void *)sync_detach_retired());}
static bool sync_source_begin(void)
{
    sync_reap();
    const djlink_sync_metadata_t *old=NULL;
    portENTER_CRITICAL(&stream_anchor_lock);
    bool ok=djlink_sync_store_prepare_begin(&sync_store)!=0;
    if(ok) ok=djlink_sync_store_change_begin(&sync_store,&old);
    if(!ok) (void)djlink_sync_store_prepare_abort(&sync_store);
    portEXIT_CRITICAL(&stream_anchor_lock);
    heap_caps_free((void *)old);return ok;
}
static void sync_source_commit(bool ready)
{
    portENTER_CRITICAL(&stream_anchor_lock);
    uint32_t id=sync_store.object_serial;
    portEXIT_CRITICAL(&stream_anchor_lock);
    uint32_t source=ready?atomic_load(&pcm_generation):0;
    djlink_sync_metadata_t *m=ready?djlink_audio_mp3_sync_metadata(stream_mp3,id,source):NULL;
    sync_audio_scratch=(djlink_sync_snapshot_t){.source_epoch=source,.request_id=ready?id:0,
        .duration=ready?atomic_load(&stream_duration):0,.sample_rate=ready?AUDIO_SAMPLE_RATE:0,
        .position_frames=atomic_load(&stream_position),.requested_rate_ppm=atomic_load(&stream_rate_request_ppm),
        .flags=ready?sync_state_flags():0};
    portENTER_CRITICAL(&stream_anchor_lock);
    bool staged=m && djlink_sync_store_prepare_set(&sync_store,m);
    bool committed=djlink_sync_store_change_commit(&sync_store,&sync_audio_scratch);
    if(!committed) {
        (void)djlink_sync_store_prepare_abort(&sync_store);
        sync_audio_scratch=(djlink_sync_snapshot_t){0};
        (void)djlink_sync_store_change_commit(&sync_store,&sync_audio_scratch);
    }
    portEXIT_CRITICAL(&stream_anchor_lock);
    ESP_LOGI("djlink_pair_sync","sync_metadata source=%lu object=%lu beats=%lu bytes=%lu enabled=%u",
        (unsigned long)source,(unsigned long)id,(unsigned long)(m?m->count:0),
        (unsigned long)(m?djlink_sync_metadata_bytes(m->count):0),(unsigned)(staged&&committed));
    if(m && (!staged || !committed)) heap_caps_free(m);
}
bool djlink_audio_output_sync_source(uint32_t *source,uint32_t *request)
{
    if(!source || !request) return false;
    portENTER_CRITICAL(&stream_anchor_lock);
    *source=sync_store.snapshot.source_epoch;*request=sync_store.snapshot.request_id;
    bool ok=!sync_store.changing && *source && *request;
    portEXIT_CRITICAL(&stream_anchor_lock);return ok;
}
bool djlink_audio_output_sync_bind(uint32_t source,uint32_t request,uint32_t generation)
{
    portENTER_CRITICAL(&stream_anchor_lock);
    bool ok=djlink_sync_store_bind(&sync_store,sync_store.snapshot.revision,source,request,generation);
    portEXIT_CRITICAL(&stream_anchor_lock);return ok;
}
unsigned djlink_audio_output_sync_observe(unsigned reader,uint32_t generation,uint64_t time,
    djlink_sync_snapshot_t *scratch,djlink_rate_observation_t *out)
{
    if(!scratch || !out) return DJLINK_LOCAL_PHASE_CONTEXT;
    *out=(djlink_rate_observation_t){0};
    djlink_sync_lease_t lease={0};
    portENTER_CRITICAL(&stream_anchor_lock);
    /* Always return context values, even when optional metadata is unavailable. */
    bool acquired=generation==sync_store.snapshot.app_generation &&
        djlink_sync_store_acquire(&sync_store,reader,scratch,&lease);
    if(!acquired) *scratch=sync_store.snapshot;
    portEXIT_CRITICAL(&stream_anchor_lock);
    if(!acquired) return DJLINK_LOCAL_PHASE_CONTEXT;
    unsigned result=djlink_sync_snapshot_observe(scratch,lease.object,time,out);
    portENTER_CRITICAL(&stream_anchor_lock);
    bool current=djlink_sync_store_release(&sync_store,&lease);
    portEXIT_CRITICAL(&stream_anchor_lock);
    if(!current) {*out=(djlink_rate_observation_t){0};return DJLINK_LOCAL_PHASE_CONTEXT;}
    switch(result) {
    case DJLINK_SYNC_OBSERVE_OK:return DJLINK_LOCAL_PHASE_OK;
    case DJLINK_SYNC_OBSERVE_FUTURE:return DJLINK_LOCAL_PHASE_FUTURE;
    case DJLINK_SYNC_OBSERVE_HISTORY:return DJLINK_LOCAL_PHASE_HISTORY;
    case DJLINK_SYNC_OBSERVE_METADATA:return DJLINK_LOCAL_PHASE_GRID;
    case DJLINK_SYNC_OBSERVE_STATE:return DJLINK_LOCAL_PHASE_STATE;
    default:return DJLINK_LOCAL_PHASE_CONTEXT;
    }
}
