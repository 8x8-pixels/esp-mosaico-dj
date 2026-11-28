#include "djlink_sync_v7.h"
#include "djlink_time.h"
#include <string.h>
bool djlink_sync_v7_valid(const djlink_sync_v7_t *f)
{
    if(!f || !djlink_sync_v5_valid(&f->base) || f->current==UINT32_MAX ||
       f->intent_token==UINT32_MAX || f->intent_sequence>f->current || (!f->intent_token != !f->intent_sequence) || f->barrier>f->current || f->state_flags&~31u || f->epoch==UINT32_MAX ||
       f->event_ack==UINT32_MAX || (f->current && !f->epoch) ||
       ((f->state_flags&DJLINK_V7_SCRATCH) && !(f->state_flags&DJLINK_V7_ACTIVE))) return false;
    const djlink_operation_event_t *e=&f->event;
    if(e->sequence) {
        if(!djlink_operation_valid(e) || e->sequence>f->current) return false;
    } else if(e->parent || e->reason || e->stage || e->epoch || e->reference_us || e->output_frame) return false;
    if(f->base.deck.kind==DJLINK_V3_PHASE || f->base.deck.kind==DJLINK_V3_RESULT) {
        if(f->capture_reason<DJLINK_OP_SYNC || f->capture_reason>DJLINK_OP_SEEK) return false;
        if(f->base.deck.context.request!=f->base.deck.context.apply) return false;
        for(unsigned n=0;n<2;n++) if(f->bind.sequence[n]==UINT32_MAX || f->bind.barrier[n]>f->bind.sequence[n]) return false;
    } else if(f->bind.sequence[0] || f->bind.sequence[1] || f->bind.barrier[0] || f->bind.barrier[1] || f->capture_reason) return false;
    if(f->result_ack) return f->result_ack<UINT32_MAX && f->revision_ack && f->revision_ack<UINT32_MAX &&
        f->state_ack>=DJLINK_V3_APPLIED && f->state_ack<=DJLINK_V3_FAILED;
    return !f->revision_ack && !f->state_ack;
}
bool djlink_sync_v7_encode(uint8_t out[DJLINK_SYNC_V7_SIZE],const djlink_sync_v7_t *f)
{
    if(!out || !djlink_sync_v7_valid(f)) return false;
    /* All checks precede writing caller memory. */
    if(!djlink_sync_v5_encode(out,&f->base)) return false;
    out[2]=7;
    uint32_t w[]={f->current,f->barrier,f->state_flags,f->epoch,f->event_ack,
        f->event.sequence,f->event.parent};
    for(unsigned n=0;n<7;n++) djlink_put_u32(out+176+4*n,w[n]);
    out[204]=(uint8_t)f->event.reason;out[205]=(uint8_t)(f->event.reason>>8);out[206]=f->event.stage;out[207]=0;
    djlink_put_u32(out+208,f->event.epoch);djlink_put_u64(out+212,f->event.reference_us);djlink_put_u64(out+220,f->event.output_frame);
    uint32_t tail[]={f->bind.sequence[0],f->bind.sequence[1],f->bind.barrier[0],f->bind.barrier[1],
        f->result_ack,f->revision_ack,f->state_ack,f->capture_reason,f->intent_token,f->intent_sequence};
    for(unsigned n=0;n<10;n++) djlink_put_u32(out+228+4*n,tail[n]);
    return true;
}
bool djlink_sync_v7_decode(const uint8_t *data,size_t size,djlink_sync_v7_t *out)
{
    if(!data || !out || size!=DJLINK_SYNC_V7_SIZE || data[2]!=7 || data[207]) return false;
    uint8_t bytes[DJLINK_SYNC_V5_SIZE];memcpy(bytes,data,sizeof(bytes));bytes[2]=5;
    djlink_sync_v7_t f={0};
    if(!djlink_sync_v5_decode(bytes,sizeof(bytes),&f.base)) return false;
    f.current=djlink_get_u32(data+176);f.barrier=djlink_get_u32(data+180);
    f.state_flags=djlink_get_u32(data+184);f.epoch=djlink_get_u32(data+188);f.event_ack=djlink_get_u32(data+192);
    f.event=(djlink_operation_event_t){.sequence=djlink_get_u32(data+196),.parent=djlink_get_u32(data+200),
        .reason=(uint16_t)(data[204]|((uint16_t)data[205]<<8)),.stage=data[206],.epoch=djlink_get_u32(data+208),
        .reference_us=djlink_get_u64(data+212),.output_frame=djlink_get_u64(data+220)};
    for(unsigned n=0;n<2;n++) {f.bind.sequence[n]=djlink_get_u32(data+228+4*n);f.bind.barrier[n]=djlink_get_u32(data+236+4*n);}
    f.result_ack=djlink_get_u32(data+244);f.revision_ack=djlink_get_u32(data+248);f.state_ack=djlink_get_u32(data+252);
    f.capture_reason=djlink_get_u32(data+256);
    f.intent_token=djlink_get_u32(data+260);f.intent_sequence=djlink_get_u32(data+264);
    if(!djlink_sync_v7_valid(&f)) return false;
    *out=f;return true;
}
bool djlink_sync_v7_receive_valid(const djlink_sync_v7_t *f,uint32_t session,uint32_t last,bool central,bool verified)
{
    if(!djlink_sync_v7_valid(f)) return false;
    const djlink_sync_v3_t *d=&f->base.deck;
    if(central && verified && d->kind==DJLINK_V3_RESULT)
        return d->session==session && d->sequence>last;
    return djlink_sync_v5_receive_valid(&f->base,session,last,central,verified);
}
bool djlink_sync_v7_result_matches(const djlink_sync_v7_t *f,uint32_t session,
    const djlink_sync_v3_context_t *c,const djlink_capture_bind_t *bind,uint32_t master_token)
{
    if(!c || !bind || !djlink_sync_v7_valid(f) || f->base.deck.kind!=DJLINK_V3_RESULT || f->base.deck.session!=session ||
       !djlink_capture_bind_equal(&f->bind,bind)) return false;
    const djlink_sync_v3_context_t *r=&f->base.deck.context;
    return r->request==c->request && r->apply==c->apply && r->revision<=c->revision &&
        r->master_generation==c->master_generation && r->master_epoch==c->master_epoch &&
        r->follower_generation==c->follower_generation && r->follower_token==c->follower_token &&
        r->follower_epoch==c->follower_epoch && f->base.deck.payload.result.master_token==master_token &&
        (f->base.deck.payload.result.state!=DJLINK_V3_APPLIED || f->base.deck.payload.result.post_epoch==c->follower_epoch+1);
}
