#pragma once
#include "djlink_phase_capture.h"
#include "djlink_sync_v7.h"

/* Central owns musical base and the once-confirmed operating context.
 * Numeric states retain the existing RATE wire values, not LOCK semantics. */
enum { DJLINK_RUN_WAITING=1, DJLINK_RUN_SYNCING, DJLINK_RUN_SYNCED, DJLINK_RUN_RANGE=5 };
typedef struct {
    uint32_t session,master_generation,follower_generation,follower_token;
    uint32_t capture,epoch[2],source[2],sequence[2],barrier[2],base,state;
    bool aligned,completed,operation_wait,detached;
} djlink_sync_run_t;

/* Bind one explicit Follower request to its original MASTER track. Unknown
 * contexts and same-track transport changes never manufacture a track load. */
static inline bool djlink_sync_run_detached(djlink_sync_run_t *s,
    const djlink_sync_v3_t *m,const djlink_sync_v3_t *f,bool fresh)
{
    if(!f->session || m->session!=f->session || !f->token || !(f->flags&4)) {
        *s=(djlink_sync_run_t){0};return false;
    }
    if(s->session!=f->session || s->follower_generation!=f->generation || s->follower_token!=f->token)
        *s=(djlink_sync_run_t){.session=f->session,.follower_generation=f->generation,.follower_token=f->token,.state=DJLINK_RUN_WAITING};
    if(fresh && m->generation && m->transport_epoch) {
        if(s->master_generation && s->master_generation!=m->generation) {
            s->detached=true;s->aligned=false;s->operation_wait=true;s->state=0;
        } else if(!s->master_generation) s->master_generation=m->generation;
    }
    return s->detached;
}
static inline djlink_sync_v3_t djlink_sync_run_off(const djlink_sync_v3_t *m,
    const djlink_sync_v3_t *f,uint64_t follower_now)
{
    djlink_sync_v3_t p=*m;p.kind=DJLINK_V3_NONE;p.context=(djlink_sync_v3_context_t){0};p.payload.rate=(djlink_sync_v3_rate_t){0};
    if(!follower_now) follower_now=f->local_us;
    if(!follower_now || follower_now>INT64_MAX-1000000 || !m->generation || !m->transport_epoch || !f->generation || !f->transport_epoch) return p;
    p.kind=DJLINK_V3_RATE;
    p.context=(djlink_sync_v3_context_t){.master_generation=m->generation,.master_epoch=m->transport_epoch,
        .follower_generation=f->generation,.follower_token=f->token,.follower_epoch=f->transport_epoch,.base_ppm=f->rate_ppm};
    p.payload.rate=(djlink_sync_v3_rate_t){f->rate_ppm,0,follower_now,follower_now+1000000,m->token};
    return p;
}

static inline bool djlink_sync_run_point(const djlink_sync_v7_t *f)
{
    return f->base.observation.valid && f->base.observation.source_epoch &&
        f->base.observation.transport_epoch==f->base.deck.transport_epoch && f->epoch==f->base.deck.transport_epoch;
}
static inline djlink_sync_v3_t djlink_sync_run_step(djlink_sync_run_t *s,
    const djlink_sync_v7_t *m,const djlink_sync_v7_t *f,const djlink_phase_capture_t *c,
    bool hard_waiting,bool fresh,const djlink_follow_anchor_t *ma,const djlink_follow_anchor_t *fa,
    uint64_t follower_now)
{
    const djlink_sync_v3_t *md=&m->base.deck,*fd=&f->base.deck;
    djlink_sync_v3_t out=*md;out.kind=DJLINK_V3_NONE;out.context=(djlink_sync_v3_context_t){0};
    out.payload.rate=(djlink_sync_v3_rate_t){0};
    if(!fd->session || md->session!=fd->session || !fd->token || !(fd->flags&4)) {
        *s=(djlink_sync_run_t){0};return out;
    }
    if(djlink_sync_run_detached(s,md,fd,fresh))
        return djlink_sync_run_off(md,fd,follower_now);
    bool capture=c->phase.context.request && c->session==s->session && c->generation==fd->generation && c->token==fd->token &&
        c->master_generation==md->generation && c->master_token==md->token;
    if(capture && c->phase.context.request!=s->capture) {
        s->capture=c->phase.context.request;s->aligned=s->completed=false;s->operation_wait=true;
    }
    const djlink_sync_v7_t *frames[2]={m,f};
    bool points=djlink_sync_run_point(m) && djlink_sync_run_point(f);
    bool busy=false,changed=false,hot=false;
    for(unsigned n=0;n<2;n++) {
        const djlink_sync_v7_t *v=frames[n];
        busy|=(v->state_flags&(DJLINK_V7_ACTIVE|DJLINK_V7_SCRATCH))!=0;
        if(v->current!=s->sequence[n]) changed=true;
        if(v->barrier!=s->barrier[n]) hot=true;
        if(v->base.observation.valid && s->source[n] && v->base.observation.source_epoch!=s->source[n])
            s->aligned=false;
    }
    /* One actual post-context check. No clock quality, phase error, dwell or ACK gate. */
    if(capture && !s->completed && c->applied.state==DJLINK_V3_APPLIED && fresh && points && !busy &&
       md->transport_epoch==c->master_epoch && fd->transport_epoch==c->applied.post_epoch &&
       f->base.observation.local_us>c->applied.applied_us && (md->flags&1) && (fd->flags&1)) {
        s->aligned=s->completed=true;s->operation_wait=false;s->base=c->phase.context.base_ppm;
        for(unsigned n=0;n<2;n++) {
            s->epoch[n]=frames[n]->base.deck.transport_epoch;s->source[n]=frames[n]->base.observation.source_epoch;
            s->sequence[n]=frames[n]->current;s->barrier[n]=frames[n]->barrier;
        }
        changed=hot=false;
    }
    if(busy || changed) s->operation_wait=true;
    /* Hot Cue keeps the chosen position. Resume on its new actual context,
     * never obtain a new movement right from this operating-state helper. */
    if(s->aligned && !busy && hot && points && !hard_waiting &&
       !(m->state_flags&(DJLINK_V7_GAP|DJLINK_V7_RESET)) && !(f->state_flags&(DJLINK_V7_GAP|DJLINK_V7_RESET))) {
        s->operation_wait=false;
        for(unsigned n=0;n<2;n++) {
            s->epoch[n]=frames[n]->base.deck.transport_epoch;
            s->sequence[n]=frames[n]->current;s->barrier[n]=frames[n]->barrier;
        }
    }
    bool stopped=(md->transport_epoch && !(md->flags&1)) || (fd->transport_epoch && !(fd->flags&1));
    bool context=true;
    for(unsigned n=0;n<2;n++) if(frames[n]->base.deck.transport_epoch && s->epoch[n] &&
        frames[n]->base.deck.transport_epoch!=s->epoch[n]) context=false;
    s->state=s->aligned && !s->operation_wait && !busy && !stopped && context && !hard_waiting ?
        DJLINK_RUN_SYNCED:DJLINK_RUN_WAITING;
    if(capture && !s->completed && !c->terminal && !c->applied.state &&
       follower_now<=c->phase.payload.phase.expires_us) s->state=DJLINK_RUN_SYNCING;
    djlink_follow_result_t base=djlink_follow_base(ma,fa);
    if(s->state==DJLINK_RUN_SYNCED && fresh && points) {
        if(base.range_error) s->state=DJLINK_RUN_RANGE;
        else if(base.available) s->base=base.base_rate_ppm;
    }
    /* Preparing retains old audio rate. Unknown epochs are not fabricated. */
    if(!s->base || s->state==DJLINK_RUN_SYNCING || !md->generation || !fd->generation ||
       !md->transport_epoch || !fd->transport_epoch || !follower_now) return out;
    out.kind=DJLINK_V3_RATE;
    out.context=(djlink_sync_v3_context_t){.master_generation=md->generation,.master_epoch=md->transport_epoch,
        .follower_generation=fd->generation,.follower_token=fd->token,.follower_epoch=fd->transport_epoch,.base_ppm=s->base};
    out.payload.rate=(djlink_sync_v3_rate_t){s->base,s->state,follower_now,follower_now+1000000,md->token};
    return out;
}
