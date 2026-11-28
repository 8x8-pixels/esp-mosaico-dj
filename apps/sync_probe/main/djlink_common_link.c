#include "djlink_phase_driver.h"
#include "djlink_audio_operation.h"
#include "djlink_rate.h"
#include "djlink_common_link.h"
#include "djlink_link_schedule.h"
#include "djlink_discovery.h"
#include "djlink_validation_link.h"
#include "djlink_gui_link.h"
#include "djlink_identity.h"
#include "djlink_pair_store.h"
#include "djlink_time.h"
#include "djlink_clock_map.h"
#include "djlink_follow.h"
#include "djlink_sync_run.h"
#include "djlink_sync_role.h"
#include "djlink_fixed_rate.h"
#include "djlink_sync_v3.h"
#include "djlink_sync_v7.h"
#include "djlink_evaluation_retry.h"
#include "djlink_audio_output.h"
#include "djlink_audio_sync_store.h"
#include "djlink_phase_capture.h"
#include "djlink_sync_diag.h"
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"

_Static_assert(CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU>=DJLINK_SYNC_V7_MIN_MTU,"MB v7 needs ATT MTU >=271");
_Static_assert(CONFIG_BT_NIMBLE_MSYS_2_BLOCK_SIZE>=DJLINK_SYNC_V7_SIZE+sizeof(struct os_mbuf)+sizeof(struct os_mbuf_pkthdr),
    "MB v7 needs a full-sized mbuf including headers");
#include "services/gatt/ble_svc_gatt.h"
#include <string.h>
#include <inttypes.h>

static djlink_phase_driver_t phase_driver;
static const ble_uuid128_t service = BLE_UUID128_INIT(7,0,0,0,0xa1,0x4d,0x88,0xa5,0xc1,0x4b,0x72,0x6e,0x21,0x4a,0x6f,0xb8);
static const ble_uuid128_t validation = BLE_UUID128_INIT(8,0,0,0,0xa1,0x4d,0x88,0xa5,0xc1,0x4b,0x72,0x6e,0x21,0x4a,0x6f,0xb8);
static uint8_t local[6], peer[6], own_type;
static uint16_t conn = BLE_HS_CONN_HANDLE_NONE, remote_handle;
static uint32_t attempt = 1;
static uint64_t deadline, retry_at, close_deadline;
static bool central, dialing, busy, started, closing, proposed_sent;
static djlink_validation_link_t link;
static struct ble_npl_callout tick;
static struct ble_npl_event progress_event;
static void poll(struct ble_npl_event *event);
/* NPL accepts owner/worker task calls and coalesces this fixed event;
 * execution reads current state, never callback-owned handles or payloads. */
static void request_progress(void)
{
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &progress_event);
}
static const char *tag = "djlink_pair";
static uint32_t reports, service_reports, valid_reports, stale_events;
// Boot loads once; only the NimBLE owner reads/replaces this RAM trust record afterwards.
static djlink_saved_pair_t saved_pair;
static QueueHandle_t pair_saves;

static void pair_save_worker(void *arg)
{
    (void)arg;
    for (;;) {
        djlink_saved_pair_t pair;
        if (xQueueReceive(pair_saves,&pair,portMAX_DELAY)!=pdTRUE) continue;
        esp_err_t rc=djlink_pair_store_save(&pair);
        if (rc==ESP_OK) ESP_LOGI(tag,"pair_saved peer=%02x:%02x:%02x:%02x:%02x:%02x",
            pair.peer[0],pair.peer[1],pair.peer[2],pair.peer[3],pair.peer[4],pair.peer[5]);
        else ESP_LOGW(tag,"pair_save_failed error=%s; approval active in RAM; persistence unconfirmed",esp_err_to_name(rc));
    }
}

static void remember_approved_peer(void)
{
    if (djlink_saved_pair_matches(&saved_pair,link.local,link.peer)) return;
    memcpy(saved_pair.local,link.local,6);memcpy(saved_pair.peer,link.peer,6);
    // Flash ownership belongs to the worker; only a bounded value copy occurs here.
    xQueueOverwrite(pair_saves,&saved_pair);
}

static uint64_t next_report;
static int adv_fields_rc, adv_start_rc, scan_start_rc;
static const ble_uuid128_t time_uuid = BLE_UUID128_INIT(9,0,0,0,0xa1,0x4d,0x88,0xa5,0xc1,0x4b,0x72,0x6e,0x21,0x4a,0x6f,0xb8);
static uint16_t time_handle;
static djlink_time_pending_t time_pending;
static djlink_time_frame_t server_time;
static uint32_t time_sequence, server_sequence;
static bool server_time_ready;
static uint64_t next_time, next_heartbeat, next_validation;
typedef struct {
    bool bind, wake;
    uint32_t attempt, session;
    djlink_clock_sample_t sample;
} clock_event_t;
static QueueHandle_t clock_events;
static uint32_t clock_drops;
static uint32_t clock_requests, clock_responses, clock_rejected;
static portMUX_TYPE clock_context_lock=portMUX_INITIALIZER_UNLOCKED;
static uint32_t desired_clock_attempt, desired_clock_session;
static bool clock_wake_pending; /* clock_context_lock; at most one queued wake. */
static void clock_wake(uint32_t owner_attempt, uint32_t session)
{
    clock_event_t event={.wake=true,.attempt=owner_attempt,.session=session};
    portENTER_CRITICAL(&clock_context_lock);
    bool enqueue=session && desired_clock_attempt==owner_attempt &&
        desired_clock_session==session && !clock_wake_pending;
    if(enqueue) clock_wake_pending=true;
    portEXIT_CRITICAL(&clock_context_lock);
    if(enqueue && xQueueSend(clock_events,&event,0)!=pdTRUE) {
        portENTER_CRITICAL(&clock_context_lock);
        clock_wake_pending=false;
        portEXIT_CRITICAL(&clock_context_lock);
        clock_drops++; /* Existing timed receive remains the fallback. */
    }
}
typedef struct {
    uint32_t session, token, generation;
    unsigned rate_ppm, base_ppm, state;
    uint64_t expires_us;
    djlink_sync_v3_t packet;
    djlink_phase_detail_t detail;
} sync_command_t;
static sync_command_t local_command, peer_command;
static djlink_sync_v7_t peer_deck;
static bool evaluation_retry;
static djlink_evaluation_retry_t evaluation_retry_state;
static uint64_t peer_deck_received, next_beat;
static bool deck_steady; /* clock_context_lock; clock owner publishes, host consumes. */
static uint64_t last_beat_start, deck_period_us=DJLINK_LINK_DECK_PERIOD_US; /* NimBLE owner. */
static bool peer_v7,beat_protocol_failed;
static uint64_t version_deadline;
static uint16_t beat_handle;
static uint32_t beat_sequence, peer_beat_sequence;
static uint32_t beat_requests, beat_responses;
#include "djlink_operation_link.inc"
static const ble_uuid128_t beat_uuid = BLE_UUID128_INIT(10,0,0,0,0xa1,0x4d,0x88,0xa5,0xc1,0x4b,0x72,0x6e,0x21,0x4a,0x6f,0xb8);

static djlink_sync_snapshot_t sync_query_scratch[2];
static djlink_rate_observation_t sync_query_observation[2];
static void deck_frame(const djlink_gui_deck_view_t *d,unsigned reader,uint32_t session,uint32_t sequence,uint64_t now,
    djlink_sync_v7_t *out)
{

    unsigned n=reader==DJLINK_SYNC_READER_CLOCK?0:1;
    unsigned result=djlink_audio_output_sync_observe(reader,d->generation,0,&sync_query_scratch[n],&sync_query_observation[n]);
    const djlink_sync_snapshot_t *v=&sync_query_scratch[n];
    const djlink_rate_observation_t *o=&sync_query_observation[n];
    bool context=result!=DJLINK_LOCAL_PHASE_CONTEXT && v->app_generation==d->generation && !d->source_changing;
    *out=(djlink_sync_v7_t){0};
    djlink_sync_v3_t *f=&out->base.deck;
    *f=(djlink_sync_v3_t){.session=session,.sequence=sequence,.generation=d->generation,.token=d->sync_token,
        .local_us=now,.bpm_x100=context?o->bpm_x100:0,
        .transport_epoch=context?v->transport_epoch:0,.rate_ppm=context && v->requested_rate_ppm?v->requested_rate_ppm:1000000,
        .flags=d->sync_requested?4u:0};
    bool playing=context && f->transport_epoch && (v->flags&DJLINK_SYNC_SOURCE_READY) &&
        !(v->flags&(DJLINK_SYNC_SOURCE_PAUSED|DJLINK_SYNC_SOURCE_SCRATCH|DJLINK_SYNC_SOURCE_FAULT|DJLINK_SYNC_SOURCE_CHANGING));
    if(playing) f->flags|=1;
    djlink_sync_v5_attach(&out->base,result==DJLINK_LOCAL_PHASE_OK && context?o:NULL);
    portENTER_CRITICAL(&clock_context_lock);
    memcpy(&out->current,&operation_packet.current,sizeof(*out)-offsetof(djlink_sync_v7_t,current));
    portEXIT_CRITICAL(&clock_context_lock);
    if(d->has_phase_result && d->phase_result.session==session) {
        f->kind=DJLINK_V3_RESULT;f->context=d->phase_result.context;f->payload=d->phase_result.payload;
        out->bind=d->phase_detail.bind;out->capture_reason=d->phase_detail.reason;
    }
}
static uint64_t mapped_time(double t)
{return isfinite(t) && t>=1 && t<(double)INT64_MAX?(uint64_t)llround(t):0;}
static void follow_update(const djlink_clock_map_estimate_t *estimate,uint32_t owner_attempt,uint32_t session,uint64_t now,bool observation_ready)
{
    static uint32_t previous_attempt,previous_session;
    static bool previous_local_sync,previous_peer_sync;
    static unsigned master;
    static uint64_t next_update,report_at;
    static djlink_phase_capture_t captures[2];
    static djlink_sync_run_t running[2];
#if DJLINK_SYNC_FIXED_RATE
    static djlink_fixed_rate_t fixed;
#endif
    static unsigned previous_states[2],running_master;
    if(!session || previous_attempt!=owner_attempt || previous_session!=session) {
        previous_attempt=owner_attempt;previous_session=session;master=0;next_update=0;
#if DJLINK_SYNC_FIXED_RATE
        fixed=(djlink_fixed_rate_t){0};
#endif
        memset(captures,0,sizeof(captures));memset(running,0,sizeof(running));memset(previous_states,0,sizeof(previous_states));previous_local_sync=previous_peer_sync=false;
        operation_issued=(djlink_sync_v7_t){0};operation_issued_master=0;operation_capture_reason=0;
        evaluation_retry=false;evaluation_retry_state.since_us=0;
        if(!session) return;
    }
    if(!observation_ready && !evaluation_retry && now<next_update) return;
    next_update=now+250000;
    static djlink_gui_deck_view_t lv;
    static djlink_sync_v7_t local_frame,peer_frame;
    if(!djlink_gui_deck_view(&lv)) return;
    deck_frame(&lv,DJLINK_SYNC_READER_CLOCK,session,1,now,&local_frame);
    djlink_sync_v3_t local_view=local_frame.base.deck;local_view.flags&=7u;
    portENTER_CRITICAL(&clock_context_lock);
    peer_frame=peer_deck;
    uint64_t received=peer_deck_received;bool version=peer_v7;
    portEXIT_CRITICAL(&clock_context_lock);
    djlink_sync_v3_t peer_view=peer_frame.base.deck;peer_view.flags&=7u;
    bool fresh=version && peer_view.session==session && received && now>=received && now-received<=1000000;
    /* A packet age limit cannot change musical roles. Retain the last intent
     * in this session; fresh/operation gates still prohibit new capture rights. */
    bool ls=lv.sync_requested,ps=version && peer_view.session==session && (peer_view.flags&4);
    if(ls && !ps) master=2;
    else if(!ls && ps) master=1;
    else if(ls && ps) {
        bool lr=ls&&!previous_local_sync,pr=ps&&!previous_peer_sync;
        if(lr && !pr) master=2;else if(pr || !master) master=1;
    } else master=0;
#if DJLINK_SYNC_FIXED_RATE
    if((fixed.active || fixed.ended) && operation_issued_master) master=operation_issued_master;
#endif
    if(master!=running_master) {
        memset(running,0,sizeof(running));memset(captures,0,sizeof(captures));running_master=master;
    }
    previous_local_sync=ls;previous_peer_sync=ps;
    bool detached=master && djlink_sync_run_detached(&running[master-1],
        master==1?&local_view:&peer_view,master==1?&peer_view:&local_view,fresh);
    bool operation_ready=operation_follow(session,detached?0:master,&local_frame,&peer_frame,fresh);
    operation_result(&local_frame,&peer_frame);
    const djlink_clock_map_estimate_t *clock=estimate;
    bool allowed=djlink_clock_map_recent(estimate) && fresh;
    double a=allowed?clock->a:1,peer_age=fresh?(double)(now-received):2000000;
    if(allowed && !djlink_clock_map_age(clock,peer_view.local_us,now,&peer_age)) allowed=false;
    djlink_follow_anchor_t la={.native_bpm=local_view.bpm_x100/100.0,
        .effective_bpm=local_view.bpm_x100/100.0*local_view.rate_ppm/1000000.0,.rate_ppm=local_view.rate_ppm,
        .playing=(local_view.flags&1)!=0};
    djlink_follow_anchor_t pa={.phase=peer_view.phase/4294967296.0,
        .native_bpm=peer_view.bpm_x100/100.0/a,.effective_bpm=peer_view.bpm_x100/100.0/a*peer_view.rate_ppm/1000000.0,
        .rate_ppm=peer_view.rate_ppm,.playing=fresh && (peer_view.flags&1)};
    static djlink_rate_observation_t evaluated;
    unsigned evaluation=DJLINK_LOCAL_PHASE_UNAVAILABLE;
    double mapped;
    uint64_t reference=allowed && djlink_clock_map_to_master(clock,peer_view.local_us,&mapped)?mapped_time(mapped):0;
    if(allowed && reference && reference<=now && now<=reference+1000000 &&
       local_frame.base.observation.valid && peer_frame.base.observation.phase_valid && la.playing && pa.playing)
        evaluation=djlink_audio_output_sync_observe(DJLINK_SYNC_READER_CLOCK,lv.generation,reference,&sync_query_scratch[0],&evaluated);
    if(evaluation==DJLINK_LOCAL_PHASE_OK &&
       (evaluated.source_epoch!=local_frame.base.observation.source_epoch || evaluated.transport_epoch!=local_frame.base.observation.transport_epoch))
        evaluation=DJLINK_LOCAL_PHASE_CONTEXT;
    if(allowed && reference>now && reference<=now+6000 && local_frame.base.observation.valid && peer_frame.base.observation.phase_valid)
        evaluation=DJLINK_LOCAL_PHASE_FUTURE;
    if(evaluation==DJLINK_LOCAL_PHASE_UNAVAILABLE) {
        if(!allowed) evaluation=DJLINK_LOCAL_PHASE_CLOCK;
        else if(!reference || reference>now+6000 || (reference<=now && now-reference>1000000)) evaluation=DJLINK_LOCAL_PHASE_REFERENCE;
        else if(!local_frame.base.observation.valid) evaluation=DJLINK_LOCAL_PHASE_LOCAL_POINT;
        else if(!peer_frame.base.observation.phase_valid) evaluation=DJLINK_LOCAL_PHASE_PEER_PHASE;
        else if(!la.playing || !pa.playing) evaluation=DJLINK_LOCAL_PHASE_NOT_PLAYING;
    }
    if(evaluation==DJLINK_LOCAL_PHASE_OK) {
        la.phase=evaluated.phase_q32/4294967296.0;la.native_bpm=evaluated.bpm_x100/100.0;
        la.rate_ppm=evaluated.rate_ppm;la.effective_bpm=la.native_bpm*la.rate_ppm/1000000.0;
        la.phase_valid=pa.phase_valid=true;evaluation_retry=false;evaluation_retry_state.since_us=0;
    } else {
        bool transient=evaluation==DJLINK_LOCAL_PHASE_FUTURE || evaluation==DJLINK_LOCAL_PHASE_BUSY;
        bool same=false;
        if(master && allowed && transient) {
            const djlink_phase_capture_t *c=&captures[master-1];
            const djlink_sync_v3_t *m=master==1?&local_view:&peer_view,*f=master==1?&peer_view:&local_view;
            same=!c->session || (c->session==session && c->token==f->token && c->generation==f->generation &&
                c->master_generation==m->generation && c->master_token==m->token && c->master_epoch==m->transport_epoch &&
                (!c->applied.state || c->applied.post_epoch==f->transport_epoch));
        }
        if(djlink_evaluation_defer(&evaluation_retry_state,now,same)) {evaluation_retry=true;return;}
        evaluation_retry=false;
    }
    static unsigned previous_evaluation;
    if(evaluation!=previous_evaluation && evaluation!=DJLINK_LOCAL_PHASE_OK) {
        ESP_LOGI("djlink_pair_sync","evaluation_failure at_us=%" PRIu64 " session=%08" PRIx32
            " token=%" PRIu32 " result=%u reference_us=%" PRIu64 " local_flags=%u peer_flags=%u",
            now,session,lv.sync_token,evaluation,reference,(unsigned)local_view.flags,(unsigned)peer_view.flags);
    }
    previous_evaluation=evaluation;
    bool ready=djlink_clock_map_recent(estimate);
    unsigned conditions[2]={
        djlink_sync_loss_conditions(&captures[0],&local_view,&peer_view,&la,&pa,ready,fresh,allowed,now),
        djlink_sync_loss_conditions(&captures[1],&peer_view,&local_view,&pa,&la,ready,fresh,allowed,now)};
    if(evaluation!=DJLINK_LOCAL_PHASE_OK && la.playing && pa.playing)
        {conditions[0]|=DJLINK_LOSS_EVALUATION;conditions[1]|=DJLINK_LOSS_EVALUATION;}
    sync_command_t lc={.session=session,.token=lv.sync_token,.generation=lv.generation,.expires_us=now+1000000},
        pc={.session=session,.token=peer_view.token,.generation=peer_view.generation,.expires_us=now+1000000};
    if(master) {
        bool local_master=master==1;
        uint64_t follower_now=local_master?(djlink_clock_map_to_peer(clock,now,&mapped)?mapped_time(mapped):0):now;
        if(local_master && !allowed && fresh) follower_now=peer_view.local_us;
        uint64_t target_reference=local_master?peer_view.local_us:reference;
        djlink_phase_capture_input_t input={.master=local_master?local_view:peer_view,
            .follower=local_master?peer_view:local_view,.master_anchor=local_master?la:pa,
            .follower_anchor=local_master?pa:la,.now_us=now,.follower_now_us=follower_now,
            .target_reference_us=allowed?target_reference:0,.target_observed_us=peer_view.local_us,
            .target_phase_q32=(uint32_t)((local_master?la.phase:pa.phase)*4294967296.0),
            .target_bpm=local_master?la.effective_bpm*a:pa.effective_bpm,.phase_allowed=allowed};
        /* Musical base uses native BPM and actual adopted rate, not CPU-clock
         * slope or extrapolated phase. Clock mapping is for the Hard target. */
        input.master_anchor.effective_bpm=input.master.bpm_x100/100.0*input.master.rate_ppm/1000000.0;
        input.follower_anchor.native_bpm=input.follower.bpm_x100/100.0;
        djlink_capture_grant_t grant;
        djlink_follow_result_t eligibility=djlink_follow_base(&input.master_anchor,&input.follower_anchor);
    #if DJLINK_SYNC_FIXED_RATE
        if(fixed.ended && fixed.follower_token && input.follower.token!=fixed.follower_token)
            fixed=(djlink_fixed_rate_t){0};
#endif
        bool eligible=!detached && operation_ready && allowed && la.phase_valid && pa.phase_valid && la.playing && pa.playing &&
            local_frame.epoch==local_view.transport_epoch && peer_frame.epoch==peer_view.transport_epoch &&
            eligibility.available && !eligibility.range_error && input.target_reference_us &&
            follower_now>=input.target_reference_us && isfinite(input.target_bpm) && input.target_bpm>0 && input.target_bpm<=1000;
        if(
#if DJLINK_SYNC_FIXED_RATE
           !fixed.active && !fixed.ended &&
#endif
           djlink_recapture_step(&operation_capture,follower_now,eligible,&grant)) {
            operation_issued_master=master;operation_capture_reason=grant.reason;
            ESP_LOGI("djlink_pair_sync","recapture_request id=%" PRIu32 " reason=%u token=%" PRIu32 " at_us=%" PRIu64,
                grant.id,(unsigned)grant.reason,input.follower.token,follower_now);
        }
        input.capture_id=operation_capture.id;
        input.no_capture=operation_capture.state!=DJLINK_RECAP_PREPARING;
        if(operation_capture.cancel && operation_capture.state==DJLINK_RECAP_PREPARING && operation_issued_master==master)
            captures[master-1].terminal=true;
        djlink_phase_capture_t *capture=&captures[master-1];
        const djlink_sync_v7_t *mf=local_master?&local_frame:&peer_frame;
        const djlink_sync_v7_t *ff=local_master?&peer_frame:&local_frame;
        djlink_sync_v3_t phase=djlink_phase_capture_step(capture,&input);
        bool hard_waiting=operation_capture.pending ||
            (operation_capture.state==DJLINK_RECAP_PREPARING && !capture->applied.state);
        djlink_sync_v3_t command=djlink_sync_run_step(&running[master-1],mf,ff,capture,
            hard_waiting,fresh,&input.master_anchor,&input.follower_anchor,follower_now);
        if(!detached && phase.kind==DJLINK_V3_PHASE) command=phase;
#if DJLINK_SYNC_FIXED_RATE
        if(!fixed.active && !fixed.ended && capture->applied.state==DJLINK_V3_APPLIED &&
           ff->base.deck.transport_epoch==capture->applied.post_epoch) {
            djlink_fixed_rate_start(&fixed,mf,ff,&capture->phase,&capture->applied);
            if(fixed.active) ESP_LOGI("djlink_pair_sync","fixed_rate start capture=%" PRIu32 " base_ppm=%" PRIu32
                " nudge_ppm=0",fixed.capture,fixed.base);
        }
        if(fixed.active || fixed.ended) {
            bool was_active=fixed.active;
            bool active=djlink_fixed_rate_continue(&fixed,mf,ff,fresh);
            if(was_active && !active)
                ESP_LOGI("djlink_pair_sync","fixed_rate end capture=%" PRIu32 " reason=operation_or_context",fixed.capture);
            command=input.master;command.kind=DJLINK_V3_RATE;
            command.context=(djlink_sync_v3_context_t){.master_generation=input.master.generation,
                .master_epoch=input.master.transport_epoch,.follower_generation=input.follower.generation,
                .follower_token=input.follower.token,.follower_epoch=input.follower.transport_epoch,
                .base_ppm=fixed.base};
            memset(&command.payload,0,sizeof(command.payload));
            command.payload.rate=(djlink_sync_v3_rate_t){fixed.base,active?running[master-1].state:0u,
                follower_now,follower_now+1000000,input.master.token};
        }
#endif
        if(command.kind==DJLINK_V3_PHASE && operation_capture.id && operation_issued_master==master) {
            operation_issued=(djlink_sync_v7_t){.base={.deck=command},.bind=operation_capture.bind,.capture_reason=operation_capture_reason};
        }
        sync_command_t *c=local_master?&pc:&lc;
        sync_command_t *role=local_master?&lc:&pc;
        role->state=DJLINK_UI_SYNC_MASTER;
        if(!local_master) role->packet=djlink_sync_role_packet(&peer_view,&local_view,peer_view.local_us);
        c->packet=command;c->state=running[master-1].state;
        if(command.kind==DJLINK_V3_PHASE) c->detail=(djlink_phase_detail_t){.bind=operation_capture.bind,.reason=operation_capture_reason};
        if(command.kind==DJLINK_V3_PHASE) {
            c->state=command.payload.phase.operation==DJLINK_V3_CANCEL?DJLINK_UI_SYNC_WAITING:DJLINK_UI_SYNC_ACQUIRING;
            c->expires_us=command.payload.phase.expires_us;
            /* Local command expiry is already in Central/Follower time. Peer
             * packet uses Follower time; NimBLE lifetime stays Central-local. */
            if(local_master) c->expires_us=now+1000000;
        } else if(command.kind==DJLINK_V3_RATE) {
            c->state=command.payload.rate.state;c->rate_ppm=command.payload.rate.rate_ppm;c->base_ppm=command.context.base_ppm;
        }
        if(now>=report_at) {
            report_at=now+2000000;
#if DJLINK_SYNC_FIXED_RATE
            ESP_LOGI("djlink_pair_sync","fixed_rate status active=%u ended=%u capture=%" PRIu32
                " base_ppm=%" PRIu32 " nudge_ppm=0 master_adopted=%" PRIu32 " follower_adopted=%" PRIu32,
                (unsigned)fixed.active,(unsigned)fixed.ended,fixed.capture,fixed.base,
                mf->base.observation.valid?mf->base.observation.rate_ppm:0,
                ff->base.observation.valid?ff->base.observation.rate_ppm:0);
#endif
            ESP_LOGI("djlink_pair_sync","sync_v7 session=%08" PRIx32 " master=%u kind=%u state=%u revision=%" PRIu32
                " rate_ppm=%u base_ppm=%u applied=%u operating=%u mapped=%u master_age_us=%.1f follower_age_us=%.1f",session,master,(unsigned)command.kind,c->state,
                command.context.revision,c->rate_ppm,c->base_ppm,(unsigned)(captures[master-1].applied.state==DJLINK_V3_APPLIED),
                (unsigned)running[master-1].aligned,(unsigned)clock->available,local_master?(double)((int64_t)now-(int64_t)local_view.local_us):peer_age,
                local_master?peer_age:(double)((int64_t)now-(int64_t)local_view.local_us));
            ESP_LOGI("djlink_pair_sync","sync_evaluation reference_us=%" PRIu64 " result=%u local_adoption=%" PRIu32
                " peer_adoption=%" PRIu32 " local_source=%" PRIu32 " peer_source=%" PRIu32 " deferred=%" PRIu32,
                reference,evaluation,local_frame.base.observation.adoption_sequence,peer_frame.base.observation.adoption_sequence,
                local_frame.base.observation.source_epoch,peer_frame.base.observation.source_epoch,evaluation_retry_state.deferred);
        }
    }
    operation_result(&local_frame,&peer_frame);
    if(operation_capture.cancel && operation_capture.state==DJLINK_RECAP_PREPARING &&
       operation_issued_master && operation_issued_master!=master && operation_issued.base.deck.kind==DJLINK_V3_PHASE) {
        sync_command_t *cancel=operation_issued_master==2?&lc:&pc;
        cancel->packet=operation_issued.base.deck;cancel->packet.payload.phase.operation=DJLINK_V3_CANCEL;
        cancel->session=session;cancel->token=cancel->packet.context.follower_token;
        cancel->generation=cancel->packet.context.follower_generation;
        cancel->detail=(djlink_phase_detail_t){.bind=operation_issued.bind,.reason=operation_issued.capture_reason};
        cancel->expires_us=now+1000000;
    }
    portENTER_CRITICAL(&clock_context_lock);
    bool published=desired_clock_attempt==owner_attempt && desired_clock_session==session;
    if(published) {
        local_command=lc;peer_command=pc;
        deck_steady=master && running[master-1].aligned && !operation_capture.pending &&
            operation_capture.state!=DJLINK_RECAP_PREPARING;
    }
    portEXIT_CRITICAL(&clock_context_lock);
    if(published) {
        for(unsigned n=0;n<2;n++) {
            const sync_command_t *c=n?&lc:&pc;
            unsigned state=c->packet.kind==DJLINK_V3_NONE && c->state!=DJLINK_UI_SYNC_MASTER?DJLINK_UI_SYNC_WAITING:c->state;
            if(previous_states[n]==DJLINK_UI_SYNC_SYNCED && state!=DJLINK_UI_SYNC_SYNCED) {
                const djlink_sync_v3_t *m=n?&peer_view:&local_view,*f=n?&local_view:&peer_view;
                const djlink_follow_anchor_t *ma=n?&pa:&la,*fa=n?&la:&pa;
                unsigned flags=djlink_sync_loss_output(conditions[n],master==n+1,c->packet.kind,c->state);
                djlink_gui_sync_context_t context={.at_us=now,.session=session,.token=f->token,
                    .master_generation=m->generation,.master_epoch=m->transport_epoch,
                    .follower_generation=f->generation,.follower_epoch=f->transport_epoch,
                    .conditions=flags,.kind=c->packet.kind,.state=state,.controller_operating=running[n].aligned,
                    .master_flags=m->flags,.follower_flags=f->flags,.error_valid=false,
                    .error_us=0,
                    .master_age_us=djlink_sync_diag_number(ma->age_us),.follower_age_us=djlink_sync_diag_number(fa->age_us),
                    .clock_ready=ready,.peer_fresh=fresh,.follower_local=n!=0};
                (void)djlink_gui_sync_context_publish(&context);
            }
            previous_states[n]=state;
        }
        request_progress();
    }
}

/* Main Clock owner retains one window/map across ordinary observation gaps.
 * Formatting is off the worker's main frame; no per-sample UART stream. */
static __attribute__((noinline)) void report_clock_map(uint32_t attempt,uint64_t now,const djlink_clock_map_estimate_t *e)
{
    ESP_LOGI("djlink_pair_clock","clock_map at_us=%" PRIu64 " session=%08" PRIx32 " attempt=%" PRIu32
        " available=%u observations=%" PRIu32 " rejected=%" PRIu32 " points=%u used=%u"
        " span_us=%" PRIu64 " sample_age_us=%" PRIu64 " fit_us=%" PRIu64
        " min_rtt_us=%u drift_ppm=%.3f residual_us=%.1f stack_free=%u",
        now,e->session,attempt,(unsigned)e->available,e->observations,e->rejected,e->points,e->used,
        e->span_us,e->age_us,e->fit_us,e->min_rtt_us,(e->a-1)*1000000,e->residual_us,
        (unsigned)uxTaskGetStackHighWaterMark(NULL));
}
static void clock_worker(void *arg)
{
    ESP_LOGI("djlink_pair_sync","sync_mode=%s",DJLINK_SYNC_FIXED_RATE?"fixed_rate_experiment":"base_only");
    (void)arg;
    static djlink_clock_map_t model;
    static djlink_clock_map_estimate_t estimate;
    uint32_t owner_attempt=0,owner_session=0;
    uint64_t report_at=0;
    bool reported_available=false;
    for(;;) {
        clock_event_t event;
        bool received=xQueueReceive(clock_events,&event,pdMS_TO_TICKS(evaluation_retry?10:250))==pdTRUE;
        portENTER_CRITICAL(&clock_context_lock);
        if(received && event.wake) clock_wake_pending=false;
        uint32_t target_attempt=desired_clock_attempt,target_session=desired_clock_session;
        portEXIT_CRITICAL(&clock_context_lock);
        if(owner_attempt!=target_attempt || owner_session!=target_session) {
            owner_attempt=target_attempt;owner_session=target_session;
            djlink_clock_map_reset(&model,owner_session);report_at=0;reported_available=false;
        }
        if(received && !event.bind && !event.wake && event.attempt==owner_attempt && event.session==owner_session && owner_session)
            (void)djlink_clock_map_add(&model,&event.sample);
        uint64_t now=(uint64_t)esp_timer_get_time();
        bool observation_ready=received && event.wake && event.attempt==owner_attempt && event.session==owner_session;
        estimate=djlink_clock_map_snapshot(&model,now);
        follow_update(&estimate,owner_attempt,owner_session,now,observation_ready);
        if(owner_session && (now>=report_at || estimate.available!=reported_available)) {
            report_clock_map(owner_attempt,now,&estimate);report_at=now+5000000;
            reported_available=estimate.available;
        }
    }
}
static bool clock_bind(uint32_t session)
{
    time_pending=(djlink_time_pending_t){.session=session}; time_sequence=server_sequence=0;
    server_time_ready=false; next_time=next_heartbeat=next_validation=0;
    next_beat=last_beat_start=0;deck_period_us=DJLINK_LINK_DECK_PERIOD_US;beat_sequence=peer_beat_sequence=0;
    clock_event_t event={.bind=true,.attempt=attempt,.session=central?session:0};
    portENTER_CRITICAL(&clock_context_lock);
    desired_clock_attempt=event.attempt; desired_clock_session=event.session;deck_steady=false;
    local_command=(sync_command_t){0};peer_command=(sync_command_t){0};
    peer_deck=(djlink_sync_v7_t){0};peer_deck_received=0;peer_v7=false;beat_protocol_failed=false;version_deadline=(uint64_t)esp_timer_get_time()+3000000;
    portEXIT_CRITICAL(&clock_context_lock);
    // Context invalidation must succeed even when the observation queue is full.
    if (xQueueSend(clock_events,&event,0)!=pdTRUE) clock_drops++;
    return true;
}
static int gap(struct ble_gap_event *, void *);

static uint64_t now_us(void) { return (uint64_t)esp_timer_get_time(); }
static void status(djlink_ui_link_state_t state)
{
    portENTER_CRITICAL(&clock_context_lock);
    bool version=peer_v7;
    portEXIT_CRITICAL(&clock_context_lock);
    if(state==DJLINK_UI_LINK_CONNECTED && !version) state=DJLINK_UI_LINK_VERIFYING;
    djlink_gui_link_view_t view = {.state=state,.attempt=attempt};
    djlink_gui_deck_view_t deck={0};
    if (state==DJLINK_UI_LINK_CONNECTED && djlink_gui_deck_view(&deck) && deck.sync_requested) view.sync=DJLINK_UI_SYNC_WAITING;
    portENTER_CRITICAL(&clock_context_lock);
    sync_command_t command=local_command;
    portEXIT_CRITICAL(&clock_context_lock);
    view.diagnostic=(djlink_ui_sync_command_diag_t){.session=command.session,.active_session=link.model.session,
        .kind=command.packet.kind,.token=command.token,.generation=command.generation,
        .master_epoch=command.packet.context.master_epoch,.follower_epoch=command.packet.context.follower_epoch,
        .packet_generation=command.packet.generation,.packet_epoch=command.packet.transport_epoch,
        .packet_flags=command.packet.flags,.expires_us=command.expires_us};
    if (state==DJLINK_UI_LINK_CONNECTED && command.session==link.model.session && now_us()<command.expires_us) {
        view.sync=(djlink_ui_sync_state_t)command.state;view.sync_rate_ppm=command.rate_ppm;view.sync_base_rate_ppm=command.base_ppm;
        view.sync_token=command.token;view.track_generation=command.generation;view.command_expires_us=command.expires_us;
        view.has_phase=command.packet.kind==DJLINK_V3_PHASE;view.phase_command=command.packet;
        view.phase_detail=command.detail;
    }
    portENTER_CRITICAL(&clock_context_lock);
    view.result_ack=central?local_result_ack:peer_deck.result_ack;
    view.revision_ack=central?local_revision_ack:peer_deck.revision_ack;
    view.state_ack=central?local_state_ack:peer_deck.state_ack;
    portEXIT_CRITICAL(&clock_context_lock);
    memcpy(view.peer,peer,6); djlink_gui_link_publish(&view);
}
static void close_link(void)
{
    closing = true; status(DJLINK_UI_LINK_FAILED);
    clock_bind(0);
    close_deadline=now_us()+UINT64_C(3000000);
    if (conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);
}
static bool current(uint16_t handle, void *context)
{ return !closing && conn == handle && (uintptr_t)context == attempt; }
static void report_connection(void)
{
    struct ble_gap_conn_desc desc;
    if (conn!=BLE_HS_CONN_HANDLE_NONE && !ble_gap_conn_find(conn,&desc))
        ESP_LOGI(tag,"connection role=%s ci_units=%u ci_us=%u latency=%u supervision_ms=%u mtu=%u",
            desc.role==BLE_GAP_ROLE_MASTER?"central":"peripheral",desc.conn_itvl,
            desc.conn_itvl*1250,desc.conn_latency,desc.supervision_timeout*10,ble_att_mtu(conn));
}

static bool receive(struct os_mbuf *om)
{
    uint8_t data[DJLINK_VALIDATION_SIZE]; unsigned actions;
    if (OS_MBUF_PKTLEN(om)!=sizeof(data) || os_mbuf_copydata(om,0,sizeof(data),data)) return false;
    if (!link.expires_us) {
        djlink_validation_frame_t frame;
        if (central || !djlink_validation_decode(data,sizeof(data),&frame) || frame.kind!=DJLINK_VALIDATE_IDENTITY ||
            memcmp(frame.receiver,local,6)) return false;
        memcpy(peer,frame.sender,6);
        if (!djlink_validation_link_begin(&link,local,peer,DJLINK_PEER_ROLE_PERIPHERAL,attempt,deadline)) return false;
    }
    bool ok = djlink_validation_link_receive(&link,attempt,data,sizeof(data),now_us(),&actions);
    if (ok && djlink_saved_pair_approve(&saved_pair,&link,attempt,now_us()))
        ESP_LOGI(tag,"pair_auto_approved attempt=%" PRIu32,attempt);
    if (ok && link.model.state==DJLINK_CONN_CONNECTED) {
        // Only a frame carrying this session refreshes peer liveness.
        djlink_validation_frame_t frame;
        if (djlink_validation_decode(data,sizeof(data),&frame) && frame.session==link.model.session) {
            deadline=now_us()+UINT64_C(3000000); link.expires_us=deadline;
        }
    }
    // Bind the approved session to the clock owner before publishing LINK.
    if (actions & DJLINK_CONN_ACT_READY) {
        if (!clock_bind(link.model.session)) { close_link(); return false; }
        status(DJLINK_UI_LINK_CONNECTED);
    }
    if (ok) request_progress();
    return ok;
}
static int access_time(uint16_t handle,uint16_t attr,struct ble_gatt_access_ctxt *ctxt,void *arg)
{
    uint64_t t2=now_us();
    (void)attr; (void)arg;
    if (closing || central || handle!=conn || t2>=deadline ||
        !djlink_connection_model_allows(&link.model,attempt,link.model.session)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    if (ctxt->op==BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t data[DJLINK_TIME_REQ_SIZE]; djlink_time_frame_t frame;
        if (OS_MBUF_PKTLEN(ctxt->om)!=sizeof(data) || os_mbuf_copydata(ctxt->om,0,sizeof(data),data) ||
            !djlink_time_decode(data,sizeof(data),&frame) ||
            !djlink_time_request_valid(&frame,link.model.session,server_sequence)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        server_sequence=frame.sequence; frame.kind=DJLINK_TIME_RESP; frame.t2=t2; clock_requests++;
        server_time=frame; server_time_ready=true; return 0;
    }
    if (ctxt->op==BLE_GATT_ACCESS_OP_READ_CHR && server_time_ready) {
        uint8_t data[DJLINK_TIME_RESP_SIZE]; server_time.t3=now_us();
        djlink_time_encode(data,&server_time); server_time_ready=false;
        clock_responses++;
        return os_mbuf_append(ctxt->om,data,sizeof(data)) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
}
static bool beat_encode(uint8_t data[DJLINK_SYNC_V7_SIZE])
{
    if(beat_sequence>=UINT32_MAX-1 || !djlink_sync_v7_mtu_valid(ble_att_mtu(conn))) return false;
    static djlink_gui_deck_view_t deck;
    static djlink_sync_v7_t wire;
    operation_refresh();
    memset(&deck,0,sizeof(deck));djlink_gui_deck_view(&deck);
    deck_frame(&deck,DJLINK_SYNC_READER_BLE,link.model.session,++beat_sequence,now_us(),&wire);
    djlink_sync_v3_t *f=&wire.base.deck;
    portENTER_CRITICAL(&clock_context_lock);
    sync_command_t command=peer_command;bool version=peer_v7;
    portEXIT_CRITICAL(&clock_context_lock);
    if(!version || central) {
        f->kind=DJLINK_V3_NONE;f->context=(djlink_sync_v3_context_t){0};memset(&f->payload,0,sizeof(f->payload));
        wire.bind=(djlink_capture_bind_t){0};wire.capture_reason=0;
    }
    if(central && version && command.session==f->session && now_us()<command.expires_us && command.packet.kind) {
        bool cancel=command.packet.kind==DJLINK_V3_PHASE && command.packet.payload.phase.operation==DJLINK_V3_CANCEL;
        uint32_t token=command.packet.kind==DJLINK_V3_PHASE?command.packet.payload.phase.master_token:command.packet.payload.rate.master_token;
        bool role=djlink_sync_master_notice(&command.packet) &&
            command.packet.context.follower_generation==f->generation && command.packet.context.follower_epoch==f->transport_epoch &&
            command.packet.context.follower_token==f->token;
        if(cancel || role || (!djlink_sync_master_notice(&command.packet) && command.packet.context.master_generation==f->generation &&
            command.packet.context.master_epoch==f->transport_epoch && token==f->token))
            {
                f->kind=command.packet.kind;f->context=command.packet.context;f->payload=command.packet.payload;
                if(f->kind==DJLINK_V3_PHASE) {wire.bind=command.detail.bind;wire.capture_reason=command.detail.reason;}
            }
    }
    bool encoded=djlink_sync_v7_encode(data,&wire);
    if(!encoded) ESP_LOGW(tag,"MB v7 tx_reject kind=%u current=%" PRIu32 " epoch=%" PRIu32,
        (unsigned)wire.base.deck.kind,wire.current,wire.epoch);
    static uint32_t logged_current=UINT32_MAX,logged_flags,logged_epoch,logged_ack,logged_session,logged_event;
    if(encoded && (logged_session!=wire.base.deck.session || logged_current!=wire.current ||
       logged_flags!=wire.state_flags || logged_epoch!=wire.epoch || logged_ack!=wire.result_ack || logged_event!=wire.event.sequence)) {
        logged_session=wire.base.deck.session;logged_current=wire.current;logged_flags=wire.state_flags;
        logged_epoch=wire.epoch;logged_ack=wire.result_ack;logged_event=wire.event.sequence;
        ESP_LOGI("djlink_pair_sync","operation_ctx session=%08" PRIx32 " current=%" PRIu32
            " flags=%u epoch=%" PRIu32 " barrier=%" PRIu32
            " event=%" PRIu32 " parent=%" PRIu32 " reason=%u stage=%u event_epoch=%" PRIu32 " event_us=%" PRIu64
            " event_ack=%" PRIu32 " result_ack=%" PRIu32,
            logged_session,wire.current,(unsigned)wire.state_flags,wire.epoch,wire.barrier,
            wire.event.sequence,wire.event.parent,(unsigned)wire.event.reason,(unsigned)wire.event.stage,wire.event.epoch,
            wire.event.reference_us,wire.event_ack,wire.result_ack);
    }
    if(encoded && wire.event.sequence) {
        portENTER_CRITICAL(&clock_context_lock);
        if(wire.event.sequence>operation_sent) operation_sent=wire.event.sequence;
        portEXIT_CRITICAL(&clock_context_lock);
    }
    return encoded;
}
static bool beat_reject(const char *reason)
{
    (void)reason;
    ESP_LOGW(tag,"MB v7 rx_reject reason=%s attempt=%" PRIu32,reason,attempt);
    return false;
}
static bool beat_receive(struct os_mbuf *om)
{
    static uint8_t data[DJLINK_SYNC_V7_SIZE];static djlink_sync_v7_t wire;
    if(OS_MBUF_PKTLEN(om)!=sizeof(data)) return beat_reject("length");
    if(os_mbuf_copydata(om,0,sizeof(data),data)) return beat_reject("copy");
    if(!djlink_sync_v7_mtu_valid(ble_att_mtu(conn))) return beat_reject("mtu");
    if(!djlink_sync_v7_decode(data,sizeof(data),&wire)) return beat_reject("codec");
    if(!djlink_sync_v7_receive_valid(&wire,link.model.session,peer_beat_sequence,central,peer_v7)) return beat_reject("authority");
    if(!operation_ack_valid(&wire)) {
        ESP_LOGW(tag,"MB v7 event_ack_reject ack=%" PRIu32 " sent=%" PRIu32 " accepted=%" PRIu32,
            wire.event_ack,operation_sent,operation_peer_ack);
        return beat_reject("event_ack");
    }
    djlink_sync_v3_t f=wire.base.deck;f.flags&=7u;
    static djlink_gui_deck_view_t local_role; /* NimBLE owner scratch; keep off its stack. */
    bool role_target=!djlink_sync_master_notice(&f) || (djlink_gui_deck_view(&local_role) &&
        djlink_sync_role_target(&f,local_role.generation,local_role.sync_token,local_role.transport_epoch) &&
        now_us()<f.payload.rate.expires_us);
    peer_beat_sequence=f.sequence;
    uint64_t now=now_us();
    portENTER_CRITICAL(&clock_context_lock);
    peer_deck=wire;peer_deck_received=now;peer_v7=true;
    if(!central && role_target && !(f.kind==DJLINK_V3_NONE && local_command.state==DJLINK_UI_SYNC_MASTER &&
       local_command.session==f.session && (f.flags&4))) {
        local_command=(sync_command_t){.session=f.session,.token=f.context.follower_token,
            .generation=f.context.follower_generation,.packet=f,.detail={.bind=wire.bind,.reason=wire.capture_reason}};
        if(djlink_sync_master_notice(&f)) {
            local_command.token=f.payload.rate.master_token;local_command.generation=f.context.master_generation;
            local_command.state=DJLINK_UI_SYNC_MASTER;local_command.expires_us=UINT64_MAX;
            /* Role notification carries no rate authority on the Master. */
        } else if(f.kind==DJLINK_V3_RATE) {
            local_command.rate_ppm=f.payload.rate.rate_ppm;local_command.base_ppm=f.context.base_ppm;
            local_command.state=f.payload.rate.state;local_command.expires_us=f.payload.rate.expires_us;
        } else if(f.kind==DJLINK_V3_PHASE) {
            local_command.state=DJLINK_UI_SYNC_ACQUIRING;local_command.expires_us=f.payload.phase.expires_us;
        }
    }
    portEXIT_CRITICAL(&clock_context_lock);
    operation_refresh();
    if(central) clock_wake(attempt,f.session);
    request_progress();
    return true;
}

static int access_beat(uint16_t handle,uint16_t attr,struct ble_gatt_access_ctxt *ctxt,void *arg)
{
    (void)attr;(void)arg;
    if (central || closing || handle!=conn || now_us()>=deadline ||
        !djlink_connection_model_allows(&link.model,attempt,link.model.session)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    if (ctxt->op==BLE_GATT_ACCESS_OP_WRITE_CHR) {
        if(beat_receive(ctxt->om)) {beat_requests++;return 0;}
        beat_protocol_failed=true;return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    if (ctxt->op==BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t data[DJLINK_SYNC_V7_SIZE];if (!beat_encode(data)) return BLE_ATT_ERR_UNLIKELY;
        if(os_mbuf_append(ctxt->om,data,sizeof(data))) return BLE_ATT_ERR_INSUFFICIENT_RES;
        beat_responses++;return 0;
    }
    return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
}
static int access_validation(uint16_t handle,uint16_t attr,struct ble_gatt_access_ctxt *ctxt,void *arg)
{
    (void)attr; (void)arg;
    if (closing || handle!=conn || central) return BLE_ATT_ERR_UNLIKELY;
    if (ctxt->op==BLE_GATT_ACCESS_OP_WRITE_CHR) {
        if (!receive(ctxt->om)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        return 0;
    }
    if (ctxt->op==BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t data[24];
        djlink_validation_kind_t kind = djlink_validation_link_reply_kind(&link);
        if (!djlink_validation_link_frame(&link,kind,now_us(),data)) return BLE_ATT_ERR_UNLIKELY;
        return os_mbuf_append(ctxt->om,data,sizeof(data)) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
}
static const struct ble_gatt_svc_def services[] = {
    {.type=BLE_GATT_SVC_TYPE_PRIMARY,.uuid=&service.u,.characteristics=(const struct ble_gatt_chr_def[]){
        {.uuid=&validation.u,.access_cb=access_validation,.flags=BLE_GATT_CHR_F_READ|BLE_GATT_CHR_F_WRITE},
        {.uuid=&time_uuid.u,.access_cb=access_time,.flags=BLE_GATT_CHR_F_READ|BLE_GATT_CHR_F_WRITE},
        {.uuid=&beat_uuid.u,.access_cb=access_beat,.flags=BLE_GATT_CHR_F_READ|BLE_GATT_CHR_F_WRITE},{0}}},{0}};

static int time_read_done(uint16_t handle,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *context)
{
    uint64_t t4=now_us();
    if (!current(handle,context)) return 0;
    busy=false;
    uint8_t data[DJLINK_TIME_RESP_SIZE]; djlink_time_frame_t frame;
    if (error->status || !attr || OS_MBUF_PKTLEN(attr->om)!=sizeof(data) ||
        os_mbuf_copydata(attr->om,0,sizeof(data),data) || !djlink_time_decode(data,sizeof(data),&frame) ||
        djlink_time_observation_result(&time_pending,&frame,t4)!=DJLINK_TIME_VALID) {
        time_pending.pending=false; clock_rejected++; request_progress(); return 0;
    }
    time_pending.pending=false;
    clock_responses++;
    clock_event_t event={.attempt=attempt,.session=frame.session,
        .sample={.session=frame.session,.sequence=frame.sequence,.t1=frame.t1,.t2=frame.t2,.t3=frame.t3,.t4=t4}};
    if (xQueueSend(clock_events,&event,0)!=pdTRUE) clock_drops++;
    request_progress();
    return 0;
}
static int time_write_done(uint16_t handle,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *context)
{
    (void)attr;
    if (!current(handle,context)) return 0;
    if (error->status || ble_gattc_read(conn,time_handle,time_read_done,context)) {
        busy=false; time_pending.pending=false; clock_rejected++;
        request_progress();
    }
    return 0;
}
static void clock_request(void)
{
    if (time_sequence==UINT32_MAX) { close_link(); return; }
    djlink_time_frame_t frame={.kind=DJLINK_TIME_REQ,.session=link.model.session,.sequence=++time_sequence,.t1=now_us()};
    uint8_t data[DJLINK_TIME_REQ_SIZE]; djlink_time_encode(data,&frame);
    time_pending=(djlink_time_pending_t){.pending=true,.session=frame.session,.sequence=frame.sequence,.t1=frame.t1};
    next_time=frame.t1+DJLINK_TIME_PERIOD_US; busy=true;
    clock_requests++;
    if (ble_gattc_write_flat(conn,time_handle,data,sizeof(data),time_write_done,(void *)(uintptr_t)attempt)) {
        busy=false; time_pending.pending=false; clock_rejected++;
    }
}
static int beat_read_done(uint16_t handle,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *context)
{
    if (!current(handle,context)) return 0;
    busy=false;
    if (error->status || !attr || !beat_receive(attr->om)) close_link();
    else {beat_responses++;request_progress();}
    return 0;
}
static int beat_write_done(uint16_t handle,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *context)
{
    (void)attr;
    if (!current(handle,context)) return 0;
    if (error->status || ble_gattc_read(conn,beat_handle,beat_read_done,context)) {busy=false;close_link();}
    return 0;
}
static void beat_request(void)
{
    uint8_t data[DJLINK_SYNC_V7_SIZE];last_beat_start=now_us();
    next_beat=djlink_link_deck_due_us(last_beat_start,deck_period_us);
    if (!beat_encode(data)) {close_link();return;}
    beat_requests++;busy=true;
    if (ble_gattc_write_flat(conn,beat_handle,data,sizeof(data),beat_write_done,(void *)(uintptr_t)attempt)) {
        busy=false;close_link();
    }
}

static int read_done(uint16_t handle,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *context)
{
    if (!current(handle,context)) return 0;
    busy=false;
    if (error->status || !attr || !receive(attr->om)) close_link();
    else request_progress();
    return 0;
}
static int write_done(uint16_t handle,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *context)
{
    (void)attr;
    if (!current(handle,context)) return 0;
    if (error->status) { busy=false; close_link(); return 0; }
    int rc=ble_gattc_read(conn,remote_handle,read_done,(void *)(uintptr_t)attempt);
    if (rc) { busy=false; close_link(); }
    return 0;
}
static int characteristic(uint16_t handle,const struct ble_gatt_error *error,const struct ble_gatt_chr *chr,void *context)
{
    if (!current(handle,context)) return 0;
    if (!error->status) {
        if (ble_uuid_cmp(&chr->uuid.u,&validation.u)==0) {
            if (remote_handle || (chr->properties & (BLE_GATT_CHR_PROP_READ|BLE_GATT_CHR_PROP_WRITE)) !=
                (BLE_GATT_CHR_PROP_READ|BLE_GATT_CHR_PROP_WRITE)) { close_link(); return 0; }
            remote_handle=chr->val_handle;
        } else if (ble_uuid_cmp(&chr->uuid.u,&time_uuid.u)==0) {
            if (time_handle || (chr->properties & (BLE_GATT_CHR_PROP_READ|BLE_GATT_CHR_PROP_WRITE)) !=
                (BLE_GATT_CHR_PROP_READ|BLE_GATT_CHR_PROP_WRITE)) { close_link(); return 0; }
            time_handle=chr->val_handle;
        } else if (ble_uuid_cmp(&chr->uuid.u,&beat_uuid.u)==0) {
            if (beat_handle || (chr->properties & (BLE_GATT_CHR_PROP_READ|BLE_GATT_CHR_PROP_WRITE)) !=
                (BLE_GATT_CHR_PROP_READ|BLE_GATT_CHR_PROP_WRITE)) {close_link();return 0;}
            beat_handle=chr->val_handle;
        }
    } else if (error->status==BLE_HS_EDONE && remote_handle && time_handle && beat_handle) {
        busy=false;request_progress();
    }
    else close_link();
    return 0;
}
static int mtu_done(uint16_t handle,const struct ble_gatt_error *error,uint16_t mtu,void *context)
{
    if (!current(handle,context)) return 0;
    if (error->status || !djlink_sync_v7_mtu_valid(mtu) || ble_gattc_disc_all_chrs(conn,1,UINT16_MAX,characteristic,context)) close_link();
    return 0;
}
static void discover(void)
{
    uint8_t data[23]; djlink_discovery_encode(data,local);
    struct ble_hs_adv_fields fields={.flags=BLE_HS_ADV_F_DISC_GEN|BLE_HS_ADV_F_BREDR_UNSUP,
        .svc_data_uuid128=data,.svc_data_uuid128_len=sizeof(data)};
    const struct ble_gap_adv_params adv={.conn_mode=BLE_GAP_CONN_MODE_UND,.disc_mode=BLE_GAP_DISC_MODE_GEN};
    const struct ble_gap_disc_params scan={.passive=1,.filter_duplicates=0};
    adv_fields_rc=ble_gap_adv_set_fields(&fields);
    adv_start_rc=scan_start_rc=-1; // -1 means this API was not called.
    if (!adv_fields_rc) adv_start_rc=ble_gap_adv_start(own_type,NULL,BLE_HS_FOREVER,&adv,gap,(void *)(uintptr_t)attempt);
    if (!adv_fields_rc && !adv_start_rc) scan_start_rc=ble_gap_disc(own_type,BLE_HS_FOREVER,&scan,gap,(void *)(uintptr_t)attempt);
    ESP_LOGI(tag,"discovery_start attempt=%" PRIu32 " fields=%d adv=%d scan=%d",
        attempt,adv_fields_rc,adv_start_rc,scan_start_rc);
    if (adv_fields_rc || adv_start_rc || scan_start_rc) {
        ble_gap_adv_stop(); ble_gap_disc_cancel(); status(DJLINK_UI_LINK_FAILED);
        retry_at=now_us()+UINT64_C(1000000)+(esp_random()%500000); return;
    }
    started=true; closing=false; status(DJLINK_UI_LINK_SEARCHING);
}
static void poll(struct ble_npl_event *event)
{
    (void)event;
    if (conn==BLE_HS_CONN_HANDLE_NONE) {
        if (closing) status(DJLINK_UI_LINK_FAILED);
        else if (!started && !dialing && now_us()>=retry_at) discover();
        else if (!dialing) status(started ? DJLINK_UI_LINK_SEARCHING : DJLINK_UI_LINK_FAILED);
    } else if (!closing) {
        uint64_t now=now_us();
        if(beat_protocol_failed || (link.model.state==DJLINK_CONN_CONNECTED && !peer_v7 && now>=version_deadline)) {
            ESP_LOGE(tag,"MB v7 verification failed; both devices require v7 firmware");close_link();
        } else if (now>=deadline) close_link();
        else if (link.expires_us) {
            djlink_gui_link_decision_t decision;
            if (djlink_gui_link_decision(&decision) && decision.attempt==attempt) {
                if (!decision.approved) close_link();
                else if (djlink_validation_link_approve(&link,attempt,now)) remember_approved_peer();
            }
            status(link.model.state==DJLINK_CONN_CONNECTED ? DJLINK_UI_LINK_CONNECTED :
                link.model.identity_ok && !link.model.approval_ok ? DJLINK_UI_LINK_APPROVAL : DJLINK_UI_LINK_VERIFYING);
            if (central && !busy && remote_handle && !closing) {
                if (link.model.state==DJLINK_CONN_CONNECTED) {
                    portENTER_CRITICAL(&clock_context_lock);
                    bool steady=deck_steady;
                    portEXIT_CRITICAL(&clock_context_lock);
                    deck_period_us=djlink_link_deck_period_us(steady,false);
                    next_beat=djlink_link_deck_due_us(last_beat_start,deck_period_us);
                    djlink_link_work_t work=djlink_link_schedule(now,busy,next_heartbeat,next_time,next_beat);
                    if(work==DJLINK_LINK_CLOCK) {clock_request();goto tick_done;}
                    if(work==DJLINK_LINK_DECK) {beat_request();goto tick_done;}
                    if(work!=DJLINK_LINK_HEARTBEAT) goto tick_done;
                }
                if (link.model.state!=DJLINK_CONN_CONNECTED && now<next_validation) goto tick_done;
                next_validation=now+200000;
                djlink_validation_kind_t kind=DJLINK_VALIDATE_IDENTITY;
                if (link.model.approval_ok) kind=DJLINK_VALIDATE_APPROVAL;
                if (link.model.approval_ok && link.model.peer_approval_ok) {
                    if (!link.model.session) {
                        uint32_t session; do { session=esp_random(); } while (!session);
                        djlink_validation_link_propose(&link,session,now);
                    }
                    kind=proposed_sent ? DJLINK_VALIDATE_COMMIT : DJLINK_VALIDATE_PROPOSE;
                }
                if (link.model.state==DJLINK_CONN_CONNECTED) { kind=DJLINK_VALIDATE_HEARTBEAT; next_heartbeat=now+1000000; }
                uint8_t data[24];
                if (djlink_validation_link_frame(&link,kind,now,data)) {
                    busy=true;
                    if (ble_gattc_write_flat(conn,remote_handle,data,sizeof(data),write_done,(void *)(uintptr_t)attempt)) {
                        busy=false; close_link();
                    } else if (kind==DJLINK_VALIDATE_PROPOSE) proposed_sent=true;
                }
            }
        }
    } else if (now_us()>=close_deadline) {
        // Cleanup was not confirmed. Do not reuse handles or start another attempt.
        status(DJLINK_UI_LINK_FAILED);
    }
tick_done:
    if (time_pending.pending && now_us()-time_pending.t1>=DJLINK_TIME_TIMEOUT_US) {
        ESP_LOGW(tag,"clock request timeout session=%08" PRIx32 " sequence=%" PRIu32,
            time_pending.session,time_pending.sequence);
        close_link();
    }
    if (now_us()>=next_report) {
        next_report=now_us()+UINT64_C(5000000);
        report_connection();
        ESP_LOGI(tag,"discovery_status local=%02x:%02x:%02x:%02x:%02x:%02x attempt=%" PRIu32
            " started=%u dialing=%u conn=%u fields=%d adv=%d scan=%d rx=%" PRIu32
            " service=%" PRIu32 " valid=%" PRIu32 " stale=%" PRIu32 " clock_drop=%" PRIu32
            " clock_req=%" PRIu32 " clock_resp=%" PRIu32 " clock_reject=%" PRIu32
            " beat_req=%" PRIu32 " beat_resp=%" PRIu32 " deck_period_us=%" PRIu64,
            local[0],local[1],local[2],local[3],local[4],local[5],attempt,
            (unsigned)started,(unsigned)dialing,conn,adv_fields_rc,adv_start_rc,scan_start_rc,
            reports,service_reports,valid_reports,stale_events,clock_drops,clock_requests,clock_responses,clock_rejected,
            beat_requests,beat_responses,deck_period_us);
    }
}
static void periodic_poll(struct ble_npl_event *event)
{
    poll(event);
    /* Progress events never rearm this independent deadline/fallback timer. */
    uint32_t wait_ms=50;
    if(conn!=BLE_HS_CONN_HANDLE_NONE && central && !closing && link.model.state==DJLINK_CONN_CONNECTED)
        wait_ms=djlink_link_wait_ms(now_us(),busy,next_heartbeat,next_time,next_beat);
    ble_npl_time_t ticks=ble_npl_time_ms_to_ticks32(wait_ms);
    ble_npl_callout_reset(&tick,ticks?ticks:1);
}
static int gap(struct ble_gap_event *event,void *arg)
{
    if ((uintptr_t)arg!=attempt) { stale_events++; return 0; }
    if (event->type==BLE_GAP_EVENT_DISC && !dialing && conn==BLE_HS_CONN_HANDLE_NONE) {
        struct ble_hs_adv_fields fields; uint8_t found[6];
        reports++;
        if (ble_hs_adv_parse_fields(&fields,event->disc.data,event->disc.length_data)) return 0;
        if (fields.svc_data_uuid128) service_reports++;
        if (!djlink_discovery_decode(fields.svc_data_uuid128,fields.svc_data_uuid128_len,local,found)) return 0;
        valid_reports++;
        if (valid_reports==1) ESP_LOGI(tag,"peer_seen peer=%02x:%02x:%02x:%02x:%02x:%02x local_role=%u",
            found[0],found[1],found[2],found[3],found[4],found[5],(unsigned)djlink_peer_role(local,found));
        if (djlink_peer_role(local,found)==DJLINK_PEER_ROLE_CENTRAL) {
            memcpy(peer,found,6); dialing=true; status(DJLINK_UI_LINK_CONNECTING);
            int stop_scan=ble_gap_disc_cancel(), stop_adv=ble_gap_adv_stop();
            if ((stop_scan && stop_scan!=BLE_HS_EALREADY) || (stop_adv && stop_adv!=BLE_HS_EALREADY)) {
                // Stop completion was not established; do not issue a connect request.
                closing=true; started=true; dialing=false; status(DJLINK_UI_LINK_FAILED); return 0;
            }
            const struct ble_gap_conn_params parameters={
                .scan_itvl=16,.scan_window=16,.itvl_min=24,.itvl_max=24,
                .latency=0,.supervision_timeout=400};
            if (ble_gap_connect(own_type,&event->disc.addr,10000,&parameters,gap,(void *)(uintptr_t)attempt)) {
                dialing=false; started=false; retry_at=now_us()+1000000;
                if (attempt==UINT32_MAX) { closing=true; started=true; }
                else attempt++;
            }
        }
    } else if (event->type==BLE_GAP_EVENT_CONNECT) {
        dialing=false; started=false;
        if (event->connect.status) {
            if (attempt==UINT32_MAX) { started=true; status(DJLINK_UI_LINK_FAILED); }
            else { attempt++; retry_at=now_us()+1000000; }
            return 0;
        }
        conn=event->connect.conn_handle; closing=false; remote_handle=time_handle=beat_handle=0; proposed_sent=false;
        time_pending=(djlink_time_pending_t){0};
        link=(djlink_validation_link_t){0};
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(conn,&desc)) { close_link(); return 0; }
        central=desc.role==BLE_GAP_ROLE_MASTER;
        report_connection();
        deadline=now_us()+UINT64_C(60000000);
        ble_gap_disc_cancel(); ble_gap_adv_stop();
        if (central) {
            if (!djlink_validation_link_begin(&link,local,peer,DJLINK_PEER_ROLE_CENTRAL,attempt,deadline)) close_link();
            busy=true;
            if (ble_gattc_exchange_mtu(conn,mtu_done,(void *)(uintptr_t)attempt)) close_link();
        }
        status(DJLINK_UI_LINK_VERIFYING);
        ESP_LOGI(tag,"validation attempt=%lu role=%s",(unsigned long)attempt,central?"central":"peripheral");
    } else if (event->type==BLE_GAP_EVENT_CONN_UPDATE) {
        ESP_LOGI(tag,"connection_update status=%d",event->conn_update.status);
        report_connection();
    } else if (event->type==BLE_GAP_EVENT_DISCONNECT) {
        conn=BLE_HS_CONN_HANDLE_NONE; closing=false; busy=false; link=(djlink_validation_link_t){0};
        clock_bind(0);
        if (attempt==UINT32_MAX) { closing=true; started=true; status(DJLINK_UI_LINK_FAILED); }
        else { attempt++; started=false; retry_at=now_us()+1000000; }
    }
    return 0;
}
static void synced(void)
{
    if (closing && attempt==UINT32_MAX) { status(DJLINK_UI_LINK_FAILED); return; }
    if (ble_hs_util_ensure_addr(0) || ble_hs_id_infer_auto(0,&own_type)) { status(DJLINK_UI_LINK_FAILED); return; }
    discover(); ble_npl_callout_reset(&tick,ble_npl_time_ms_to_ticks32(200));
}
static void reset(int reason)
{
    (void)reason;
    conn=BLE_HS_CONN_HANDLE_NONE; dialing=busy=started=false;
    link=(djlink_validation_link_t){0};
    clock_bind(0);
    if (attempt==UINT32_MAX) { closing=true; started=true; }
    else { attempt++; closing=false; }
    ble_npl_eventq_remove(nimble_port_get_dflt_eventq(), &progress_event);
    ble_npl_callout_stop(&tick);
    status(DJLINK_UI_LINK_FAILED);
}
static void host(void *arg) { (void)arg; nimble_port_run(); nimble_port_freertos_deinit(); }
esp_err_t djlink_common_link_start(void)
{
    djlink_phase_driver_init(&phase_driver);
    if(!djlink_audio_output_phase_register(djlink_phase_driver_render,&phase_driver,&phase_driver.mailbox)) return ESP_ERR_INVALID_STATE;
    esp_err_t rc=djlink_identity_read(local);
    if (rc!=ESP_OK) return rc;
    rc=nvs_flash_init(); if (rc!=ESP_OK) return rc;
    rc=djlink_pair_store_load(local,&saved_pair);
    if (rc!=ESP_OK) ESP_LOGW(tag,"pair_load_failed error=%s; manual approval required",esp_err_to_name(rc));
    else ESP_LOGI(tag,"pair_loaded valid=%u",(unsigned)djlink_saved_pair_valid(&saved_pair));
    rc=nimble_port_init(); if (rc!=ESP_OK) return rc;
    clock_events=xQueueCreate(8,sizeof(clock_event_t));
    if (!clock_events) return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCore(clock_worker,"pair_clock",4096,NULL,4,NULL,0)!=pdPASS) return ESP_ERR_NO_MEM;
    ble_svc_gap_init(); ble_svc_gatt_init(); ble_att_set_preferred_mtu(DJLINK_SYNC_V7_MIN_MTU);
    if (ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services)) return ESP_FAIL;
    ble_hs_cfg.sync_cb=synced;
    ble_hs_cfg.reset_cb=reset;
    ble_npl_event_init(&progress_event,poll,NULL);
    ble_npl_callout_init(&tick,nimble_port_get_dflt_eventq(),periodic_poll,NULL);
    pair_saves=xQueueCreate(1,sizeof(djlink_saved_pair_t));
    if (!pair_saves) return ESP_ERR_NO_MEM;
    if (xTaskCreate(pair_save_worker,"pair_save",3072,NULL,2,NULL)!=pdPASS) {
        vQueueDelete(pair_saves);pair_saves=NULL;return ESP_ERR_NO_MEM;
    }
    nimble_port_freertos_init(host); return ESP_OK;
}
