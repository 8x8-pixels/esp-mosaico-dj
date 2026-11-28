#include "djlink_audio_pcm_trace.h"
#include <string.h>

_Static_assert(sizeof(djlink_audio_pcm_trace_event_t)==64,"PCM trace record budget");
_Static_assert(sizeof(djlink_audio_pcm_trace_t)<=1280,"PCM trace queue/owner budget");
_Static_assert(ATOMIC_INT_LOCK_FREE==2,"PCM trace requires lock-free indices");
void djlink_audio_pcm_trace_init(djlink_audio_pcm_trace_t *t)
{
    memset(t,0,sizeof(*t));atomic_init(&t->write,0);atomic_init(&t->read,0);atomic_init(&t->dropped,0);
}
static void emit(djlink_audio_pcm_trace_t *t,djlink_audio_pcm_trace_event_t e)
{
    uint32_t w=atomic_load_explicit(&t->write,memory_order_relaxed);
    uint32_t r=atomic_load_explicit(&t->read,memory_order_acquire);
    if(w-r>=16) {atomic_fetch_add_explicit(&t->dropped,1,memory_order_relaxed);return;}
    t->events[w%16]=e;atomic_store_explicit(&t->write,w+1,memory_order_release);
}
void djlink_audio_pcm_trace_note(djlink_audio_pcm_trace_t *t,djlink_audio_pcm_trace_event_t e) {emit(t,e);}
void djlink_audio_pcm_trace_finish(djlink_audio_pcm_trace_t *t,uint32_t kind,uint32_t now,
    uint32_t prepares,uint32_t cancelled,uint32_t misses,uint32_t risk)
{
    if(!t->pending) return;
    djlink_audio_pcm_trace_event_t e=t->active;e.kind=kind;e.wait_us=now-t->accepted_at;
    e.prepares=prepares-t->prepare_base;e.cancelled=cancelled-t->cancel_base;e.miss_blocks=misses-t->miss_base;e.risk=risk;
    emit(t,e);t->pending=false;
}
void djlink_audio_pcm_trace_begin(djlink_audio_pcm_trace_t *t,djlink_audio_pcm_trace_event_t e,
    bool accepted,uint32_t now,uint32_t called,uint32_t prepares,uint32_t cancelled,uint32_t misses)
{
    if(accepted) djlink_audio_pcm_trace_finish(t,DJLINK_PCM_TRACE_SUPERSEDED,now,prepares,cancelled,misses,e.risk);
    e.kind=accepted?DJLINK_PCM_TRACE_ACCEPT:DJLINK_PCM_TRACE_REJECT;
    e.dispatch_us=now-called;e.wait_us=e.prepares=e.cancelled=e.miss_blocks=0;emit(t,e);
    if(!accepted) return;
    t->active=e;t->accepted_at=now;t->prepare_base=prepares;t->cancel_base=cancelled;t->miss_base=misses;t->pending=true;t->target_seen=false;
}
void djlink_audio_pcm_trace_target(djlink_audio_pcm_trace_t *t,uint32_t now,
    uint32_t prepares,uint32_t cancelled,uint32_t misses,uint32_t risk)
{
    if(!t->pending || t->target_seen) return;
    djlink_audio_pcm_trace_event_t e=t->active;e.kind=DJLINK_PCM_TRACE_TARGET;e.wait_us=now-t->accepted_at;
    e.prepares=prepares-t->prepare_base;e.cancelled=cancelled-t->cancel_base;e.miss_blocks=misses-t->miss_base;e.risk=risk;
    emit(t,e);t->target_seen=true;
}
bool djlink_audio_pcm_trace_read(djlink_audio_pcm_trace_t *t,djlink_audio_pcm_trace_event_t *e)
{
    uint32_t r=atomic_load_explicit(&t->read,memory_order_relaxed);
    if(r==atomic_load_explicit(&t->write,memory_order_acquire)) return false;
    *e=t->events[r%16];atomic_store_explicit(&t->read,r+1,memory_order_release);return true;
}
