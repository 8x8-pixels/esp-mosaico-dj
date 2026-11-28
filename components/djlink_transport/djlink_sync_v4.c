#include "djlink_sync_v4.h"
#include "djlink_time.h"
#include <math.h>
#include <string.h>

static djlink_sync_v3_t legacy(const djlink_sync_v4_t *f)
{
    djlink_sync_v3_t g=*f;g.flags&=~DJLINK_V4_TRANSITION;
    if(f->flags&DJLINK_V4_TRANSITION) g.phase=0;
    return g;
}
bool djlink_sync_v4_valid(const djlink_sync_v4_t *f)
{
    if(!f || (f->flags&~15u)) return false;
    if(f->flags&DJLINK_V4_TRANSITION) {
        if(!(f->flags&1u) || (f->flags&2u) || !f->bpm_x100) return false;
    } else if(!(f->flags&2u) && f->phase) return false;
    djlink_sync_v3_t g=legacy(f);return djlink_sync_v3_valid(&g);
}
bool djlink_sync_v4_encode(uint8_t out[DJLINK_SYNC_V4_SIZE],const djlink_sync_v4_t *f)
{
    if(!out || !djlink_sync_v4_valid(f)) return false;
    uint8_t b[DJLINK_SYNC_V4_SIZE];djlink_sync_v3_t g=legacy(f);
    if(!djlink_sync_v3_encode(b,&g)) return false;
    b[2]=4;djlink_put_u32(b+20,f->flags);djlink_put_u32(b+32,f->phase);
    memcpy(out,b,sizeof(b));return true;
}
bool djlink_sync_v4_decode(const uint8_t *b,size_t n,djlink_sync_v4_t *out)
{
    if(!b || !out || n!=DJLINK_SYNC_V4_SIZE || b[2]!=4) return false;
    uint8_t v3[DJLINK_SYNC_V4_SIZE];memcpy(v3,b,n);v3[2]=3;
    uint32_t flags=djlink_get_u32(b+20),phase=djlink_get_u32(b+32);
    djlink_put_u32(v3+20,flags&~DJLINK_V4_TRANSITION);
    if(flags&DJLINK_V4_TRANSITION) djlink_put_u32(v3+32,0);
    djlink_sync_v4_t f;
    if(!djlink_sync_v3_decode(v3,n,&f)) return false;
    f.flags=flags;f.phase=phase;
    if(!djlink_sync_v4_valid(&f)) return false;
    *out=f;return true;
}
bool djlink_sync_v4_receive_valid(const djlink_sync_v4_t *f,uint32_t session,uint32_t last,bool central,bool verified)
{
    if(!djlink_sync_v4_valid(f)) return false;
    djlink_sync_v3_t g=legacy(f);
    return djlink_sync_v3_receive_valid(&g,session,last,central,verified);
}
bool djlink_sync_v4_bound(double beats,uint32_t *q32)
{
    if(!q32 || !isfinite(beats) || beats<0) return false;
    double q=ceil(beats*4294967296.0);
    if(q>UINT32_MAX) return false;
    *q32=(uint32_t)q;return true;
}
