#include "djlink_audio_beat_jump.h"
#include <string.h>

void djlink_audio_beat_jump_init(djlink_audio_beat_jump_t *q,uint32_t epoch)
{memset(q,0,sizeof(*q));atomic_init(&q->sequence,0);atomic_init(&q->direction,0);atomic_init(&q->called_us,0);atomic_init(&q->cancel_sequence,0);q->epoch=epoch;}
bool djlink_audio_beat_jump_submit(djlink_audio_beat_jump_t *q,int direction,uint32_t called)
{
    if(!q || direction<-1 || direction>1) return false;
    unsigned s=atomic_load(&q->sequence);
    if((s&1U) || s>=UINT32_MAX-2) return false;
    atomic_store(&q->sequence,s+1);
    atomic_store(&q->direction,(unsigned)(direction+1));atomic_store(&q->called_us,called);
    if(!direction) atomic_store(&q->cancel_sequence,s+2);
    atomic_store(&q->sequence,s+2);return true;
}
static djlink_audio_beat_jump_event_t event(djlink_audio_beat_jump_t *q,unsigned kind,uint32_t now)
{
    return (djlink_audio_beat_jump_event_t){.event=kind,.id=q->id,.inputs=q->inputs,
        .trigger=q->trigger,.target=q->target,.direction=q->direction_value,
        .input_wait_us=now-q->first_us,.quantize_wait_us=q->armed?now-q->armed_us:0};
}
djlink_audio_beat_jump_event_t djlink_audio_beat_jump_step(djlink_audio_beat_jump_t *q,
    djlink_audio_beat_jump_view_t v,const djlink_audio_beat_jump_grid_t *g)
{
    djlink_audio_beat_jump_event_t none={0};
    unsigned s=atomic_load(&q->sequence),d=atomic_load(&q->direction),at=atomic_load(&q->called_us);
    unsigned cancel=atomic_load(&q->cancel_sequence);
    if((s&1U) || s!=atomic_load(&q->sequence)) return none;
    if(cancel!=q->seen_cancel) {
        djlink_audio_beat_jump_event_t e=event(q,q->armed || q->deferred?DJLINK_BEAT_CANCEL:DJLINK_BEAT_NONE,v.now_us);
        q->seen_cancel=cancel;q->consumed=cancel;q->armed=q->deferred=false;
        if(e.event) return e;
    }
    bool input=s!=q->consumed,active=q->armed || q->deferred;
    if(!v.enabled || (active && q->loops!=v.loops) || (input && d==1) || (v.paused && active && !input && !q->paused_request)) {
        q->consumed=s;
        djlink_audio_beat_jump_event_t e=event(q,active?DJLINK_BEAT_CANCEL:DJLINK_BEAT_NONE,v.now_us);
        q->armed=q->deferred=false;return e;
    }
    unsigned kind=DJLINK_BEAT_NONE;
    if(input) {
        unsigned count=(s-q->consumed)/2;q->consumed=s;
        if(!active) {q->first_us=at;q->inputs=0;q->loops=v.loops;q->id=s/2;}
        q->inputs=UINT32_MAX-q->inputs<count?UINT32_MAX:q->inputs+count;
        q->direction_value=(int)d-1;
        q->paused_request=v.paused;
        kind=active?DJLINK_BEAT_UPDATE:DJLINK_BEAT_ARM;
    }
    if(!input && !active) return none;
    if(v.busy) {
        q->armed=false;q->deferred=true;
        return input?event(q,DJLINK_BEAT_DEFER,v.now_us):none;
    }
    if(v.paused) {
        q->armed=q->deferred=false;
        if(!g->jump(g->context,v.position,q->direction_value,&q->target) || q->target>=v.duration) return event(q,DJLINK_BEAT_CANCEL,v.now_us);
        q->trigger=v.position;return event(q,DJLINK_BEAT_FIRE,v.now_us);
    }
    if(!q->armed) {
        uint64_t lead=((uint64_t)2*v.frames*v.rate_ppm+999999)/1000000;
        uint64_t from=(uint64_t)v.position+lead;
        if(from>=v.duration || !g->next(g->context,(uint32_t)from,&q->trigger) || q->trigger<=from || q->trigger>=v.duration) {
            q->deferred=false;return event(q,DJLINK_BEAT_CANCEL,v.now_us);
        }
        q->armed=true;q->deferred=false;q->armed_us=v.now_us;kind=DJLINK_BEAT_ARM;
    }
    if(!g->jump(g->context,q->trigger,q->direction_value,&q->target) || q->target>=v.duration || !v.rate_ppm) {
        djlink_audio_beat_jump_event_t e=event(q,DJLINK_BEAT_CANCEL,v.now_us);q->armed=false;return e;
    }
    uint64_t distance=q->trigger>v.position?q->trigger-v.position:0;
    uint64_t offset=(distance*1000000+v.rate_ppm-1)/v.rate_ppm;
    if(offset<v.frames) {
        djlink_audio_beat_jump_event_t e=event(q,DJLINK_BEAT_FIRE,v.now_us);e.offset=(uint32_t)offset;
        q->armed=false;return e;
    }
    return kind?event(q,kind,v.now_us):none;
}
