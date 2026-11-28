#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

/* One control producer; audio owner claims once per block without spinning.
 * Direction 0 cancels. Repeated inputs replace direction, never add distance. */
typedef struct {
    atomic_uint sequence,direction,called_us,cancel_sequence;
    uint32_t consumed,seen_cancel,epoch,id,inputs,first_us,armed_us,trigger,target,loops;
    int direction_value;
    bool armed,deferred,paused_request;
} djlink_audio_beat_jump_t;
typedef struct {
    uint32_t position,duration,rate_ppm,frames,now_us,loops;
    bool paused,busy,enabled;
} djlink_audio_beat_jump_view_t;
typedef struct {
    void *context;
    bool (*next)(void *,uint32_t,uint32_t *);
    bool (*jump)(void *,uint32_t,int,uint32_t *);
} djlink_audio_beat_jump_grid_t;
enum { DJLINK_BEAT_NONE,DJLINK_BEAT_ARM,DJLINK_BEAT_UPDATE,DJLINK_BEAT_FIRE,
       DJLINK_BEAT_DEFER,DJLINK_BEAT_CANCEL };
typedef struct { uint32_t event,id,inputs,trigger,target,offset,input_wait_us,quantize_wait_us;int direction; } djlink_audio_beat_jump_event_t;
void djlink_audio_beat_jump_init(djlink_audio_beat_jump_t *,uint32_t epoch);
bool djlink_audio_beat_jump_submit(djlink_audio_beat_jump_t *,int direction,uint32_t called_us);
djlink_audio_beat_jump_event_t djlink_audio_beat_jump_step(djlink_audio_beat_jump_t *,
    djlink_audio_beat_jump_view_t,const djlink_audio_beat_jump_grid_t *);
