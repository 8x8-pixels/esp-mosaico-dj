#pragma once
#include "djlink_sync_v7.h"
/* Explicit experiment only. The first APPLIED latches base; no observation or
 * quality flag can update it. End is sticky until a new session/SYNC context. */
typedef struct {
    bool active, ended;
    uint32_t capture, base, master_current, follower_current, master_rate;
    uint32_t master_generation, master_epoch, master_token;
    uint32_t follower_generation, follower_epoch, follower_token;
} djlink_fixed_rate_t;
static inline void djlink_fixed_rate_start(djlink_fixed_rate_t *s,
    const djlink_sync_v7_t *m,const djlink_sync_v7_t *f,
    const djlink_sync_v3_t *phase,const djlink_sync_v3_result_t *applied)
{
    if(s->active || s->ended || applied->state!=DJLINK_V3_APPLIED || !phase->context.base_ppm ||
       phase->context.follower_token!=f->base.deck.token ||
       phase->context.follower_generation!=f->base.deck.generation ||
       phase->context.master_generation!=m->base.deck.generation ||
       phase->context.master_epoch!=m->base.deck.transport_epoch ||
       applied->post_epoch!=phase->context.follower_epoch+1 ||
       applied->post_epoch!=f->base.deck.transport_epoch) return;
    *s=(djlink_fixed_rate_t){.active=true,.capture=phase->context.request,.base=phase->context.base_ppm,
        .master_rate=m->base.deck.rate_ppm,.master_current=m->current,.follower_current=f->current,
        .master_generation=m->base.deck.generation,.master_epoch=m->base.deck.transport_epoch,
        .master_token=m->base.deck.token,.follower_generation=f->base.deck.generation,
        .follower_epoch=applied->post_epoch,.follower_token=f->base.deck.token};
}
static inline bool djlink_fixed_rate_continue(djlink_fixed_rate_t *s,
    const djlink_sync_v7_t *m,const djlink_sync_v7_t *f,bool fresh)
{
    if(!s->active) return false;
    const djlink_sync_v3_t *a=&m->base.deck,*b=&f->base.deck;
    /* Missing telemetry is not a new operation; the receiver holds its latch.
     * A changed transport is only acted on when the post-commit epoch arrives. */
    if(!fresh) return true;
    bool changed=(m->base.observation.valid && a->rate_ppm!=s->master_rate) || a->generation!=s->master_generation || a->token!=s->master_token ||
        (a->transport_epoch && a->transport_epoch!=s->master_epoch) || b->generation!=s->follower_generation ||
        b->token!=s->follower_token ||
        m->current!=s->master_current || f->current!=s->follower_current ||
        (b->transport_epoch && b->transport_epoch!=s->follower_epoch);
    if(changed) {s->active=false;s->ended=true;}
    return s->active;
}
