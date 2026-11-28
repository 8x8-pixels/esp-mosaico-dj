#include "djlink_rate.h"
#pragma once
#include "djlink_time.h"
#define DJLINK_SYNC_WIRE_SIZE 64
typedef struct {
    uint32_t session, sequence, generation, token, flags;
    uint64_t local_us;
    uint32_t phase, bpm_x100, rate_ppm;
    uint32_t command_token, command_generation, command_rate_ppm, command_base_ppm, command_state;
} djlink_sync_wire_t;
static inline bool djlink_sync_wire_valid(const djlink_sync_wire_t *f)
{
    return f && f->session && f->sequence && f->local_us<=INT64_MAX && !(f->flags&~7u) &&
        f->rate_ppm>=DJLINK_ENGINE_RATE_MIN_PPM && f->rate_ppm<=DJLINK_ENGINE_RATE_MAX_PPM && f->bpm_x100<=100000 && f->command_state<=5 &&
        (!f->command_rate_ppm || (f->command_token && f->command_generation && f->command_rate_ppm>=DJLINK_ENGINE_RATE_MIN_PPM &&
            f->command_rate_ppm<=DJLINK_ENGINE_RATE_MAX_PPM && f->command_base_ppm>=DJLINK_ENGINE_RATE_MIN_PPM && f->command_base_ppm<=DJLINK_ENGINE_RATE_MAX_PPM));
}
static inline bool djlink_sync_wire_encode(uint8_t out[64],const djlink_sync_wire_t *f)
{
    if (!out || !djlink_sync_wire_valid(f)) return false;
    out[0]='M';out[1]='B';out[2]=2;out[3]=0;
    djlink_put_u32(out+4,f->session);djlink_put_u32(out+8,f->sequence);
    djlink_put_u32(out+12,f->generation);djlink_put_u32(out+16,f->token);djlink_put_u32(out+20,f->flags);
    djlink_put_u64(out+24,f->local_us);djlink_put_u32(out+32,f->phase);djlink_put_u32(out+36,f->bpm_x100);
    djlink_put_u32(out+40,f->rate_ppm);djlink_put_u32(out+44,f->command_token);djlink_put_u32(out+48,f->command_generation);
    djlink_put_u32(out+52,f->command_rate_ppm);djlink_put_u32(out+56,f->command_base_ppm);djlink_put_u32(out+60,f->command_state);
    return true;
}
static inline bool djlink_sync_wire_decode(const uint8_t *in,size_t size,djlink_sync_wire_t *f)
{
    if (!in || !f || size!=64 || in[0]!='M' || in[1]!='B' || in[2]!=2 || in[3]) return false;
    *f=(djlink_sync_wire_t){.session=djlink_get_u32(in+4),.sequence=djlink_get_u32(in+8),
        .generation=djlink_get_u32(in+12),.token=djlink_get_u32(in+16),.flags=djlink_get_u32(in+20),
        .local_us=djlink_get_u64(in+24),.phase=djlink_get_u32(in+32),.bpm_x100=djlink_get_u32(in+36),
        .rate_ppm=djlink_get_u32(in+40),.command_token=djlink_get_u32(in+44),.command_generation=djlink_get_u32(in+48),
        .command_rate_ppm=djlink_get_u32(in+52),.command_base_ppm=djlink_get_u32(in+56),.command_state=djlink_get_u32(in+60)};
    return djlink_sync_wire_valid(f);
}
