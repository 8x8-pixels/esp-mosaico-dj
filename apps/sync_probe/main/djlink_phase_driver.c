#include "djlink_phase_driver.h"
#include "djlink_phase_commit.h"
#include "djlink_audio_pcm_prefetch.h"
#include <string.h>
void djlink_phase_driver_init(djlink_phase_driver_t *d)
{
    memset(d,0,sizeof(*d));djlink_phase_mailbox_init(&d->mailbox);atomic_init(&d->context_serial,0);
    for(unsigned n=0;n<2;n++) {atomic_init(&d->latest_sequence[n],0);atomic_init(&d->latest_barrier[n],0);}
}
void djlink_phase_driver_context(djlink_phase_driver_t *d,const djlink_capture_bind_t *b)
{
    bool changed=false;
    for(unsigned n=0;n<2;n++) changed|=atomic_load(&d->latest_sequence[n])!=b->sequence[n] || atomic_load(&d->latest_barrier[n])!=b->barrier[n];
    if(changed) (void)djlink_phase_mailbox_cancel(&d->mailbox);
    unsigned serial=atomic_load(&d->context_serial);
    if(serial>=UINT32_MAX-2) { (void)djlink_phase_mailbox_cancel(&d->mailbox);return; }
    atomic_store(&d->context_serial,serial+1);
    for(unsigned n=0;n<2;n++) {atomic_store(&d->latest_sequence[n],b->sequence[n]);atomic_store(&d->latest_barrier[n],b->barrier[n]);}
    atomic_store(&d->context_serial,serial+2);
}
static bool context_snapshot(djlink_phase_driver_t *d,djlink_capture_bind_t *b)
{
    unsigned serial=atomic_load(&d->context_serial);if(serial&1) return false;
    for(unsigned n=0;n<2;n++) {b->sequence[n]=atomic_load(&d->latest_sequence[n]);b->barrier[n]=atomic_load(&d->latest_barrier[n]);}
    if(serial!=atomic_load(&d->context_serial)) return false;
    return true;
}
static djlink_sync_v3_t sender(djlink_phase_driver_t *d,uint64_t now)
{
    djlink_phase_guard_t *g=&d->guard;
    if(d->sequence<UINT32_MAX-1) d->sequence++;
    return (djlink_sync_v3_t){.session=g->session,.sequence=d->sequence,.generation=g->generation,
        .token=g->token,.local_us=now,.transport_epoch=g->epoch,.rate_ppm=g->context.base_ppm};
}
static void report(djlink_phase_driver_t *d,uint64_t now)
{
    djlink_phase_guard_t *g=&d->guard;
    if(!d->report || !g->context.request || !g->state) return;
    djlink_sync_v3_t f=sender(d,now);f.kind=DJLINK_V3_RESULT;f.context=g->context;
    f.payload.result=(djlink_sync_v3_result_t){.state=g->state,.applied_us=g->applied_us,
        .reference_us=g->reference_us,.source_frame=g->source_frame,.post_epoch=g->post_epoch,.master_token=g->phase.master_token};
    if(g->state>=DJLINK_V3_APPLIED) {
        if(djlink_phase_mailbox_report(&d->mailbox,&f,&d->detail)) d->report=false;
    } else if(djlink_sync_v3_valid(&f) && djlink_phase_mailbox_begin(&d->mailbox,d->mailbox_generation)) {
        if(djlink_phase_mailbox_finish(&d->mailbox,&f)) d->report=false;
        else djlink_phase_mailbox_abort(&d->mailbox);
    }
}
bool djlink_phase_driver_render(void *context,const djlink_audio_phase_frame_t *f)
{
    djlink_phase_driver_t *d=context;djlink_phase_guard_t *g=&d->guard;
    djlink_capture_bind_t latest;
    bool context_ready=context_snapshot(d,&latest);
    if(!f->after) {
        /* Only the current bundle may be dereferenced: LOAD can retire the old one. */
        d->staged=false;if(f->candidate) djlink_audio_pcm_phase_abort(f->candidate);
        djlink_sync_v3_t command;uint32_t generation;
        djlink_phase_detail_t detail;
        if(djlink_phase_mailbox_take_detail(&d->mailbox,&command,&generation,&detail)) {
            uint32_t previous_state=g->state;
            uint32_t cg=command.context.follower_generation,ct=command.context.follower_token;
            bool newer=cg>d->highest_generation || (cg==d->highest_generation && ct>d->highest_token);
            bool current=djlink_phase_mailbox_current(&d->mailbox,generation);
            if(newer) {
                /* Even cancellation before first consume spends this ON's
                 * movement right. A reconnect must not resurrect that token. */
                d->highest_generation=cg;d->highest_token=ct;
            }
            if(detail.reason && (context_ready || !current) && command.context.request==command.context.apply &&
               cg>=d->highest_generation && (cg!=d->highest_generation || ct>=d->highest_token)) {
                bool different_session=d->recapture.session && d->recapture.session!=command.session;
                bool next=different_session || command.context.request>d->recapture.highest;
                bool terminal=g->state>=DJLINK_V3_APPLIED;
                bool valid=context_ready && f->engine &&
                    djlink_capture_bind_equal(&detail.bind,&latest) &&
                    command.context.follower_epoch==f->engine->transport_epoch &&
                    (command.payload.phase.operation==DJLINK_V3_CANCEL ||
                     (f->now_us>=command.payload.phase.reference_us && f->now_us<=command.payload.phase.expires_us));
                if(next && d->recapture.highest && !terminal) {
                    /* Finish A; B is delivered again by the existing sender. */
                    if(current && valid) {djlink_phase_guard_cancel(g);d->report=true;}
                } else if(next && (!different_session || current)) {
                    /* A cancelled first delivery still spends its ID. Invalid B
                     * cannot evict a retained A result. Session changes require
                     * the current cancellation generation. */
                    if(!d->recapture.highest || valid) {
                        djlink_recapture_guard_t next_guard=different_session?(djlink_recapture_guard_t){0}:d->recapture;
                        djlink_capture_grant_t grant={command.context.request,detail.reason,detail.bind,f->now_us+3000000};
                        if(djlink_recapture_guard_open(&next_guard,&grant,command.session,cg,ct,command.context.follower_epoch) &&
                           djlink_phase_mailbox_discard(&d->mailbox,g->session,g->context.request)) {
                            d->recapture=next_guard;d->detail=detail;d->source_epoch=f->engine?f->engine->epoch:0;
                            if(!current || !valid) {
                                g->context=command.context;g->phase=command.payload.phase;
                                g->state=DJLINK_V3_CANCELLED;d->report=true;
                            }
                        }
                    }
                }
            } else if(!detail.reason && newer && current && f->engine && command.context.follower_epoch==f->engine->transport_epoch) {
                if(djlink_phase_guard_init(g,command.session,cg,ct,f->engine->transport_epoch,f->now_us+3000000)) {
                    d->source_epoch=f->engine->epoch;
                }
            }
            unsigned accepted=DJLINK_PHASE_REJECT;
            if(current && detail.reason && detail.reason==d->detail.reason && context_ready)
                accepted=djlink_recapture_guard_receive(&d->recapture,&command,&detail.bind,&latest,f->now_us);
            else if(current && !detail.reason) accepted=djlink_phase_guard_receive(g,&command,f->now_us);
            if(accepted!=DJLINK_PHASE_REJECT) {
                if(previous_state<DJLINK_V3_APPLIED || accepted!=DJLINK_PHASE_ACK) d->detail=detail;
                d->mailbox_generation=generation;d->report=true;
            }
            if(accepted!=DJLINK_PHASE_REJECT && detail.preparation_failed && g->state==DJLINK_V3_PREPARING)
                g->state=DJLINK_V3_FAILED;
            if(g->state>=DJLINK_V3_APPLIED && g->state!=previous_state) d->report=true;
            d->mailbox.active_detail=d->detail;
        }
        if(g->state==DJLINK_V3_PREPARING) {
            if(!djlink_phase_mailbox_current(&d->mailbox,d->mailbox_generation) || !f->engine ||
               f->local_operation || f->engine->epoch!=d->source_epoch || f->engine->transport_epoch!=g->epoch ||
               (d->detail.reason && context_ready && !djlink_capture_bind_equal(&latest,&d->detail.bind)))
                {djlink_phase_guard_cancel(g);d->report=true;}
            else if(f->now_us>g->phase.expires_us || f->now_us>g->capture_deadline_us)
                {g->state=DJLINK_V3_FAILED;d->report=true;}
        }
        if(g->state==DJLINK_V3_PREPARING && (!d->detail.reason || context_ready) && f->candidate && f->grid && f->block->valid && !f->block->paused) {
            djlink_audio_phase_request_t goal={.generation=d->source_epoch,.transport_epoch=g->epoch,
                .reference_us=g->phase.reference_us,.expires_us=g->phase.expires_us,
                .phase=g->phase.phase/4294967296.0,.effective_bpm=g->phase.bpm_q16/65536.0};
            uint32_t target;
            if(djlink_audio_phase_block_target(f->block,f->grid,&goal,&target)) {
                if(f->engine->prefetch) djlink_audio_pcm_prefetch_preview(f->engine->prefetch,target,true,g->phase.expires_us);
                d->staged=djlink_audio_pcm_phase_prepare(f->candidate,f->engine,g->context.apply,target,g->context.base_ppm);
            }
            return true;
        }
        return false;
    }
    bool applied=false;
    /* A suspend ACK may have retired/freed the PRE bundle, possibly followed
     * by a complete new-source init before POST. Never even abort its pointer. */
    if(d->staged && (!f->engine || f->engine->epoch!=d->source_epoch)) {
        d->staged=false;djlink_phase_guard_cancel(g);d->report=true;
    }
    if(d->staged && f->candidate) {
        if(f->engine && f->block->valid && !f->local_operation &&
           (!d->detail.reason || (context_ready && djlink_capture_bind_equal(&latest,&d->detail.bind)))) {
            djlink_sync_v3_t h=sender(d,f->now_us);
            applied=djlink_phase_audio_commit(&d->mailbox,d->mailbox_generation,g,f->candidate,f->engine,
                f->output,DJLINK_PCM_CACHED_BLOCK,f->now_us,f->block->reference_us,&h);
        } else djlink_audio_pcm_phase_abort(f->candidate);
    }
    d->staged=false;
    if(applied) d->report=false;
    else report(d,f->now_us);
    return applied;
}
