/* Audio-only values. Included by production and the native owner harness.
 * operation_environment copies publication source/gate under anchor lock.
 * No Engine/PICOLA pointer survives operation_after. */
static djlink_operation_context_state_t operation_context;
static djlink_operation_observation_t operation_snapshot;
static void operation_before(bool owned,uint64_t reference,uint64_t frame)
{
    portENTER_CRITICAL(&stream_anchor_lock);
    memset(&operation_snapshot,0,sizeof(operation_snapshot));
    operation_environment(&operation_snapshot);
    operation_snapshot.reference_us=reference;operation_snapshot.output_frame=frame;
    operation_snapshot.observed=operation_context.last;operation_snapshot.owned=owned;
    (void)djlink_operation_stream_observe(&operation_stream,&operation_context,&operation_snapshot);
    portEXIT_CRITICAL(&stream_anchor_lock);
}
static void operation_after(bool owned,uint64_t reference,uint64_t frame)
{
    portENTER_CRITICAL(&stream_anchor_lock);
    memset(&operation_snapshot,0,sizeof(operation_snapshot));
    operation_environment(&operation_snapshot);
    operation_snapshot.reference_us=reference;operation_snapshot.output_frame=frame;
    operation_snapshot.owned=owned;
    if(owned) {
        uint64_t gate=operation_snapshot.current_gate;
        operation_snapshot.observed=(djlink_operation_context_t){pcm_engine.epoch,pcm_engine.transport_epoch,gate};
        bool available=!atomic_load(&stream_source_fault) && !atomic_load(&picola_fault) &&
            !atomic_load(&scratch_active) && !atomic_load(&hotcue_command) && !atomic_load(&hotcue_pending) &&
            !pcm_beat.armed && !pcm_beat.deferred;
        operation_snapshot.phase=(djlink_operation_evidence_t){
            {pcm_block.source_epoch,pcm_block.transport_epoch,gate},pcm_block.reference_us,pcm_block.output_frame,
            available && pcm_block.valid};
        operation_snapshot.rate=(djlink_operation_evidence_t){
            {pcm_rate_block.source_epoch,pcm_rate_block.transport_epoch,gate},pcm_rate_block.reference_us,pcm_rate_block.output_frame,
            available && pcm_rate_block.valid};
    }
    unsigned flags=djlink_operation_stream_observe(&operation_stream,&operation_context,&operation_snapshot);
    if((flags&(DJLINK_OPERATION_KNOWN|DJLINK_OPERATION_COMPLETE_READY))==
       (DJLINK_OPERATION_KNOWN|DJLINK_OPERATION_COMPLETE_READY)) {
        unsigned reset=atomic_exchange(&operation_reset_request,0);
        if(reset) (void)djlink_operation_stream_reset(&operation_stream,reset-1,!atomic_load(&scratch_active));
    }
    portEXIT_CRITICAL(&stream_anchor_lock);
}
