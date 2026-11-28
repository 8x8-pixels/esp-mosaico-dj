#include "djlink_phase_guard.h"

static bool id(uint32_t n) { return n && n<UINT32_MAX; }
bool djlink_phase_guard_init(djlink_phase_guard_t *g,uint32_t session,uint32_t generation,
    uint32_t token,uint32_t epoch,uint64_t deadline)
{
    if(!g || !id(session) || !id(generation) || !id(token) || !id(epoch) || !deadline || deadline>INT64_MAX) return false;
    *g=(djlink_phase_guard_t){.session=session,.generation=generation,.token=token,.epoch=epoch,.capture_deadline_us=deadline};
    return true;
}
static bool same_identity(const djlink_sync_v3_context_t *a,const djlink_sync_v3_context_t *b)
{
    return a->request==b->request && a->apply==b->apply && a->master_generation==b->master_generation &&
        a->master_epoch==b->master_epoch && a->follower_generation==b->follower_generation &&
        a->follower_token==b->follower_token && a->follower_epoch==b->follower_epoch;
}
static bool same_phase(const djlink_sync_v3_phase_t *a,const djlink_sync_v3_phase_t *b)
{
    return a->bpm_q16==b->bpm_q16 && a->phase==b->phase && a->reference_us==b->reference_us &&
        a->expires_us==b->expires_us && a->master_token==b->master_token && a->operation==b->operation;
}
unsigned djlink_phase_guard_receive(djlink_phase_guard_t *g,const djlink_sync_v3_t *f,uint64_t now)
{
    if(!g || !f || !djlink_sync_v3_valid(f) || f->kind!=DJLINK_V3_PHASE || !now || now>INT64_MAX ||
       f->session!=g->session || f->context.follower_generation!=g->generation ||
       f->context.follower_token!=g->token || f->context.follower_epoch!=g->epoch) return DJLINK_PHASE_REJECT;
    const djlink_sync_v3_context_t *c=&f->context;
    const djlink_sync_v3_phase_t *p=&f->payload.phase;
    if(g->context.request && (!same_identity(c,&g->context) || p->master_token!=g->phase.master_token)) return DJLINK_PHASE_REJECT;
    if(g->state>=DJLINK_V3_APPLIED && g->context.request) {
        if(c->revision==g->context.revision && (c->base_ppm!=g->context.base_ppm || !same_phase(p,&g->phase))) return DJLINK_PHASE_REJECT;
        return DJLINK_PHASE_ACK;
    }
    if(g->state>=DJLINK_V3_APPLIED) return DJLINK_PHASE_REJECT;
    if(now>g->capture_deadline_us || (g->state==DJLINK_V3_PREPARING && now>g->phase.expires_us)) {
        g->state=DJLINK_V3_FAILED;return DJLINK_PHASE_REJECT;
    }
    if(p->operation==DJLINK_V3_CANCEL) {
        /* Tombstone even if CANCEL overtakes the first PREPARE. */
        if(g->context.request && c->revision<g->context.revision) return DJLINK_PHASE_REJECT;
        g->context=*c;g->phase=*p;g->state=DJLINK_V3_CANCELLED;return DJLINK_PHASE_ACCEPT;
    }
    if(now>g->capture_deadline_us || now>p->expires_us || now<p->reference_us) return DJLINK_PHASE_REJECT;
    if(g->context.request) {
        if(c->revision<g->context.revision) return DJLINK_PHASE_REJECT;
        if(c->revision==g->context.revision) return c->base_ppm==g->context.base_ppm && same_phase(p,&g->phase)?
            DJLINK_PHASE_DUPLICATE:DJLINK_PHASE_REJECT;
        /* Updating an anchor may not move its reference backwards. */
        if(p->reference_us<g->phase.reference_us ||
           (p->reference_us==g->phase.reference_us && p->expires_us>g->phase.expires_us)) return DJLINK_PHASE_REJECT;
    }
    unsigned result=g->context.request?DJLINK_PHASE_UPDATE:DJLINK_PHASE_ACCEPT;
    g->context=*c;g->phase=*p;g->state=DJLINK_V3_PREPARING;return result;
}
void djlink_phase_guard_cancel(djlink_phase_guard_t *g)
{
    if(g && g->state<DJLINK_V3_APPLIED) g->state=DJLINK_V3_CANCELLED;
}
bool djlink_phase_guard_commit(djlink_phase_guard_t *g,uint32_t revision,uint32_t epoch,
    uint64_t now,uint64_t reference,uint32_t frame,uint32_t post_epoch)
{
    if(!g || g->state!=DJLINK_V3_PREPARING || revision!=g->context.revision || epoch!=g->epoch ||
       !reference || reference<g->phase.reference_us || now<reference || now>INT64_MAX ||
       !id(post_epoch) || post_epoch!=epoch+1) return false;
    if(now>g->phase.expires_us || now>g->capture_deadline_us) { g->state=DJLINK_V3_FAILED;return false; }
    g->applied_us=now;g->reference_us=reference;g->source_frame=frame;g->post_epoch=post_epoch;
    g->state=DJLINK_V3_APPLIED;return true;
}
