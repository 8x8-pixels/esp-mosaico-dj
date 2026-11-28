#include "djlink_sync_v3.h"
#include "djlink_time.h"
#include "djlink_rate.h"
#include <string.h>

static bool rate(uint32_t r) { return r>=DJLINK_ENGINE_RATE_MIN_PPM && r<=DJLINK_ENGINE_RATE_MAX_PPM; }
static bool identity(uint32_t n) { return n && n<UINT32_MAX; }
static bool times(uint64_t a,uint64_t b) { return a && b<=INT64_MAX && b>=a && b-a<=1000000; }
bool djlink_sync_v3_valid(const djlink_sync_v3_t *f)
{
    if(!f || f->kind>DJLINK_V3_RATE || !identity(f->session) || !identity(f->sequence) ||
       f->generation==UINT32_MAX || f->transport_epoch==UINT32_MAX || f->token==UINT32_MAX ||
       !f->local_us || f->local_us>INT64_MAX || (f->flags&~7u) || !rate(f->rate_ppm) || f->bpm_x100>100000) return false;
    if((f->flags&3u) && (!identity(f->generation) || !identity(f->transport_epoch))) return false;
    if((f->flags&2u) && !f->bpm_x100) return false;
    const djlink_sync_v3_context_t *c=&f->context;
    if(f->kind==DJLINK_V3_NONE) {
        return !c->request && !c->revision && !c->apply && !c->master_generation && !c->master_epoch &&
            !c->follower_generation && !c->follower_token && !c->follower_epoch && !c->base_ppm;
    }
    if(!identity(c->master_generation) || !identity(c->master_epoch) || !identity(c->follower_generation) ||
       !identity(c->follower_token) || !identity(c->follower_epoch) || !rate(c->base_ppm)) return false;
    if(f->kind==DJLINK_V3_RATE) {
        const djlink_sync_v3_rate_t *p=&f->payload.rate;
        return !c->request && !c->revision && !c->apply && rate(p->rate_ppm) && p->state<=5 &&
            p->master_token<UINT32_MAX && times(p->reference_us,p->expires_us);
    }
    if(!identity(c->request) || !identity(c->revision) || !identity(c->apply)) return false;
    if(f->kind==DJLINK_V3_PHASE) {
        const djlink_sync_v3_phase_t *p=&f->payload.phase;
        return p->bpm_q16 && p->bpm_q16<=1000u*65536u && p->master_token<UINT32_MAX &&
            times(p->reference_us,p->expires_us) && (p->operation==DJLINK_V3_PREPARE || p->operation==DJLINK_V3_CANCEL);
    }
    const djlink_sync_v3_result_t *p=&f->payload.result;
    if(p->state<DJLINK_V3_RECEIVED || p->state>DJLINK_V3_FAILED || p->master_token==UINT32_MAX) return false;
    if(p->state==DJLINK_V3_APPLIED) return p->reference_us && p->applied_us>=p->reference_us &&
        p->applied_us<=INT64_MAX && identity(p->post_epoch) && p->post_epoch>c->follower_epoch;
    return !p->applied_us && !p->reference_us && !p->source_frame && !p->post_epoch;
}

bool djlink_sync_v3_encode(uint8_t out[DJLINK_SYNC_V3_SIZE],const djlink_sync_v3_t *f)
{
    if(!out || !djlink_sync_v3_valid(f)) return false;
    uint8_t b[DJLINK_SYNC_V3_SIZE]={0};
    b[0]='M';b[1]='B';b[2]=3;b[3]=(uint8_t)f->kind;
    uint32_t h[]={f->session,f->sequence,f->generation,f->token,f->flags};
    for(unsigned i=0;i<5;i++) djlink_put_u32(b+4+4*i,h[i]);
    djlink_put_u64(b+24,f->local_us);
    djlink_put_u32(b+32,f->phase);djlink_put_u32(b+36,f->bpm_x100);
    djlink_put_u32(b+40,f->rate_ppm);djlink_put_u32(b+44,f->transport_epoch);
    if(f->kind!=DJLINK_V3_NONE) {
        const djlink_sync_v3_context_t *c=&f->context;
        uint32_t w[]={c->request,c->revision,c->apply,c->master_generation,c->master_epoch,
            c->follower_generation,c->follower_token,c->follower_epoch,c->base_ppm};
        for(unsigned i=0;i<9;i++) djlink_put_u32(b+48+4*i,w[i]);
        if(f->kind==DJLINK_V3_PHASE) {
            const djlink_sync_v3_phase_t *p=&f->payload.phase;
            djlink_put_u32(b+84,p->bpm_q16);djlink_put_u32(b+88,p->phase);
            djlink_put_u64(b+92,p->reference_us);djlink_put_u64(b+100,p->expires_us);
            djlink_put_u32(b+108,p->master_token);djlink_put_u32(b+112,p->operation);
        } else if(f->kind==DJLINK_V3_RATE) {
            const djlink_sync_v3_rate_t *p=&f->payload.rate;
            djlink_put_u32(b+84,p->rate_ppm);djlink_put_u32(b+88,p->state);
            djlink_put_u64(b+92,p->reference_us);djlink_put_u64(b+100,p->expires_us);djlink_put_u32(b+108,p->master_token);
        } else {
            const djlink_sync_v3_result_t *p=&f->payload.result;
            djlink_put_u32(b+84,p->state);djlink_put_u64(b+92,p->applied_us);djlink_put_u64(b+100,p->reference_us);
            djlink_put_u32(b+108,p->source_frame);djlink_put_u32(b+112,p->post_epoch);djlink_put_u32(b+116,p->master_token);
        }
    }
    memcpy(out,b,sizeof(b));return true;
}

bool djlink_sync_v3_decode(const uint8_t *b,size_t n,djlink_sync_v3_t *out)
{
    if(!b || !out || n!=DJLINK_SYNC_V3_SIZE || b[0]!='M' || b[1]!='B' || b[2]!=3 || b[3]>DJLINK_V3_RATE) return false;
    djlink_sync_v3_t f={.kind=b[3],.session=djlink_get_u32(b+4),.sequence=djlink_get_u32(b+8),
        .generation=djlink_get_u32(b+12),.token=djlink_get_u32(b+16),.flags=djlink_get_u32(b+20),
        .local_us=djlink_get_u64(b+24),.phase=djlink_get_u32(b+32),.bpm_x100=djlink_get_u32(b+36),
        .rate_ppm=djlink_get_u32(b+40),.transport_epoch=djlink_get_u32(b+44)};
    f.context=(djlink_sync_v3_context_t){djlink_get_u32(b+48),djlink_get_u32(b+52),djlink_get_u32(b+56),
        djlink_get_u32(b+60),djlink_get_u32(b+64),djlink_get_u32(b+68),djlink_get_u32(b+72),djlink_get_u32(b+76),djlink_get_u32(b+80)};
    if(f.kind==DJLINK_V3_PHASE) f.payload.phase=(djlink_sync_v3_phase_t){djlink_get_u32(b+84),djlink_get_u32(b+88),
        djlink_get_u64(b+92),djlink_get_u64(b+100),djlink_get_u32(b+108),djlink_get_u32(b+112)};
    else if(f.kind==DJLINK_V3_RATE) f.payload.rate=(djlink_sync_v3_rate_t){djlink_get_u32(b+84),djlink_get_u32(b+88),
        djlink_get_u64(b+92),djlink_get_u64(b+100),djlink_get_u32(b+108)};
    else if(f.kind==DJLINK_V3_RESULT) f.payload.result=(djlink_sync_v3_result_t){djlink_get_u32(b+84),
        djlink_get_u64(b+92),djlink_get_u64(b+100),djlink_get_u32(b+108),djlink_get_u32(b+112),djlink_get_u32(b+116)};
    /* Canonical re-encoding also checks every reserved byte, without relying on padding. */
    uint8_t canonical[DJLINK_SYNC_V3_SIZE];
    if(!djlink_sync_v3_encode(canonical,&f) || memcmp(canonical,b,n)) return false;
    *out=f;return true;
}

bool djlink_sync_v3_receive_valid(const djlink_sync_v3_t *f,uint32_t session,uint32_t last,bool central,bool verified)
{
    if(!djlink_sync_v3_valid(f) || f->session!=session || f->sequence<=last || (!verified && f->kind!=DJLINK_V3_NONE)) return false;
    if(f->kind==DJLINK_V3_NONE) return true;
    if(central) return f->kind==DJLINK_V3_RESULT && f->context.follower_generation==f->generation &&
        f->context.follower_token==f->token;
    if(f->kind!=DJLINK_V3_PHASE && f->kind!=DJLINK_V3_RATE) return false;
    if(f->kind==DJLINK_V3_PHASE && f->payload.phase.operation==DJLINK_V3_CANCEL) return true;
    if(f->kind==DJLINK_V3_RATE && f->payload.rate.state==DJLINK_V3_RATE_MASTER)
        return f->context.follower_generation==f->generation && f->context.follower_epoch==f->transport_epoch &&
            f->context.follower_token==f->token;
    uint32_t token=f->kind==DJLINK_V3_PHASE?f->payload.phase.master_token:f->payload.rate.master_token;
    return f->context.master_generation==f->generation && f->context.master_epoch==f->transport_epoch && token==f->token;
}
