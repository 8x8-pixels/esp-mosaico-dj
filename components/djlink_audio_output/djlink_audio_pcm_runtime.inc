#include "djlink_audio_phase_hook.h"
static djlink_audio_phase_hook_t phase_hook;
static void *phase_hook_context;
static bool phase_pending;
_Static_assert(sizeof(djlink_audio_rate_block_t)<=384,"Rate block snapshot budget exceeded");
static atomic_uint phase_blocks,phase_commits,phase_render_max_us;
/* Private native PCM glue. Included by output and Host fault-injection harness.
 * All mutable cache/engine fields stay with the audio owner. */
static uint32_t pcm_next_id(void)
{
    uint32_t id=atomic_load(&pcm_command_id);
    while(id<UINT32_MAX-1) {
        if(atomic_compare_exchange_weak(&pcm_command_id,&id,id+1)) return id+1;
    }
    return 0;
}
static bool beat_next(void *context,uint32_t position,uint32_t *target)
{return position<UINT32_MAX && djlink_audio_mp3_grid_after(context,position+1,2,target);}
static bool beat_target(void *context,uint32_t position,int direction,uint32_t *target)
{return djlink_audio_mp3_beat_jump(context,position,direction,target);}
static esp_err_t pcm_beat_request_locked(int direction,uint32_t called)
{
    uint32_t target;
    if(!atomic_load(&pcm_enabled) || atomic_load(&pcm_suspended) || !atomic_load(&stream_mp3_ready) ||
        atomic_load(&stream_source_fault) || atomic_load(&picola_fault) || atomic_load(&scratch_active) ||
        !audio_task_handle || !atomic_load(&output_backend) || atomic_load(&output_park)) return ESP_ERR_INVALID_STATE;
    uint32_t position=atomic_load(&stream_position);
    djlink_audio_pcm_cached_status_t status;
    if(djlink_audio_pcm_cached_engine_status(&pcm_engine,&status) && status.op_state==DJLINK_CACHED_OP_PENDING) position=status.target;
    if(!atomic_load(&stream_paused)) {
        uint64_t earliest=(uint64_t)position+((uint64_t)2*AUDIO_DMA_FRAMES*atomic_load(&stream_rate_request_ppm)+999999)/1000000;
        if(earliest>=UINT32_MAX || !beat_next(stream_mp3,(uint32_t)earliest,&position)) return ESP_ERR_NOT_FOUND;
    }
    if(!djlink_audio_mp3_beat_jump(stream_mp3,position,direction,&target)) return ESP_ERR_NOT_FOUND;
    djlink_audio_hotcue_repeat_close(&hotcue_repeat);
    return djlink_audio_beat_jump_submit(&pcm_beat,direction,called)?ESP_OK:ESP_ERR_INVALID_STATE;
}
static void commit_hotcue(void)
{
    if(!djlink_audio_pcm_cached_engine_go(&pcm_engine,hotcue_origin)) {
        atomic_store_explicit(&hotcue_command,3,memory_order_release);return;
    }
    hotcue_audio_target=hotcue_origin;hotcue_audio_slot=hotcue_slot;hotcue_audio_repeat=hotcue_repeat_allowed;
    hotcue_audio_is_repeat=false;
    hotcue_waiting=true;atomic_store(&hotcue_pending,true);stream_fade=0;
    invalidate_stream_anchor();atomic_store(&stream_paused,false);
    /* Accepted target, not a false claim that missing PCM has committed. */
    atomic_store_explicit(&hotcue_command,2,memory_order_release);
}

static void render_pcm_segment(int16_t *samples,unsigned frames)
{
    if(atomic_load(&pcm_suspended) || !atomic_load(&pcm_enabled)) {
        atomic_store(&stream_pause_ack,true);stream_anchor_moving=false;
        memset(samples,0,frames*2*sizeof(int16_t));return;
    }
    /* Even a muted/faulted source keeps collecting/QUIESCE processing. */
    if(!djlink_audio_phase_resources_sync(&pcm_phase_resources,&pcm_engine,&stream_picola)) {
        atomic_store(&picola_fault,true);stream_anchor_moving=false;
        memset(samples,0,frames*2*sizeof(int16_t));return;
    }
    if(!pcm_engine.quiescing) djlink_audio_pcm_cached_engine_observe_pause(&pcm_engine,atomic_load(&stream_paused));
    uint32_t rate=atomic_load(&stream_rate_request_ppm);
    if(!pcm_engine.quiescing && !pcm_engine.picola->eof) {
        pcm_engine.rate_ppm=rate;(void)djlink_audio_picola_stream_set_rate_ppm(stream_picola,rate);
    }
    unsigned revision=atomic_load(&hotcue_revision),mask=atomic_load(&hotcue_mask);
    uint32_t cues[8];for(unsigned i=0;i<8;i++) cues[i]=atomic_load(&hotcue_positions[i]);
    bool cues_consistent=!(revision&1U) && revision==atomic_load(&hotcue_revision);
    if(cues_consistent) (void)djlink_audio_pcm_prefetch_set_cues(&pcm_prefetch,cues,mask);
    pcm_prefetch.urgent_slot=atomic_load_explicit(&hotcue_command,memory_order_acquire)==1?hotcue_slot+1:0;
    (void)djlink_audio_pcm_cached_engine_speed(&pcm_engine,atomic_load(&scratch_speed));
    uint32_t trace_at=(uint32_t)esp_timer_get_time(),trace_interest=atomic_load(&pcm_supply.interest_revision);
    uint32_t trace_batch=pcm_prefetch.batch_count?pcm_prefetch.batch_id:0,trace_out=pcm_supply.outstanding;
    uint32_t trace_from=atomic_load(&stream_position),trace_prepares=atomic_load(&pcm_prepare_count);
    uint32_t trace_cancelled=atomic_load(&pcm_cancel_count),trace_misses=atomic_load(&pcm_misses);
    uint32_t produced=0;
    bool ok=djlink_audio_pcm_cached_engine_render_at(&pcm_engine,samples,frames,&produced,(uint64_t)esp_timer_get_time());
    if(!ok) {atomic_fetch_add(&picola_errors,1);atomic_store(&picola_fault,true);}
    if(!djlink_audio_phase_resources_sync(&pcm_phase_resources,&pcm_engine,&stream_picola)) {
        atomic_store(&picola_fault,true);stream_anchor_moving=false;
        memset(samples,0,frames*2*sizeof(int16_t));return;
    }
    if(pcm_engine.reply.id!=pcm_audio_reply) {
        pcm_audio_reply=pcm_engine.reply.id;
        if(pcm_engine.command.type==DJLINK_CACHED_JUMP) {
            djlink_audio_pcm_trace_event_t e={.epoch=pcm_engine.reply.epoch,.id=pcm_engine.reply.id,
                .from=trace_from,.target=pcm_engine.command.argument,.result=pcm_engine.reply.result,
                .interest_from=trace_interest,.interest_to=atomic_load(&pcm_supply.interest_revision),
                .batch=trace_batch,.outstanding=trace_out,.risk=pcm_prefetch.risk};
            bool accepted=e.result==DJLINK_CACHED_OK || e.result==DJLINK_CACHED_PENDING;
            djlink_audio_pcm_trace_begin(&pcm_trace,e,accepted,trace_at,pcm_trace_called_us,trace_prepares,trace_cancelled,trace_misses);
        }
        if((pcm_engine.reply.result==DJLINK_CACHED_OK || pcm_engine.reply.result==DJLINK_CACHED_PENDING) &&
            (pcm_engine.command.type==DJLINK_CACHED_END || pcm_engine.command.type==DJLINK_CACHED_JUMP)) stream_fade=0;
    }
    djlink_audio_pcm_cached_status_t status;
    if(djlink_audio_pcm_cached_engine_status(&pcm_engine,&status)) {
        atomic_store(&stream_position,status.position);
        atomic_store(&scratch_active,status.scratching);
        atomic_store(&stream_paused,status.scratching?false:status.paused);
        stream_anchor_moving=status.moving && !status.scratching;
        if(status.op_state==DJLINK_CACHED_OP_FAILED) atomic_store(&stream_source_fault,true);
    } else stream_anchor_moving=false;
    if(pcm_engine.pending) {if(!pcm_wait_started) pcm_wait_started=(uint64_t)esp_timer_get_time();}
    else if(pcm_wait_started) {
        atomic_store(&pcm_target_wait_us,(unsigned)((uint64_t)esp_timer_get_time()-pcm_wait_started));pcm_wait_started=0;
    }
    atomic_store(&stream_origin,pcm_engine.origin);atomic_store(&stream_loops,pcm_engine.loops);
    atomic_store(&stream_rate_active,stream_picola->rate);atomic_store(&stream_rate_active_ppm,stream_picola->rate_ppm);
    if(hotcue_waiting && !pcm_engine.pending) {
        if(!pcm_engine.quiescing && pcm_engine.op_state==DJLINK_CACHED_OP_COMMITTED && pcm_engine.target==hotcue_audio_target) {
            atomic_fetch_add(&hotcue_commits,1);
            if(hotcue_audio_is_repeat) atomic_fetch_add(&hotcue_repeat_commits,1);
            if(hotcue_audio_repeat) djlink_audio_hotcue_repeat_open(&hotcue_repeat,hotcue_audio_slot);
        }
        hotcue_waiting=false;atomic_store(&hotcue_pending,false);
    }
    if(cues_consistent) {
        atomic_store(&hotcue_ready_mask,pcm_engine.quiescing?0:pcm_prefetch.cue_ready_mask);
        atomic_store(&hotcue_ready_revision,revision);
    }
    atomic_store(&stream_read_frames,pcm_engine.view.position);
    uint32_t end=pcm_engine.view.position,ready=0;
    /* One bounded catalog for diagnostics/Quantize read-ahead, no PCM borrow. */
    for(uint32_t i=0;i<pcm_cache.page_count;i++) if(djlink_audio_pcm_cache_state(&pcm_cache.pages[i])==DJLINK_PCM_PAGE_READY) {
        ++ready;
        uint32_t first=pcm_cache.pages[i].chunk*8192;
        if(first<=end && first+pcm_cache.pages[i].valid_frames>end) end=first+pcm_cache.pages[i].valid_frames;
    }
    atomic_store(&stream_written_frames,end);atomic_store(&pcm_ready_pages,ready);
    atomic_store(&pcm_ahead_frames,end-pcm_engine.view.position);
#ifdef CONFIG_DJLINK_LOAD_DIAGNOSTICS
    /* First contiguous source block observed READY by its audio owner. No UART/wait. */
    uint32_t load_need=atomic_load(&stream_duration);
    if(load_need>256) load_need=256;
    if(load_need && pcm_engine.view.position==0 && end>=load_need && !atomic_load(&load_pcm_ready_ms))
        atomic_store(&load_pcm_ready_ms,(uint32_t)(esp_timer_get_time()/1000));
#endif
    atomic_store(&pcm_risk,pcm_prefetch.risk);
    if(pcm_engine.reason==DJLINK_CACHED_WAIT_PCM || pcm_engine.reason==DJLINK_CACHED_WAIT_TARGET) atomic_fetch_add(&pcm_misses,1);
    else if(produced) atomic_fetch_add(&pcm_hits,1);
    if(!pcm_engine.paused && !pcm_engine.scratching && !pcm_engine.pending && produced<frames && pcm_engine.reason==DJLINK_CACHED_WAIT_PCM) {
        atomic_fetch_add(&underrun_frames,frames-produced);
    }
    if(pcm_trace.pending) {
        uint32_t kind=0;
        if(pcm_engine.quiescing || pcm_trace.active.epoch!=pcm_engine.epoch) kind=DJLINK_PCM_TRACE_CANCELLED;
        else if(pcm_trace.active.id!=pcm_engine.op_id) kind=DJLINK_PCM_TRACE_SUPERSEDED;
        else if(pcm_engine.op_state==DJLINK_CACHED_OP_FAILED || pcm_engine.fault) kind=DJLINK_PCM_TRACE_FAILED;
        else if(pcm_engine.scratching) kind=DJLINK_PCM_TRACE_SUPERSEDED;
        else if(pcm_engine.op_state==DJLINK_CACHED_OP_COMMITTED) {
            if(pcm_engine.paused) kind=DJLINK_PCM_TRACE_PAUSED;
            else if(produced==frames) kind=DJLINK_PCM_TRACE_COMMIT;
            else djlink_audio_pcm_trace_target(&pcm_trace,(uint32_t)esp_timer_get_time(),
                atomic_load(&pcm_prepare_count),atomic_load(&pcm_cancel_count),atomic_load(&pcm_misses),pcm_prefetch.risk);
        }
        if(kind) djlink_audio_pcm_trace_finish(&pcm_trace,kind,(uint32_t)esp_timer_get_time(),
            atomic_load(&pcm_prepare_count),atomic_load(&pcm_cancel_count),atomic_load(&pcm_misses),pcm_prefetch.risk);
    }
    if(!ok || atomic_load(&stream_source_fault) || atomic_load(&picola_fault)) {
        memset(samples,0,frames*2*sizeof(int16_t));stream_anchor_moving=false;
    }
    for(unsigned frame=0;stream_fade<AUDIO_DMA_FRAMES && frame<produced;frame++) {
        int32_t gain=(int32_t)++stream_fade;
        for(unsigned c=0;c<2;c++) samples[frame*2+c]=(int16_t)((int32_t)samples[frame*2+c]*gain/AUDIO_DMA_FRAMES);
    }
    atomic_store(&pcm_outstanding,pcm_supply.outstanding);
    atomic_store(&pcm_quiesced,pcm_engine.quiesced);
    if(atomic_load(&stream_reader_notify) && stream_reader_handle) xTaskNotifyGive(stream_reader_handle);
    atomic_store(&pcm_applied_id,pcm_engine.reply.id);
    atomic_store(&stream_pause_ack,!pcm_engine.scratching && pcm_engine.paused);
}

/* Audio owner is transferred to control only after an explicit park ACK (or
 * before task creation). Lifecycle mutex prevents route creation during handoff. */
static bool pcm_control_owner(void)
{
    if(!audio_task_handle) return true;
    if(!atomic_load(&output_backend) || atomic_load(&output_park) || atomic_load(&pcm_suspended)) {
        atomic_store(&output_park,true);
        int64_t deadline=esp_timer_get_time()+1000000;
        while(!atomic_load(&output_parked)) {if(esp_timer_get_time()>=deadline) return false;vTaskDelay(1);}
        return true;
    }
    return false;
}
static esp_err_t stop_reader_locked(void)
{
    invalidate_stream_anchor();
    (void)djlink_audio_beat_jump_submit(&pcm_beat,0,(uint32_t)esp_timer_get_time());
    if(!atomic_load(&pcm_source_live)) return ESP_OK;
    /* QUIESCE/applied ACK below also orders the last audio notification. Stop
     * notifications before worker self-delete, never notify a freed task. */
    atomic_store(&stream_reader_notify,false);
    bool owner=pcm_control_owner();
    if(owner) atomic_store(&pcm_suspended,false);
    if(!atomic_load(&pcm_quiesced)) {
        if(owner) {
            if(atomic_load(&pcm_engine.command_state)==3) {djlink_audio_pcm_cached_reply_t reply;(void)djlink_audio_pcm_cached_engine_reply(&pcm_engine,&reply);}
            if(!djlink_audio_pcm_cached_engine_submit(&pcm_engine,(djlink_audio_pcm_cached_command_t){DJLINK_CACHED_QUIESCE,pcm_next_id(),atomic_load(&pcm_generation),0})) return ESP_ERR_INVALID_STATE;
        } else {
            esp_err_t result=pcm_request_locked(DJLINK_CACHED_QUIESCE,0);if(result!=ESP_OK) return result;
        }
    }
    int64_t deadline=esp_timer_get_time()+5000000;
    while(!atomic_load(&pcm_quiesced)) {
        if(owner) render_pcm_segment(stream_stereo,1);
        if(esp_timer_get_time()>=deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
    if(owner && atomic_load(&pcm_engine.command_state)==3) {djlink_audio_pcm_cached_reply_t reply;(void)djlink_audio_pcm_cached_engine_reply(&pcm_engine,&reply);}
    if(stream_reader_handle) xTaskNotifyGive(stream_reader_handle);
    if(djlink_audio_pcm_supply_request_stop(&pcm_supply,1)!=DJLINK_PCM_CACHE_OK) return ESP_ERR_INVALID_STATE;
    if(stream_reader_handle) {
        while(xSemaphoreTake(stream_reader_stopped,0)!=pdTRUE) {
            if(owner) render_pcm_segment(stream_stereo,1);
            if(esp_timer_get_time()>=deadline) return ESP_ERR_TIMEOUT;
            vTaskDelay(1);
        }
        stream_reader_handle=NULL;
    } else {
        while(!djlink_audio_pcm_supply_stopped(&pcm_supply,1)) {
            (void)djlink_audio_pcm_supply_step(&pcm_supply,&pcm_source_ops,4096);
            if(owner) render_pcm_segment(stream_stereo,1);
            if(esp_timer_get_time()>=deadline) return ESP_ERR_TIMEOUT;
            vTaskDelay(1);
        }
    }
    while(atomic_load(&pcm_outstanding)) {
        if(owner) render_pcm_segment(stream_stereo,1);
        if(esp_timer_get_time()>=deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
    atomic_store(&pcm_suspended,true);
    if(!owner) {
        atomic_store(&stream_pause_ack,false);
        while(!atomic_load(&stream_pause_ack)) {if(esp_timer_get_time()>=deadline) return ESP_ERR_TIMEOUT;vTaskDelay(1);}
    }
    atomic_store(&stream_reader_notify,false);atomic_store(&stream_mp3_ready,false);
    return ESP_OK;
}
static esp_err_t start_reader_locked(void)
{
    atomic_store(&stream_reader_stop,false);atomic_store(&stream_reader_enabled,true);
    if(xTaskCreatePinnedToCore(stream_reader,"audio_reader",6144,NULL,5,&stream_reader_handle,0)!=pdPASS) {
        stream_reader_handle=NULL;return ESP_ERR_NO_MEM;
    }
    atomic_store(&stream_reader_notify,true);return ESP_OK;
}

static djlink_audio_pcm_supply_result_t pcm_prepare_traced(void *context,uint32_t first)
{
    atomic_fetch_add(&pcm_prepare_count,1);
    int64_t started=esp_timer_get_time();
    djlink_audio_pcm_source_ops_t ops=djlink_audio_pcm_supply_mp3_ops(context);
    djlink_audio_pcm_supply_result_t result=ops.prepare(context,first);
    atomic_store(&pcm_prepare_us,(unsigned)(esp_timer_get_time()-started));return result;
}
static int reader_supply_step(void)
{
    reader_yield_required=false;
    reader_yield_required=pcm_supply.phase==DJLINK_PCM_WORKER_PREPARE || pcm_supply.phase==DJLINK_PCM_WORKER_COPY;
    int64_t began=esp_timer_get_time();
    int result=djlink_audio_pcm_supply_step(&pcm_supply,&pcm_source_ops,4096);
    atomic_store(&pcm_codec_count,pcm_mp3_adapter.decoder?1:0);
    if(result==DJLINK_PCM_SUPPLY_WORK && !pcm_job_started) pcm_job_started=began;
    if(result==DJLINK_PCM_SUPPLY_RETURNED) {
        int64_t done=esp_timer_get_time();
        if(pcm_supply.returning.result==DJLINK_PCM_SUPPLY_OK) {
            if(!atomic_load(&pcm_first_page_us)) atomic_store(&pcm_first_page_us,(uint32_t)(done-pcm_job_started));
            atomic_store(&pcm_publication_us,pcm_last_publication?(uint32_t)(done-pcm_last_publication):0);pcm_last_publication=done;
        } else if(pcm_supply.returning.result==DJLINK_PCM_SUPPLY_CANCELLED) atomic_fetch_add(&pcm_cancel_count,1);
        else atomic_fetch_add(&read_errors,1);
        pcm_job_started=0;
    }
    return result;
}
static bool pcm_retire_quiescent(void)
{
    if(!atomic_load(&pcm_source_live)) return true;
    if(stream_reader_handle || !atomic_load(&pcm_suspended)) return false;
    if(!djlink_audio_pcm_cached_engine_retire(&pcm_engine,atomic_load(&pcm_generation)+1)) return false;
    if(!djlink_audio_phase_resources_release(&pcm_phase_resources,&pcm_engine,&stream_picola,pcm_phase_free,NULL)) return false;
    pcm_transport_seed=pcm_engine.transport_epoch && pcm_engine.transport_epoch<UINT32_MAX-1?
        pcm_engine.transport_epoch+1:0;
    /* Audio is parked and source drained: this owner may finish the old
     * reservation diagnostic before a new epoch initializes the mailbox. */
    djlink_audio_beat_jump_event_t b=djlink_audio_beat_jump_step(&pcm_beat,
        (djlink_audio_beat_jump_view_t){.now_us=(uint32_t)esp_timer_get_time(),.loops=pcm_beat.loops},NULL);
    if(b.event) djlink_audio_pcm_trace_note(&pcm_trace,(djlink_audio_pcm_trace_event_t){
        .kind=DJLINK_PCM_TRACE_BEAT_BASE+b.event,.epoch=pcm_beat.epoch,.id=b.id,.target=b.target,
        .interest_from=b.trigger,.interest_to=(uint32_t)(b.direction+1),.batch=b.inputs,
        .dispatch_us=b.input_wait_us,.wait_us=b.quantize_wait_us});
    atomic_store(&pcm_generation,pcm_cache.epoch);atomic_store(&pcm_source_live,false);atomic_store(&pcm_enabled,false);
    return true;
}
static bool pcm_initialize(uint32_t origin,uint32_t input,uint32_t duration)
{
    (void)input;
    if(atomic_load(&pcm_source_live) || duration<2 || atomic_load(&pcm_generation)>=UINT32_MAX-2) return false;
    djlink_audio_pcm_binding_t bindings[3]={{pcm_buffers[0],32},{pcm_buffers[1],32},{pcm_buffers[2],32}};
    uint32_t epoch=atomic_load(&pcm_generation)+1;
    if(!djlink_audio_pcm_cache_init(&pcm_cache,bindings,epoch,duration) ||
        !djlink_audio_pcm_supply_init(&pcm_supply,&pcm_cache,1) ||
        !djlink_audio_pcm_cached_engine_init(&pcm_engine,&pcm_cache,&pcm_supply,stream_picola,true,true) ||
        !djlink_audio_pcm_prefetch_init(&pcm_prefetch,&pcm_cache,NULL) ||
        !djlink_audio_pcm_cached_engine_attach_prefetch(&pcm_engine,&pcm_prefetch) ||
        !djlink_audio_pcm_supply_mp3_init(&pcm_mp3_adapter,stream_mp3,stream_mp3_path)) return false;
    pcm_engine.transport_epoch=pcm_transport_seed;
    pcm_source_ops=djlink_audio_pcm_supply_mp3_ops(&pcm_mp3_adapter);pcm_source_ops.prepare=pcm_prepare_traced;
    djlink_audio_beat_jump_init(&pcm_beat,epoch);
    pcm_engine.origin=origin;pcm_engine.view.position=origin;
#ifdef CONFIG_DJLINK_LOAD_DIAGNOSTICS
    atomic_store(&load_pcm_ready_ms,0);
#endif
    pcm_job_started=pcm_last_publication=0;hotcue_waiting=false;pcm_wait_started=0;
    atomic_store(&pcm_target_wait_us,0);
    atomic_store(&pcm_first_page_us,0);atomic_store(&pcm_outstanding,0);atomic_store(&pcm_quiesced,false);atomic_store(&hotcue_ready_mask,0);
    atomic_store(&pcm_generation,epoch);atomic_store(&stream_duration,duration);
    atomic_store(&stream_reset,false);atomic_store(&pcm_enabled,true);atomic_store(&pcm_source_live,true);
    atomic_store(&stream_source_fault,false);atomic_store(&picola_fault,false);
    stream_fade=0;return true;
}
static esp_err_t pcm_request_at_locked(unsigned type,uint32_t argument,uint32_t called_us)
{
    if(!atomic_load(&pcm_enabled) || atomic_load(&pcm_suspended) ||
        (type!=DJLINK_CACHED_QUIESCE && (!atomic_load(&stream_mp3_ready) || atomic_load(&stream_source_fault) || atomic_load(&picola_fault))) ||
        !audio_task_handle || !atomic_load(&output_backend) || atomic_load(&output_park) || pcm_command_id>=UINT32_MAX-1) return ESP_ERR_INVALID_STATE;
    if(type!=DJLINK_CACHED_RATE && type!=DJLINK_CACHED_LOOP)
        (void)djlink_audio_beat_jump_submit(&pcm_beat,0,called_us);
    uint32_t id=pcm_next_id();if(!id) return ESP_ERR_INVALID_STATE;
    pcm_trace_called_us=called_us;
    if(!djlink_audio_pcm_cached_engine_submit(&pcm_engine,(djlink_audio_pcm_cached_command_t){type,id,atomic_load(&pcm_generation),argument})) return ESP_ERR_INVALID_STATE;
    if(type!=DJLINK_CACHED_RATE && type!=DJLINK_CACHED_LOOP) invalidate_stream_anchor();
    int64_t deadline=esp_timer_get_time()+1000000;
    djlink_audio_pcm_cached_reply_t reply;
    while(!djlink_audio_pcm_cached_engine_reply(&pcm_engine,&reply)) {
        if(esp_timer_get_time()>=deadline && djlink_audio_pcm_cached_engine_cancel(&pcm_engine,id)) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
    while(atomic_load(&pcm_applied_id)!=reply.id) vTaskDelay(1);
    return reply.result==DJLINK_CACHED_OK || reply.result==DJLINK_CACHED_PENDING?ESP_OK:
        reply.result==DJLINK_CACHED_MISS?ESP_ERR_NOT_FOUND:ESP_ERR_INVALID_STATE;
}
static esp_err_t pcm_request_locked(unsigned type,uint32_t argument)
{return pcm_request_at_locked(type,argument,(uint32_t)esp_timer_get_time());}



static void render_stream_body(int16_t *samples)
{
    if(stream_fd>=0) {render_stream_segment(samples,AUDIO_DMA_FRAMES);return;}
    /* The suspend ACK transfers all owner state to control for init/retire.
     * Do not inspect engine, PICOLA, metadata or reservation before this gate. */
    if(atomic_load(&pcm_suspended) || !atomic_load(&pcm_enabled)) {
        render_pcm_segment(samples,AUDIO_DMA_FRAMES);return;
    }
    if(atomic_load_explicit(&hotcue_command,memory_order_acquire)==1) {
        djlink_audio_beat_jump_event_t b=djlink_audio_beat_jump_step(&pcm_beat,
            (djlink_audio_beat_jump_view_t){.now_us=(uint32_t)esp_timer_get_time(),.loops=pcm_beat.loops},NULL);
        if(b.event) djlink_audio_pcm_trace_note(&pcm_trace,(djlink_audio_pcm_trace_event_t){
            .kind=DJLINK_PCM_TRACE_BEAT_BASE+b.event,.epoch=pcm_beat.epoch,.id=b.id,.target=b.target,
            .interest_from=b.trigger,.interest_to=(uint32_t)(b.direction+1),.batch=b.inputs,
            .dispatch_us=b.input_wait_us,.wait_us=b.quantize_wait_us});
        djlink_audio_pcm_prefetch_preview(&pcm_prefetch,0,false,0);
        if(atomic_load(&stream_source_fault) || atomic_load(&picola_fault)) {
            atomic_store_explicit(&hotcue_command,3,memory_order_release);
        } else {
            unsigned offset=hotcue_scheduled?djlink_audio_go_offset_ppm(atomic_load(&stream_position),
                hotcue_trigger,atomic_load(&stream_rate_request_ppm),AUDIO_DMA_FRAMES):0;
            if(offset) render_pcm_segment(samples,offset);
            if(offset==AUDIO_DMA_FRAMES) return;
            commit_hotcue();render_pcm_segment(samples+offset*2,AUDIO_DMA_FRAMES-offset);return;
        }
    }
    if(atomic_load(&hotcue_command)==0 && djlink_audio_hotcue_repeat_take(&hotcue_repeat) &&
        !atomic_load(&scratch_active) && !atomic_load(&stream_paused)) {
        if(djlink_audio_pcm_cached_engine_go(&pcm_engine,hotcue_audio_target)) {
            hotcue_waiting=true;hotcue_audio_is_repeat=true;atomic_store(&hotcue_pending,true);
            invalidate_stream_anchor();
        }
    }
    uint64_t now=(uint64_t)esp_timer_get_time();
    uint64_t head=(uint64_t)pcm_engine.origin+stream_picola->source_micro/1000000;
    uint32_t duration=atomic_load(&stream_duration),rate=atomic_load(&stream_rate_request_ppm);
    djlink_audio_beat_jump_view_t view={.position=head<duration?(uint32_t)head:duration?duration-1:0,
        .duration=duration,.rate_ppm=rate,.frames=AUDIO_DMA_FRAMES,.now_us=(uint32_t)now,.loops=pcm_engine.loops,
        .paused=atomic_load(&stream_paused),.busy=pcm_engine.pending || (!atomic_load(&stream_paused) && pcm_engine.was_starved),
        .enabled=atomic_load(&pcm_enabled) && !atomic_load(&pcm_suspended) && !pcm_engine.scratching &&
            !pcm_engine.quiescing && !atomic_load(&stream_source_fault) && !atomic_load(&picola_fault) &&
            atomic_load(&pcm_engine.command_state)==0 && atomic_load(&hotcue_command)==0};
    djlink_audio_beat_jump_grid_t grid={stream_mp3,beat_next,beat_target};
    djlink_audio_beat_jump_event_t b=djlink_audio_beat_jump_step(&pcm_beat,view,&grid);
    uint32_t command=0;bool accepted=false;
    if(b.event==DJLINK_BEAT_FIRE) {
        if(b.offset) render_pcm_segment(samples,b.offset);
        command=pcm_next_id();
        djlink_audio_pcm_trace_event_t t={.epoch=pcm_engine.epoch,.id=command,.from=atomic_load(&stream_position),
            .target=b.target,.interest_from=atomic_load(&pcm_supply.interest_revision),
            .batch=pcm_prefetch.batch_count?pcm_prefetch.batch_id:0,.outstanding=pcm_supply.outstanding};
        accepted=command && djlink_audio_pcm_cached_engine_jump(&pcm_engine,b.target,command);
        t.result=accepted?(pcm_engine.pending?DJLINK_CACHED_PENDING:DJLINK_CACHED_OK):DJLINK_CACHED_BUSY;
        t.interest_to=atomic_load(&pcm_supply.interest_revision);t.risk=pcm_prefetch.risk;
        uint32_t at=(uint32_t)esp_timer_get_time();
        djlink_audio_pcm_trace_begin(&pcm_trace,t,accepted,at,at,atomic_load(&pcm_prepare_count),atomic_load(&pcm_cancel_count),atomic_load(&pcm_misses));
        if(accepted) {stream_fade=0;invalidate_stream_anchor();}
    }
    if(b.event) djlink_audio_pcm_trace_note(&pcm_trace,(djlink_audio_pcm_trace_event_t){
        .kind=DJLINK_PCM_TRACE_BEAT_BASE+b.event,.epoch=pcm_beat.epoch,.id=b.id,.from=view.position,.target=b.target,
        .result=accepted,.interest_from=b.trigger,.interest_to=(uint32_t)(b.direction+1),.batch=b.inputs,
        .outstanding=command,.dispatch_us=b.input_wait_us,.wait_us=b.quantize_wait_us});
    uint64_t distance=pcm_beat.trigger>view.position?pcm_beat.trigger-view.position:0;
    uint64_t deadline=rate?now+distance*1000000000ULL/(48ULL*rate):now;
    if(!phase_pending || pcm_beat.armed)
        djlink_audio_pcm_prefetch_preview(&pcm_prefetch,pcm_beat.target,pcm_beat.armed,deadline);
    unsigned offset=b.event==DJLINK_BEAT_FIRE?b.offset:0;
    render_pcm_segment(samples+offset*2,AUDIO_DMA_FRAMES-offset);
}

static bool phase_local_operation(void)
{
    return pcm_beat.armed || pcm_beat.deferred || atomic_load(&stream_source_fault) || atomic_load(&picola_fault) || atomic_load(&hotcue_command) || atomic_load(&hotcue_pending) ||
        atomic_load(&scratch_active) || atomic_load(&stream_paused) ||
        atomic_load(&pcm_engine.command_state) || pcm_engine.pending || pcm_engine.scratching || pcm_engine.quiescing;
}
static void render_stream(int16_t *samples,uint64_t reference_us,uint64_t output_frame)
{
    pcm_block=(djlink_audio_phase_block_t){0};
    pcm_rate_block.valid=false;
    bool owned=stream_fd<0 && atomic_load(&pcm_enabled) && !atomic_load(&pcm_suspended);
    operation_before(owned,reference_us,output_frame);
    djlink_audio_phase_grid_t grid;
    djlink_audio_phase_frame_t f={.now_us=reference_us,.block=&pcm_block,.output=samples};
    if(owned) {
        (void)djlink_audio_rate_block_capture(&pcm_rate_block,&pcm_engine,reference_us,output_frame,AUDIO_SAMPLE_RATE);
        (void)djlink_audio_phase_block_capture(&pcm_block,&pcm_engine,reference_us,output_frame);
        f.engine=&pcm_engine;f.candidate=djlink_audio_phase_resources_candidate(&pcm_phase_resources);
        if(djlink_audio_phase_resources_snapshot_grid(&pcm_phase_resources,&pcm_engine,&grid)) f.grid=&grid;
        f.local_operation=phase_local_operation();
    }
    phase_pending=phase_hook && phase_hook(phase_hook_context,&f);
    render_stream_body(samples);
    /* Suspend ACK transfers engine ownership to control. Drop borrowed pointers. */
    if(owned && atomic_load(&pcm_enabled) && !atomic_load(&pcm_suspended)) {
        if(pcm_block.valid) (void)djlink_audio_phase_block_finish(&pcm_block,&pcm_engine);
        f.local_operation=phase_local_operation();
    } else {pcm_block.valid=false;f.engine=NULL;f.candidate=NULL;f.grid=NULL;}
    f.after=true;f.now_us=(uint64_t)esp_timer_get_time();
    if(phase_hook && phase_hook(phase_hook_context,&f)) {
        atomic_fetch_add(&phase_commits,1);
        (void)djlink_audio_phase_resources_sync(&pcm_phase_resources,&pcm_engine,&stream_picola);
        uint32_t rate=pcm_engine.rate_ppm;
        atomic_store(&stream_rate_request_ppm,rate);atomic_store(&stream_rate_active_ppm,rate);
        atomic_store(&stream_rate_request,(rate+500)/1000);atomic_store(&stream_rate_active,(rate+500)/1000);
        atomic_store(&stream_origin,pcm_engine.origin);
        atomic_store(&stream_position,pcm_engine.origin+(uint32_t)(stream_picola->source_micro/1000000));
        pcm_block.valid=false;invalidate_stream_anchor();
    }
    if(f.engine && f.engine->fault) {
        atomic_store(&picola_fault,true);pcm_block.valid=false;invalidate_stream_anchor();
    }
    if(f.engine) (void)djlink_audio_rate_block_finish(&pcm_rate_block,&pcm_engine);
    else pcm_rate_block.valid=false;
    (void)djlink_audio_rate_block_observe(&pcm_rate_block,&pcm_rate_observation,&pcm_rate_observation);
    (void)djlink_audio_history_append(&pcm_rate_block,&pcm_rate_observation,&pcm_local_history);
    operation_after(f.engine!=NULL,reference_us,output_frame);
    if(phase_pending) {
        atomic_fetch_add(&phase_blocks,1);
        uint64_t elapsed=(uint64_t)esp_timer_get_time()-reference_us;
        if(elapsed>atomic_load(&phase_render_max_us)) atomic_store(&phase_render_max_us,elapsed>UINT32_MAX?UINT32_MAX:(uint32_t)elapsed);
    }
}
