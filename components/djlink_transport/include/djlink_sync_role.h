#pragma once
#include "djlink_sync_v3.h"
#include "djlink_rate.h"

static inline bool djlink_sync_master_notice(const djlink_sync_v3_t *p)
{return p->kind==DJLINK_V3_RATE && p->payload.rate.state==DJLINK_V3_RATE_MASTER;}

/* No movement or rate authority. The header is the sending Central/Follower;
 * the musical MASTER identity remains in the Master context. */
static inline djlink_sync_v3_t djlink_sync_role_packet(const djlink_sync_v3_t *master,
    const djlink_sync_v3_t *follower,uint64_t master_now)
{
    djlink_sync_v3_t p=*follower;p.kind=DJLINK_V3_NONE;
    p.context=(djlink_sync_v3_context_t){0};p.payload.rate=(djlink_sync_v3_rate_t){0};
    if(!master->generation || !master->transport_epoch || !follower->generation ||
       !follower->transport_epoch || !follower->token || !master_now) return p;
    unsigned base=follower->rate_ppm;
    if(base<DJLINK_ENGINE_RATE_MIN_PPM || base>DJLINK_ENGINE_RATE_MAX_PPM) base=1000000;
    p.kind=DJLINK_V3_RATE;
    p.context=(djlink_sync_v3_context_t){.master_generation=master->generation,.master_epoch=master->transport_epoch,
        .follower_generation=follower->generation,.follower_token=follower->token,
        .follower_epoch=follower->transport_epoch,.base_ppm=base};
    p.payload.rate=(djlink_sync_v3_rate_t){base,DJLINK_V3_RATE_MASTER,master_now,master_now+1000000,master->token};
    return p;
}
static inline bool djlink_sync_role_target(const djlink_sync_v3_t *p,uint32_t generation,uint32_t token,uint32_t epoch)
{
    return djlink_sync_master_notice(p) && p->context.master_generation==generation &&
        p->context.master_epoch==epoch && p->payload.rate.master_token==token;
}
