#include "djlink_phase_capture.h"
#include <math.h>
#include <string.h>
static bool identity(const djlink_sync_v3_context_t *a,const djlink_sync_v3_context_t *b)
{
    return a->request==b->request && a->apply==b->apply && a->master_generation==b->master_generation &&
        a->master_epoch==b->master_epoch && a->follower_generation==b->follower_generation &&
        a->follower_token==b->follower_token && a->follower_epoch==b->follower_epoch;
}
djlink_sync_v3_t djlink_phase_capture_step(djlink_phase_capture_t *s,const djlink_phase_capture_input_t *i)
{
    if(!s || !i) return (djlink_sync_v3_t){0};
    uint64_t target_key=i->target_observed_us?i->target_observed_us:i->master.local_us;
    const djlink_sync_v3_t *m=&i->master,*f=&i->follower;
    djlink_sync_v3_t out=*m;out.kind=DJLINK_V3_NONE;out.context=(djlink_sync_v3_context_t){0};
    memset(&out.payload,0,sizeof(out.payload));
    if(m->session!=f->session || !f->token || !(f->flags&4u) || !f->generation || !f->transport_epoch || !m->generation || !m->transport_epoch)
        return out;
    if(s->session!=f->session || s->generation!=f->generation || s->token!=f->token || s->capture_id!=i->capture_id) {
        *s=(djlink_phase_capture_t){.session=f->session,.generation=f->generation,.token=f->token,
            .master_generation=m->generation,.master_token=m->token,.master_epoch=m->transport_epoch,.pre_epoch=f->transport_epoch,
            .capture_id=i->capture_id};
    }
    /* WAITING has not spent its one-shot movement right. PLAY/MASTER changes
     * before the first PHASE must bind the fresh transport, not the paused one. */
    if(!s->phase.context.request && !s->applied.state) {
        s->master_generation=m->generation;s->master_token=m->token;
        s->master_epoch=m->transport_epoch;s->pre_epoch=f->transport_epoch;
    }
    djlink_follow_result_t r=djlink_follow_base(&i->master_anchor,&i->follower_anchor);
    bool discontinuity=m->generation!=s->master_generation || m->token!=s->master_token || m->transport_epoch!=s->master_epoch;
    if(s->applied.state!=DJLINK_V3_CANCELLED && s->applied.state!=DJLINK_V3_FAILED && f->kind==DJLINK_V3_RESULT && s->phase.context.request && identity(&f->context,&s->phase.context) &&
       f->payload.result.master_token==s->master_token && f->context.revision<=s->phase.context.revision) {
        const djlink_sync_v3_result_t *a=&f->payload.result;
        if(a->state==DJLINK_V3_APPLIED && a->post_epoch==s->pre_epoch+1 &&
           a->applied_us<=i->follower_now_us && a->reference_us+1000000>=s->eligible_us) s->applied=*a;
        else if(!s->applied.state && (a->state==DJLINK_V3_CANCELLED || a->state==DJLINK_V3_FAILED)) {s->applied=*a;s->terminal=true;}
    }
    if(s->phase.context.request && !s->applied.state &&
       (discontinuity || !i->phase_allowed || f->transport_epoch!=s->pre_epoch ||
        !i->master_anchor.playing || !i->follower_anchor.playing)) s->terminal=true;
    if(s->applied.state) return out;
    bool eligible=r.available && !r.range_error && i->phase_allowed && i->master_anchor.playing &&
        i->follower_anchor.playing && i->master_anchor.phase_valid && i->follower_anchor.phase_valid &&
        i->target_reference_us && i->follower_now_us>=i->target_reference_us && isfinite(i->target_bpm) &&
        i->target_bpm>0 && i->target_bpm<=1000;
    if(!i->no_capture && !s->applied.state && !s->terminal && eligible) {
        if(!s->eligible_us) s->eligible_us=i->follower_now_us;
        if(i->follower_now_us-s->eligible_us>3000000) s->terminal=true;
        else {
            if(!s->phase.context.request || target_key>s->last_master_us) {
                uint32_t revision=s->phase.context.revision+1;
                if(revision==UINT32_MAX) s->terminal=true;
                else {
                    s->phase=out;s->phase.kind=DJLINK_V3_PHASE;
                    uint32_t capture=i->capture_id?i->capture_id:f->token;
                    s->phase.context=(djlink_sync_v3_context_t){capture,revision,capture,
                        s->master_generation,s->master_epoch,f->generation,f->token,s->pre_epoch,r.base_rate_ppm};
                    s->phase.payload.phase=(djlink_sync_v3_phase_t){(uint32_t)llround(i->target_bpm*65536),
                        i->target_observed_us?i->target_phase_q32:m->phase,
                        i->target_reference_us,i->target_reference_us+1000000,s->master_token,DJLINK_V3_PREPARE};
                    s->last_master_us=target_key;
                }
            }
            if(!s->terminal) {out.kind=DJLINK_V3_PHASE;out.context=s->phase.context;out.payload=s->phase.payload;return out;}
        }
    }
    if(!i->no_capture && s->terminal && s->phase.context.request && !s->applied.state) {
        out.kind=DJLINK_V3_PHASE;out.context=s->phase.context;out.payload=s->phase.payload;
        out.payload.phase.operation=DJLINK_V3_CANCEL;return out;
    }
    return out;
}
