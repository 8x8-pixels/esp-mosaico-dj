#include "djlink_operation_stream.h"
#include <string.h>
void djlink_operation_stream_init(djlink_operation_stream_t *s)
{
    memset(s,0,sizeof(*s));atomic_init(&s->command_write,0);atomic_init(&s->command_read,0);
    atomic_init(&s->event_write,0);atomic_init(&s->event_read,0);atomic_init(&s->lost,false);
    atomic_init(&s->desired_serial,0);atomic_init(&s->desired_parent,0);atomic_init(&s->desired_scratch,0);
}
bool djlink_operation_stream_command(djlink_operation_stream_t *s,djlink_operation_command_t c)
{
    if(!s || !c.parent || c.parent==UINT32_MAX || c.reason<DJLINK_OP_SYNC || c.reason>DJLINK_OP_BEAT_JUMP ||
       c.stage<DJLINK_OP_BEGIN || c.stage>DJLINK_OP_ABORT) return false;
    unsigned w=atomic_load_explicit(&s->command_write,memory_order_relaxed);
    unsigned r=atomic_load_explicit(&s->command_read,memory_order_acquire);
    if(w-r>=8 && c.stage==DJLINK_OP_BEGIN) {atomic_store(&s->lost,true);return false;}
    unsigned serial=atomic_load(&s->desired_serial);
    if(serial>=UINT32_MAX-2) {atomic_store(&s->lost,true);return false;}
    atomic_store(&s->desired_serial,serial+1);
    if(c.stage==DJLINK_OP_BEGIN) {
        atomic_store(&s->desired_parent,c.parent);
        if(c.reason==DJLINK_OP_SCRATCH) atomic_store(&s->desired_scratch,c.parent);
    } else {
        if(atomic_load(&s->desired_parent)==c.parent) atomic_store(&s->desired_parent,0);
        if(c.reason==DJLINK_OP_SCRATCH && atomic_load(&s->desired_scratch)==c.parent) atomic_store(&s->desired_scratch,0);
    }
    atomic_store(&s->desired_serial,serial+2);
    if(w-r>=8) {atomic_store_explicit(&s->lost,true,memory_order_release);return false;}
    s->commands[w%8]=c;atomic_store_explicit(&s->command_write,w+1,memory_order_release);return true;
}
void djlink_operation_stream_tick(djlink_operation_stream_t *s,uint32_t epoch,uint64_t reference,uint64_t frame,bool stable)
{
    if(!s || !epoch || epoch==UINT32_MAX || !reference || reference>INT64_MAX) return;
    if(atomic_load_explicit(&s->lost,memory_order_acquire)) s->view.gap=true;
    s->view.epoch=epoch;
    for(unsigned n=0;n<8;n++) {
        unsigned r=atomic_load_explicit(&s->command_read,memory_order_relaxed);
        unsigned w=atomic_load_explicit(&s->command_write,memory_order_acquire);
        if(r==w) break;
        djlink_operation_command_t c=s->commands[r%8];
        if(c.stage==DJLINK_OP_COMPLETE && !stable) break;
        atomic_store_explicit(&s->command_read,r+1,memory_order_release);
        if(s->view.current>=UINT32_MAX-1) {s->view.gap=true;atomic_store(&s->lost,true);break;}
        if(c.stage==DJLINK_OP_BEGIN) {
            s->active_parent=c.parent;
            if(c.reason==DJLINK_OP_SCRATCH) s->scratch_parent=c.parent;
        } else {
            if(c.parent==s->active_parent) s->active_parent=0;
            if(c.reason==DJLINK_OP_SCRATCH && c.parent==s->scratch_parent) s->scratch_parent=0;
        }
        djlink_operation_event_t e={.sequence=++s->view.current,.parent=c.parent,.epoch=epoch,
            .reason=c.reason,.stage=c.stage,.reference_us=reference,.output_frame=frame};
        if(c.reason==DJLINK_OP_SYNC && c.stage==DJLINK_OP_COMPLETE && c.parent==s->intent_parent) {
            s->view.intent_token=s->intent_token;s->view.intent_sequence=e.sequence;
        }
        if((c.reason==DJLINK_OP_HOTCUE || c.reason==DJLINK_OP_BEAT_JUMP) && c.stage==DJLINK_OP_BEGIN) s->view.barrier=e.sequence;
        unsigned ew=atomic_load_explicit(&s->event_write,memory_order_relaxed);
        unsigned er=atomic_load_explicit(&s->event_read,memory_order_acquire);
        if(ew-er>=8) {s->view.gap=true;atomic_store(&s->lost,true);}
        else {s->events[ew%8]=e;atomic_store_explicit(&s->event_write,ew+1,memory_order_release);}
    }
    if(s->view.gap && stable && atomic_load(&s->command_read)==atomic_load(&s->command_write)) {
        unsigned serial=atomic_load(&s->desired_serial);
        uint32_t parent=atomic_load(&s->desired_parent),scratch=atomic_load(&s->desired_scratch);
        if(!(serial&1) && serial==atomic_load(&s->desired_serial)) {
            s->active_parent=parent;s->scratch_parent=scratch;
        }
    }
    s->view.scratch=s->scratch_parent!=0;s->view.active=s->active_parent || s->scratch_parent;
}
static bool same_context(djlink_operation_context_t a,djlink_operation_context_t b)
{return a.source==b.source && a.epoch==b.epoch && a.gate==b.gate;}
static bool evidence(const djlink_operation_evidence_t *e,const djlink_operation_observation_t *o)
{
    return e->valid && same_context(e->context,o->observed) &&
        e->reference_us==o->reference_us && e->output_frame==o->output_frame;
}
unsigned djlink_operation_stream_observe(djlink_operation_stream_t *s,djlink_operation_context_state_t *state,
    const djlink_operation_observation_t *o)
{
    if(!s || !state || !o || !o->reference_us || o->reference_us>INT64_MAX) return 0;
    bool known=o->owned && o->observed.source && o->observed.source<UINT32_MAX &&
        o->observed.epoch && o->observed.epoch<UINT32_MAX &&
        o->observed.source==o->current_source && o->observed.gate==o->current_gate;
    bool changed=known && state->last.source && state->last.source!=o->observed.source;
    if(!known || changed) {
        if(state->last.source) {atomic_store(&s->lost,true);s->view.gap=true;}
    }
    if(known) state->last=o->observed;
    bool complete=known && (evidence(&o->rate,o) || evidence(&o->phase,o));
    /* No real epoch has ever existed: preserve commands until first bind.
     * Loader already invalidates the phase mailbox on BEGIN admission. */
    if(state->last.source) {
        /* Consumer owns published slots until command_read releases them.
         * Rewrite only those slots; never inspect producer's unpublished tail. */
        unsigned r=atomic_load_explicit(&s->command_read,memory_order_relaxed);
        unsigned w=atomic_load_explicit(&s->command_write,memory_order_acquire);
        for(unsigned n=0;n<8 && n<w-r;n++) {
            djlink_operation_command_t *c=&s->commands[(r+n)%8];
            if(c->stage!=DJLINK_OP_COMPLETE) continue;
            bool abort=changed;
            for(unsigned next=n+1;!abort && next<8 && next<w-r;next++)
                if(s->commands[(r+next)%8].stage==DJLINK_OP_BEGIN) abort=true;
            if(abort) c->stage=DJLINK_OP_ABORT;
        }
        djlink_operation_stream_tick(s,state->last.epoch,o->reference_us,o->output_frame,complete);
    }
    else if(atomic_load(&s->lost)) s->view.gap=true;
    return (known?DJLINK_OPERATION_KNOWN:0)|(complete?DJLINK_OPERATION_COMPLETE_READY:0);
}
bool djlink_operation_stream_pop(djlink_operation_stream_t *s,djlink_operation_event_t *e)
{
    if(!s || !e) return false;
    unsigned r=atomic_load_explicit(&s->event_read,memory_order_relaxed);
    unsigned w=atomic_load_explicit(&s->event_write,memory_order_acquire);
    if(r==w) return false;
    *e=s->events[r%8];atomic_store_explicit(&s->event_read,r+1,memory_order_release);return true;
}
bool djlink_operation_stream_reset(djlink_operation_stream_t *s,uint32_t current,bool quiet)
{
    if(!s || !quiet || current!=s->view.current || current>=UINT32_MAX-1 ||
       atomic_load(&s->desired_serial)>=UINT32_MAX-2 || s->view.active ||
       atomic_load_explicit(&s->command_read,memory_order_acquire)!=atomic_load_explicit(&s->command_write,memory_order_acquire)) return false;
    /* The link consumer must drain events before requesting reset. */
    if(atomic_load_explicit(&s->event_read,memory_order_acquire)!=atomic_load_explicit(&s->event_write,memory_order_acquire)) return false;
    atomic_store_explicit(&s->lost,false,memory_order_release);s->view.gap=false;s->reset_serial++;return true;
}
