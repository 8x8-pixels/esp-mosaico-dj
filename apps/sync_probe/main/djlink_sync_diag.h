#pragma once
#include "djlink_gui_link.h"
#include "djlink_phase_capture.h"
#include <math.h>

static inline int32_t djlink_sync_diag_number(double value)
{
    if(!isfinite(value)) return INT32_MIN;
    if(value<=INT32_MIN) return INT32_MIN;
    if(value>=INT32_MAX) return INT32_MAX;
    return (int32_t)llround(value);
}
static inline unsigned djlink_sync_loss_conditions(const djlink_phase_capture_t *capture,
    const djlink_sync_v3_t *m,const djlink_sync_v3_t *f,
    const djlink_follow_anchor_t *ma,const djlink_follow_anchor_t *fa,
    bool ready,bool fresh,bool allowed,uint64_t now)
{
    unsigned flags=(!fresh?DJLINK_LOSS_PEER:0) | (!ready?DJLINK_LOSS_CLOCK:0) |
        (ready && fresh && !allowed?DJLINK_LOSS_MAPPING:0) |
        (!(m->flags&2)?DJLINK_LOSS_MASTER_ANCHOR:0) | (!(f->flags&2)?DJLINK_LOSS_FOLLOWER_ANCHOR:0) |
        (!ma->playing?DJLINK_LOSS_MASTER_STOP:0) | (!fa->playing?DJLINK_LOSS_FOLLOWER_STOP:0);
    if(!isfinite(ma->age_us) || !isfinite(fa->age_us) || ma->age_us<0 || fa->age_us<0 ||
        ma->age_us>1000000 || fa->age_us>1000000) flags|=DJLINK_LOSS_AGE;
    (void)now; /* No LOCK dwell/gap state remains. */
    if(m->generation!=capture->master_generation || m->transport_epoch!=capture->master_epoch ||
        m->token!=capture->master_token) flags|=DJLINK_LOSS_MASTER_CONTEXT;
    if(f->transport_epoch!=(capture->applied.state==DJLINK_V3_APPLIED?capture->applied.post_epoch:capture->pre_epoch) || f->generation!=capture->generation || f->token!=capture->token)
        flags|=DJLINK_LOSS_FOLLOWER_CONTEXT;
    if(!m->generation || !m->transport_epoch || !f->generation || !f->transport_epoch || !f->token || !(f->flags&4))
        flags|=DJLINK_LOSS_IDENTITY;
    return flags;
}
static inline unsigned djlink_sync_loss_output(unsigned flags,bool role,unsigned kind,unsigned state)
{
    if(!role) flags|=DJLINK_LOSS_ROLE;
    if(kind==DJLINK_V3_RATE && state==DJLINK_UI_SYNC_RANGE) flags|=DJLINK_LOSS_RANGE;
    return flags;
}
