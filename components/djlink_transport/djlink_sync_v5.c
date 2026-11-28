#include "djlink_sync_v5.h"
#include "djlink_rate.h"
#include "djlink_time.h"
#include <string.h>

static bool metadata_zero(const djlink_rate_observation_t *o)
{
    return !o->local_us && !o->output_frame && !o->source_micro && !o->adoption_us && !o->adoption_frame &&
        !o->source_epoch && !o->transport_epoch && !o->journal_generation && !o->adoption_sequence &&
        !o->request_sequence && !o->applied_request_sequence && !o->sequence && !o->rate_ppm &&
        !o->sample_rate && !o->phase_q32 && !o->bpm_x100 && !o->valid && !o->phase_valid && !o->adoption_known;
}
void djlink_sync_v5_attach(djlink_sync_v5_t *f,const djlink_rate_observation_t *o)
{
    if(!f) return;
    f->deck.flags&=7u;f->deck.flags&=~2u;f->deck.phase=0;
    f->observation=(djlink_rate_observation_t){0};
    if(!o || !o->valid || !(f->deck.flags&1u)) return;
    f->observation=*o;f->deck.flags|=DJLINK_V5_SOURCE_VALID;
    if(o->adoption_known) f->deck.flags|=DJLINK_V5_ADOPTION_KNOWN;
    if(o->phase_valid) f->deck.flags|=2u;
    f->deck.local_us=o->local_us;f->deck.transport_epoch=o->transport_epoch;
    f->deck.rate_ppm=o->rate_ppm;f->deck.phase=o->phase_q32;f->deck.bpm_x100=o->bpm_x100;
}
bool djlink_sync_v5_valid(const djlink_sync_v5_t *f)
{
    if(!f || (f->deck.flags&~31u)) return false;
    djlink_sync_v3_t d=f->deck;d.flags&=7;
    if(!djlink_sync_v3_valid(&d)) return false;
    const djlink_rate_observation_t *o=&f->observation;
    if(!(f->deck.flags&DJLINK_V5_SOURCE_VALID))
        return !(f->deck.flags&(DJLINK_V5_ADOPTION_KNOWN|2u)) && !d.phase && metadata_zero(o);
    if(!o->valid || !(d.flags&1u) || o->phase_valid!=((d.flags&2u)!=0) ||
       o->adoption_known!=((f->deck.flags&DJLINK_V5_ADOPTION_KNOWN)!=0) || o->sample_rate!=48000 ||
       !o->source_epoch || o->source_epoch==UINT32_MAX || !o->journal_generation || !o->adoption_sequence ||
       !o->sequence || o->sequence==UINT32_MAX || o->applied_request_sequence>o->request_sequence ||
       o->local_us!=d.local_us || o->transport_epoch!=d.transport_epoch ||
       !o->transport_epoch || o->rate_ppm!=d.rate_ppm || o->phase_q32!=d.phase || o->bpm_x100!=d.bpm_x100 ||
       (!o->phase_valid && o->phase_q32)) return false;
    if(o->adoption_known) return o->adoption_us && o->adoption_us<=o->local_us && o->adoption_frame<=o->output_frame;
    return !o->adoption_us && !o->adoption_frame;
}
bool djlink_sync_v5_encode(uint8_t out[DJLINK_SYNC_V5_SIZE],const djlink_sync_v5_t *f)
{
    if(!out || !djlink_sync_v5_valid(f)) return false;
    djlink_sync_v3_t d=f->deck;d.flags&=7;
    /* Validate before touching caller output. v3 encode is deterministic. */
    if(!djlink_sync_v3_encode(out,&d)) return false;
    out[2]=5;djlink_put_u32(out+20,f->deck.flags);
    const djlink_rate_observation_t *o=&f->observation;
    djlink_put_u64(out+120,o->output_frame);djlink_put_u64(out+128,o->source_micro);
    djlink_put_u64(out+136,o->adoption_us);djlink_put_u64(out+144,o->adoption_frame);
    uint32_t words[]={o->journal_generation,o->adoption_sequence,o->request_sequence,
        o->applied_request_sequence,o->source_epoch,o->sequence};
    for(unsigned n=0;n<6;n++) djlink_put_u32(out+152+n*4,words[n]);
    return true;
}
bool djlink_sync_v5_decode(const uint8_t *data,size_t n,djlink_sync_v5_t *out)
{
    if(!data || !out || n!=DJLINK_SYNC_V5_SIZE || data[2]!=5) return false;
    uint8_t b[DJLINK_SYNC_V3_SIZE];memcpy(b,data,sizeof(b));b[2]=3;
    uint32_t flags=djlink_get_u32(data+20);djlink_put_u32(b+20,flags&7u);
    djlink_sync_v5_t f={0};
    if(!djlink_sync_v3_decode(b,sizeof(b),&f.deck)) return false;
    f.deck.flags=flags;
    djlink_rate_observation_t *o=&f.observation;
    o->output_frame=djlink_get_u64(data+120);o->source_micro=djlink_get_u64(data+128);
    o->adoption_us=djlink_get_u64(data+136);o->adoption_frame=djlink_get_u64(data+144);
    o->journal_generation=djlink_get_u32(data+152);o->adoption_sequence=djlink_get_u32(data+156);
    o->request_sequence=djlink_get_u32(data+160);o->applied_request_sequence=djlink_get_u32(data+164);
    o->source_epoch=djlink_get_u32(data+168);o->sequence=djlink_get_u32(data+172);
    if(flags&DJLINK_V5_SOURCE_VALID) {
        o->valid=true;o->adoption_known=(flags&DJLINK_V5_ADOPTION_KNOWN)!=0;o->phase_valid=(flags&2)!=0;
        o->local_us=f.deck.local_us;o->transport_epoch=f.deck.transport_epoch;o->rate_ppm=f.deck.rate_ppm;
        o->sample_rate=48000;o->phase_q32=f.deck.phase;o->bpm_x100=f.deck.bpm_x100;
    }
    if(!djlink_sync_v5_valid(&f)) return false;
    *out=f;return true;
}
bool djlink_sync_v5_receive_valid(const djlink_sync_v5_t *f,uint32_t session,uint32_t last,bool central,bool verified)
{
    if(!djlink_sync_v5_valid(f)) return false;
    djlink_sync_v3_t d=f->deck;d.flags&=7;
    return djlink_sync_v3_receive_valid(&d,session,last,central,verified);
}
