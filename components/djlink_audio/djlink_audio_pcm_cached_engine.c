#include "djlink_audio_pcm_cached_engine.h"
#include "djlink_audio_pcm_prefetch.h"
#include <string.h>
#include "djlink_rate.h"

_Static_assert(sizeof(djlink_audio_pcm_cached_engine_t)<=768,"PCM cached engine budget (view included)");
_Static_assert(sizeof(djlink_audio_pcm_cache_t)+sizeof(djlink_audio_pcm_supply_t)+
    sizeof(djlink_audio_pcm_cached_engine_t)+384+256+512<=8192,"PCM management budget with adapter/hints/scheduler");
enum { S_POSITION,S_FRACTION,S_INPUT,S_EPOCH,S_OP,S_OP_STATE,S_TARGET,S_REASON,S_LOOPS,S_ERROR,S_FLAGS,S_TRANSPORT,S_COUNT };
enum { F_PAUSED=1,F_SCRATCH=2,F_MOVING=4,F_QUIESCING=8,F_QUIESCED=16,F_RETIRED=32 };
static uint32_t position(const djlink_audio_pcm_cached_engine_t *e)
{
    if(e->scratching) return e->view.position;
    uint64_t frame=(uint64_t)e->origin+e->picola->source_micro/1000000;
    return frame<e->view.cache->duration?(uint32_t)frame:e->view.cache->duration-1;
}
static void publish(djlink_audio_pcm_cached_engine_t *e)
{
    uint32_t values[S_COUNT]={position(e),e->scratching?e->view.fraction:(uint32_t)((e->picola->source_micro%1000000)*65536/1000000),
        e->view.position,e->epoch,e->op_id,e->op_state,e->target,e->reason,e->loops,e->error,
        (e->paused?F_PAUSED:0)|(e->scratching?F_SCRATCH:0)|(e->moving?F_MOVING:0)|
        (e->quiescing?F_QUIESCING:0)|(e->quiesced?F_QUIESCED:0)|(e->retired?F_RETIRED:0),e->transport_epoch};
    atomic_fetch_add(&e->status_sequence,1);
    for(unsigned i=0;i<S_COUNT;i++) atomic_store(&e->snapshot[i],values[i]);
    atomic_fetch_add(&e->status_sequence,1);
}
bool djlink_audio_pcm_cached_engine_init(djlink_audio_pcm_cached_engine_t *e,djlink_audio_pcm_cache_t *c,
    djlink_audio_pcm_supply_t *s,djlink_audio_picola_stream_t *p,bool paused,bool loop)
{
    if(!e || !c || !s || !p || !p->initialized || p->channels!=2 ||
        s->epoch!=c->epoch || s->duration!=c->duration || atomic_load(&s->quiesced)) return false;
    *e=(djlink_audio_pcm_cached_engine_t){.supply=s,.picola=p,.epoch=c->epoch,.paused=paused,
        .loop=loop,.rate_ppm=p->requested_rate_ppm,.transport_epoch=1};
    if(!djlink_audio_pcm_cached_view_init(&e->view,c)) return false;
    djlink_audio_picola_stream_reset(p);
    atomic_init(&e->command_state,0);atomic_init(&e->status_sequence,0);atomic_init(&e->speed,0);
    for(unsigned i=0;i<S_COUNT;i++) atomic_init(&e->snapshot[i],0);
    publish(e);return true;
}
bool djlink_audio_pcm_cached_engine_submit(djlink_audio_pcm_cached_engine_t *e,djlink_audio_pcm_cached_command_t command)
{
    if(!e || !command.id || command.id==UINT32_MAX || command.id<=e->last_submitted || command.type>DJLINK_CACHED_QUIESCE) return false;
    if(atomic_load(&e->snapshot[S_FLAGS])&F_RETIRED) return false;
    unsigned idle=0;
    if(!atomic_compare_exchange_strong(&e->command_state,&idle,4)) return false;
    e->command=command;e->last_submitted=command.id;atomic_store(&e->command_state,1);return true;
}
bool djlink_audio_pcm_cached_engine_reply(djlink_audio_pcm_cached_engine_t *e,djlink_audio_pcm_cached_reply_t *reply)
{
    if(!e || !reply || atomic_load(&e->command_state)!=3) return false;
    *reply=e->reply;atomic_store(&e->command_state,0);return true;
}
bool djlink_audio_pcm_cached_engine_cancel(djlink_audio_pcm_cached_engine_t *e,uint32_t id)
{
    if(!e || atomic_load(&e->command_state)!=1 || e->command.id!=id) return false;
    unsigned armed=1;return atomic_compare_exchange_strong(&e->command_state,&armed,0);
}
bool djlink_audio_pcm_cached_engine_speed(djlink_audio_pcm_cached_engine_t *e,int speed)
{if(!e || speed<-6000 || speed>6000) return false;atomic_store(&e->speed,speed);return true;}
bool djlink_audio_pcm_cached_engine_status(const djlink_audio_pcm_cached_engine_t *e,djlink_audio_pcm_cached_status_t *out)
{
    if(!e || !out) return false;
    unsigned version=atomic_load(&e->status_sequence);if(version&1U) return false;
    uint32_t s[S_COUNT];for(unsigned i=0;i<S_COUNT;i++) s[i]=atomic_load(&e->snapshot[i]);
    if(version!=atomic_load(&e->status_sequence)) return false;
    *out=(djlink_audio_pcm_cached_status_t){s[S_POSITION],s[S_FRACTION],s[S_INPUT],s[S_EPOCH],s[S_OP],s[S_OP_STATE],
        s[S_TARGET],s[S_REASON],s[S_LOOPS],s[S_ERROR],(s[S_FLAGS]&F_PAUSED)!=0,(s[S_FLAGS]&F_SCRATCH)!=0,
        (s[S_FLAGS]&F_MOVING)!=0,(s[S_FLAGS]&F_QUIESCING)!=0,(s[S_FLAGS]&F_QUIESCED)!=0,(s[S_FLAGS]&F_RETIRED)!=0,s[S_TRANSPORT]};
    return true;
}
static void transport_change(djlink_audio_pcm_cached_engine_t *e)
{if(e->transport_epoch) e->transport_epoch=e->transport_epoch<UINT32_MAX-1?e->transport_epoch+1:0;}
void djlink_audio_pcm_cached_engine_observe_pause(djlink_audio_pcm_cached_engine_t *e,bool paused)
{
    if(e && e->paused!=paused) {
        transport_change(e);e->paused=paused;
        if (paused && !e->view.active && !djlink_audio_pcm_cached_view_release(&e->view))
            e->fault=true;
    }
}
static void reset(djlink_audio_pcm_cached_engine_t *e,uint32_t frame)
{
    transport_change(e);
    djlink_audio_picola_stream_reset(e->picola);
    (void)djlink_audio_picola_stream_set_rate_ppm(e->picola,e->rate_ppm);
    e->origin=frame;e->view.position=frame;e->view.fraction=0;
}
static bool commit_target(djlink_audio_pcm_cached_engine_t *e)
{
    if(!djlink_audio_pcm_cached_view_seek(&e->view,e->target,0,false)) return false;
    reset(e,e->target);e->pending=false;e->loop_wait=false;e->op_state=DJLINK_CACHED_OP_COMMITTED;return true;
}
static unsigned apply(djlink_audio_pcm_cached_engine_t *e,djlink_audio_pcm_cached_command_t c)
{
    if(c.epoch!=e->epoch) return DJLINK_CACHED_STALE;
    if(e->quiescing || e->retired || (e->fault && c.type!=DJLINK_CACHED_QUIESCE)) return DJLINK_CACHED_BUSY;
    switch(c.type) {
    case DJLINK_CACHED_BEGIN: {
        if(e->scratching || e->pending) return DJLINK_CACHED_BUSY;
        uint32_t frame=position(e);uint16_t fraction=(uint16_t)((e->picola->source_micro%1000000)*65536/1000000);
        if(frame>=e->view.cache->duration-1) {frame=e->view.cache->duration-2;fraction=65535;}
        if(!djlink_audio_pcm_cached_view_seek(&e->view,frame,fraction,true)) return DJLINK_CACHED_MISS;
        e->scratching=true;e->was_paused=e->paused;e->velocity=0;e->blocked_direction=0;
        transport_change(e);
        memset(e->envelope,0,sizeof(e->envelope));atomic_store(&e->speed,0);return DJLINK_CACHED_OK;
    }
    case DJLINK_CACHED_END:
        if(!e->scratching) return DJLINK_CACHED_BUSY;
        reset(e,e->view.position);e->scratching=false;e->paused=e->was_paused;
        e->velocity=0;e->blocked_direction=0;return DJLINK_CACHED_OK;
    case DJLINK_CACHED_PAUSE:
        if(c.argument>1) return DJLINK_CACHED_ARGUMENT;
        if(e->scratching) return DJLINK_CACHED_BUSY;
        djlink_audio_pcm_cached_engine_observe_pause(e,c.argument!=0);return DJLINK_CACHED_OK;
    case DJLINK_CACHED_JUMP: case DJLINK_CACHED_GO: {
        if(e->scratching) return DJLINK_CACHED_BUSY;
        if(c.argument>=e->view.cache->duration) return DJLINK_CACHED_ARGUMENT;
        uint32_t interest=atomic_load(&e->supply->interest_revision);
        bool same=e->pending && e->target==c.argument;
        bool keep=same || (e->prefetch && djlink_audio_pcm_prefetch_retarget(e->prefetch,e,c.argument));
        if(!keep && (interest>=UINT32_MAX-1 || djlink_audio_pcm_supply_set_interest(e->supply,interest+1)!=DJLINK_PCM_CACHE_OK)) return DJLINK_CACHED_FAULT;
        if(same) {e->op_id=c.id;if(c.type==DJLINK_CACHED_GO) djlink_audio_pcm_cached_engine_observe_pause(e,false);return DJLINK_CACHED_PENDING;}
        e->op_id=c.id;e->op_state=DJLINK_CACHED_OP_PENDING;e->target=c.argument;e->pending=true;e->error=0;
        if(c.type==DJLINK_CACHED_GO) djlink_audio_pcm_cached_engine_observe_pause(e,false);
        return commit_target(e)?DJLINK_CACHED_OK:DJLINK_CACHED_PENDING;
    }
    case DJLINK_CACHED_RATE:
        if(c.argument<500000 || c.argument>2000000) return DJLINK_CACHED_ARGUMENT;
        if(!e->picola->eof && !djlink_audio_picola_stream_set_rate_ppm(e->picola,c.argument)) return DJLINK_CACHED_ARGUMENT;
        e->rate_ppm=c.argument;return DJLINK_CACHED_OK;
    case DJLINK_CACHED_LOOP:
        if(c.argument>1) return DJLINK_CACHED_ARGUMENT;
        e->loop=c.argument!=0;if(!e->loop) e->loop_wait=false;return DJLINK_CACHED_OK;
    case DJLINK_CACHED_QUIESCE:
        transport_change(e);
        e->pending=false;e->op_id=c.id;e->op_state=DJLINK_CACHED_OP_PENDING;e->quiescing=true;
        e->paused=true;e->scratching=false;return DJLINK_CACHED_PENDING;
    default:return DJLINK_CACHED_ARGUMENT;
    }
}
static bool seek_q16(djlink_audio_pcm_cached_engine_t *e,int64_t q16)
{
    int64_t maximum=((int64_t)e->view.cache->duration-1)*65536-1;
    if(q16<0 || q16>maximum) return false;
    return djlink_audio_pcm_cached_view_seek(&e->view,(uint32_t)(q16/65536),(uint16_t)(q16%65536),true);
}
static void scratch(djlink_audio_pcm_cached_engine_t *e,int16_t *output,uint32_t frames)
{
    int speed=atomic_load(&e->speed),direction=(speed>0)-(speed<0);
    int64_t before=(int64_t)e->view.position*65536+e->view.fraction;
    bool retry=true;
    for(uint32_t i=0;i<frames;i++) {
        bool sounding=direction!=0;int16_t pair[2]={0,0};
        if(!direction || (e->blocked_direction && e->blocked_direction!=direction)) {e->velocity=0;e->blocked_direction=0;}
        if(sounding && e->blocked_direction) {
            if(retry && seek_q16(e,e->pending_q16)) e->blocked_direction=0;
            else {sounding=false;retry=false;}
        }
        if(sounding && !djlink_audio_pcm_cached_view_sample(&e->view,pair)) {
            sounding=false;retry=false;e->blocked_direction=direction;
            e->pending_q16=(int64_t)e->view.position*65536+e->view.fraction;
        }
        for(unsigned c=0;c<2;c++) output[i*2+c]=djlink_audio_scratch_envelope(&e->envelope[c],sounding,pair[c]);
        if(!sounding) continue;
        e->velocity+=((float)speed-e->velocity)*0.18f;
        int64_t current=(int64_t)e->view.position*65536+e->view.fraction;
        int64_t goal=current+(int64_t)(e->velocity*(65536.0f/1000.0f));
        int64_t limit=((int64_t)e->view.cache->duration-1)*65536-1;
        if(goal<0) goal=0;
        if(goal>limit) goal=limit;
        if(!seek_q16(e,goal)) {e->pending_q16=goal;e->blocked_direction=direction;e->velocity=0;retry=false;}
    }
    int64_t after=(int64_t)e->view.position*65536+e->view.fraction;
    e->moving=before!=after && !e->blocked_direction;
    e->reason=e->view.budget_exhausted?DJLINK_CACHED_WAIT_BUDGET:
        (e->blocked_direction || e->view.starved)?DJLINK_CACHED_WAIT_PCM:DJLINK_CACHED_WAIT_NONE;
}
static bool normal(djlink_audio_pcm_cached_engine_t *e,int16_t *output,uint32_t frames,uint32_t *produced)
{
    bool done=false;
    for(uint32_t wrap=0;wrap<=frames;wrap++) {
        if(e->loop_wait) {
            if(!djlink_audio_pcm_cached_view_seek(&e->view,0,0,false)) break;
            reset(e,0);e->loop_wait=false;++e->loops;
        }
        uint32_t count;
        if(!djlink_audio_pcm_cached_view_process(&e->view,e->picola,output+(size_t)*produced*2,frames-*produced,&count,&done)) return false;
        *produced+=count;
        if(done && e->loop) e->loop_wait=true;
        if(*produced==frames || !e->loop_wait) break;
    }
    e->moving=*produced==frames;
    e->reason=e->view.budget_exhausted?DJLINK_CACHED_WAIT_BUDGET:
        (*produced<frames && (!done || e->loop_wait))?DJLINK_CACHED_WAIT_PCM:
        done && !e->loop?DJLINK_CACHED_WAIT_EOF:DJLINK_CACHED_WAIT_NONE;
    if(*produced && e->was_starved) e->ramp=64;
    for(uint32_t i=0;i<*produced && e->ramp;i++,e->ramp--) {
        uint32_t gain=64-e->ramp;
        for(unsigned c=0;c<2;c++) output[i*2+c]=(int16_t)((int32_t)output[i*2+c]*gain/63);
    }
    e->was_starved=*produced<frames && e->reason!=DJLINK_CACHED_WAIT_EOF;return true;
}
static bool render(djlink_audio_pcm_cached_engine_t *e,int16_t *output,uint32_t frames,uint32_t *produced,uint64_t now,bool timed)
{
    if(!e || (e->prefetch && !timed) || !output || !produced || !frames || frames>DJLINK_PCM_CACHED_BLOCK || e->retired ||
        e->view.cache->epoch!=e->epoch || !djlink_audio_pcm_cached_view_begin(&e->view)) return false;
    e->view.process_limit=(uint16_t)(2*frames+32);
    *produced=0;e->moving=false;e->reason=DJLINK_CACHED_WAIT_NONE;
    memset(output,0,(size_t)frames*2*sizeof(int16_t));
    bool replied=false;unsigned armed=1;
    if(atomic_compare_exchange_strong(&e->command_state,&armed,2)) {
        e->reply=(djlink_audio_pcm_cached_reply_t){e->command.id,e->command.epoch,apply(e,e->command)};replied=true;
    }
    if(djlink_audio_pcm_cache_collect_results(e->view.cache,e->supply,4,&e->completed_count,e->completed)!=DJLINK_PCM_CACHE_OK) e->fault=true;
    uint32_t completion_interest=atomic_load(&e->supply->interest_revision);
    uint32_t target_failure=0;
    if(!e->fault && e->pending) for(uint32_t i=0;i<e->completed_count;i++) {
        const djlink_audio_pcm_completion_t *r=&e->completed[i];
        if(r->result!=DJLINK_PCM_SUPPLY_OK && r->result!=DJLINK_PCM_SUPPLY_CANCELLED &&
            r->interest_revision==completion_interest &&
            e->view.cache->pages[r->page_id].chunk==e->target/DJLINK_PCM_CACHE_FRAMES) target_failure=r->result;
    }
    if(!e->fault && e->prefetch && !djlink_audio_pcm_prefetch_step(e->prefetch,e,now)) e->fault=true;
    if(target_failure && (!e->prefetch || !djlink_audio_pcm_prefetch_retry_pending(e->prefetch,e->target/DJLINK_PCM_CACHE_FRAMES))) {
        e->pending=false;e->paused=true;e->op_state=DJLINK_CACHED_OP_FAILED;e->error=target_failure;
    }
    if(!e->fault && e->pending) (void)commit_target(e);
    bool ok=true;
    if(e->fault) e->reason=DJLINK_CACHED_WAIT_FAULT;
    else if(e->quiescing) e->reason=DJLINK_CACHED_WAIT_QUIESCE;
    else if(e->pending) e->reason=DJLINK_CACHED_WAIT_TARGET;
    else if(e->scratching) {scratch(e,output,frames);*produced=frames;}
    else if(!e->paused) ok=normal(e,output,frames,produced);
    bool retain = ok && !e->fault && !e->paused && !e->pending && !e->scratching &&
        !e->quiescing && e->moving && e->rate_ppm == DJLINK_RATE_UNITY_PPM;
    bool ended = retain ? djlink_audio_pcm_cached_view_keep(&e->view) :
                          djlink_audio_pcm_cached_view_end(&e->view);
    if (!ended) ok = false;
    if(!ok) {e->fault=true;e->moving=false;e->reason=DJLINK_CACHED_WAIT_FAULT;}
    if(e->quiescing && !e->quiesced) {
        uint32_t cancelled=0;
        for(uint32_t i=0;i<e->view.cache->page_count && cancelled<4;i++) if(djlink_audio_pcm_cache_state(&e->view.cache->pages[i])==DJLINK_PCM_PAGE_RESERVED) {
            const djlink_audio_pcm_page_t *p=&e->view.cache->pages[i];
            djlink_audio_pcm_token_t t={p->epoch,p->lease,p->request_id,i};
            if(djlink_audio_pcm_cache_abort_reserved(e->view.cache,t)==DJLINK_PCM_CACHE_OK) ++cancelled;
        }
        if(djlink_audio_pcm_supply_quiesce(e->view.cache,e->supply)==DJLINK_PCM_CACHE_OK) {
            e->quiesced=true;e->op_state=DJLINK_CACHED_OP_COMMITTED;
        }
    }
    publish(e);if(replied) atomic_store(&e->command_state,3);return ok && !e->fault;
}
bool djlink_audio_pcm_cached_engine_render(djlink_audio_pcm_cached_engine_t *e,int16_t *output,uint32_t frames,uint32_t *produced)
{return render(e,output,frames,produced,0,false);}
bool djlink_audio_pcm_cached_engine_render_at(djlink_audio_pcm_cached_engine_t *e,int16_t *output,uint32_t frames,uint32_t *produced,uint64_t now)
{return render(e,output,frames,produced,now,true);}
bool djlink_audio_pcm_cached_engine_attach_prefetch(djlink_audio_pcm_cached_engine_t *e,struct djlink_audio_pcm_prefetch *p)
{
    if(!e || e->view.active || e->retired || e->quiescing || e->supply->outstanding || atomic_load(&e->command_state) ||
        (p && (p->tick || p->epoch!=e->epoch || p->duration!=e->view.cache->duration))) return false;
    for(uint32_t i=0;i<e->view.cache->page_count;i++) {
        const djlink_audio_pcm_page_t *page=&e->view.cache->pages[i];
        if(djlink_audio_pcm_cache_pin_count(page) || djlink_audio_pcm_cache_state(page)==DJLINK_PCM_PAGE_RESERVED) return false;
    }
    e->prefetch=p;return true;
}
bool djlink_audio_pcm_cached_engine_retire(djlink_audio_pcm_cached_engine_t *e,uint32_t epoch)
{
    if(!e || !e->quiesced || e->view.active || atomic_load(&e->command_state)!=0 ||
        djlink_audio_pcm_cache_retire(e->view.cache,e->supply,epoch)!=DJLINK_PCM_CACHE_OK) return false;
    e->pending=e->scratching=e->moving=e->loop_wait=false;e->paused=e->retired=true;
    e->view.epoch=e->epoch=epoch;reset(e,0);publish(e);return true;
}
bool djlink_audio_pcm_cached_engine_jump(djlink_audio_pcm_cached_engine_t *e,uint32_t first,uint32_t id)
{
    if(!e || !id || id==UINT32_MAX || e->view.active || e->retired || e->quiescing || e->fault || atomic_load(&e->command_state) ||
        !djlink_audio_pcm_cached_view_begin(&e->view)) return false;
    unsigned result=apply(e,(djlink_audio_pcm_cached_command_t){DJLINK_CACHED_JUMP,id,e->epoch,first});
    bool ended=djlink_audio_pcm_cached_view_end(&e->view);publish(e);
    return ended && (result==DJLINK_CACHED_OK || result==DJLINK_CACHED_PENDING);
}
bool djlink_audio_pcm_cached_engine_go(djlink_audio_pcm_cached_engine_t *e,uint32_t first)
{
    if(!e || e->view.active || e->retired || e->quiescing || e->fault || atomic_load(&e->command_state) ||
        !djlink_audio_pcm_cached_view_begin(&e->view)) return false;
    unsigned result=apply(e,(djlink_audio_pcm_cached_command_t){DJLINK_CACHED_GO,e->last_submitted,e->epoch,first});
    bool ended=djlink_audio_pcm_cached_view_end(&e->view);publish(e);
    return ended && (result==DJLINK_CACHED_OK || result==DJLINK_CACHED_PENDING);
}

_Static_assert(sizeof(djlink_audio_pcm_phase_t)<=12*1024,"Single-PICOLA phase staging budget");
_Static_assert((unsigned)DJLINK_PCM_PHASE_INPUT_FRAMES<(unsigned)DJLINK_PCM_CACHE_FRAMES,"Phase staging spans at most two cache pages");
static bool phase_idle(const djlink_audio_pcm_cached_engine_t *e)
{
    return e && e->transport_epoch && e->picola && e->view.cache && e->supply && !e->view.active && !e->retired &&
        !e->quiescing && !e->quiesced && !e->fault && !e->paused && !e->scratching &&
        !e->pending && !e->loop_wait && !atomic_load(&e->command_state) && e->epoch==e->view.cache->epoch;
}
bool djlink_audio_pcm_phase_init(djlink_audio_pcm_phase_t *t,djlink_audio_picola_stream_t *p)
{
    if(!t || !p) return false;
    memset(t,0,sizeof(*t));t->picola=p;return true;
}
void djlink_audio_pcm_phase_abort(djlink_audio_pcm_phase_t *t)
{if(t) t->ready=false;}
static bool phase_dsp(const djlink_audio_pcm_cached_engine_t *e)
{
    const djlink_audio_picola_stream_t *p=e->picola;
    return p->initialized && p->channels==2 && p->guide && p->min_lag>=96 &&
        p->min_lag<=p->max_lag && p->max_lag<=960;
}
static uint32_t phase_frames(const djlink_audio_picola_stream_t *p,uint32_t rate)
{return rate==1000000?DJLINK_PCM_CACHED_BLOCK:2*p->max_lag+2*DJLINK_PCM_CACHED_BLOCK;}
bool djlink_audio_pcm_phase_prepare(djlink_audio_pcm_phase_t *t,djlink_audio_pcm_cached_engine_t *e,
    uint32_t ticket,uint32_t target,uint32_t rate)
{
    if(!t) return false;
    t->ready=false;
    if(!phase_idle(e) || !phase_dsp(e) || !ticket || ticket==UINT32_MAX || t->picola!=e->picola ||
       rate<500000 || rate>2000000 || !djlink_audio_pcm_cached_view_init(&t->view,e->view.cache)) return false;
    uint32_t needed=phase_frames(e->picola,rate);
    if(needed>DJLINK_PCM_PHASE_INPUT_FRAMES || (uint64_t)target+needed>e->view.cache->duration) return false;
    t->engine=e;t->epoch=e->epoch;t->origin=e->origin;t->loops=e->loops;
    t->op_id=e->op_id;t->rate=e->rate_ppm;t->last_submitted=e->last_submitted;
    t->sequence=atomic_load(&e->status_sequence);t->ticket=ticket;t->target=target;t->new_rate=rate;
    t->transport_epoch=e->transport_epoch;t->input_frames=needed;
    if(t->sequence&1u) return false;
    uint32_t copied=0;
    /* <=2432 frames, so at most two8192-frame pages. These staging borrows are released
     * immediately; the engine may retain its normal playback span. */
    for(unsigned page=0;page<2 && copied<needed;page++) {
        djlink_audio_pcm_span_t span;
        if(djlink_audio_pcm_cache_pin(t->view.cache,target+copied,1,needed-copied,&span)!=DJLINK_PCM_CACHE_OK) return false;
        uint32_t count=span.frames;
        if(!count || count>needed-copied) {
            (void)djlink_audio_pcm_cache_unpin(t->view.cache,span.token);return false;
        }
        memcpy(t->pcm+(size_t)copied*2,span.pcm,(size_t)count*2*sizeof(int16_t));
        if(djlink_audio_pcm_cache_unpin(t->view.cache,span.token)!=DJLINK_PCM_CACHE_OK) return false;
        copied+=count;
    }
    t->ready=copied==needed;return t->ready;
}
bool djlink_audio_pcm_phase_commit(djlink_audio_pcm_phase_t *t,djlink_audio_pcm_cached_engine_t *e,
    uint32_t ticket,int16_t output[DJLINK_PCM_CACHED_BLOCK*2],uint32_t produced)
{
    if(!t) return false;
    bool ready=t->ready;t->ready=false;
    if(!ready || !phase_idle(e) || !phase_dsp(e) || !output || output==t->output || output==t->pcm ||
       e!=t->engine || ticket!=t->ticket || produced!=DJLINK_PCM_CACHED_BLOCK || !e->moving || e->was_starved ||
       e->view.cache!=t->view.cache || e->picola!=t->picola || e->epoch!=t->epoch || e->origin!=t->origin ||
       e->loops!=t->loops || e->op_id!=t->op_id || e->rate_ppm!=t->rate || e->last_submitted!=t->last_submitted ||
       e->transport_epoch!=t->transport_epoch || e->transport_epoch>=UINT32_MAX-1 ||
       t->new_rate<500000 || t->new_rate>2000000 || t->input_frames!=phase_frames(e->picola,t->new_rate) ||
       t->input_frames>DJLINK_PCM_PHASE_INPUT_FRAMES || (uint64_t)t->target+t->input_frames>e->view.cache->duration ||
       atomic_load(&e->status_sequence)!=(uint32_t)(t->sequence+2u)) return false;
    uint32_t interest=atomic_load(&e->supply->interest_revision);
    if(interest>=UINT32_MAX-1 || djlink_audio_pcm_supply_set_interest(e->supply,interest+1)!=DJLINK_PCM_CACHE_OK) return false;
    if (!djlink_audio_pcm_cached_view_release(&e->view)) return false;
    /* All normal rejection is above this irreversible boundary. */
    memcpy(t->output,output,sizeof(t->output));
    djlink_audio_picola_stream_reset(e->picola);
    djlink_audio_picola_stream_result_t result={0};
    bool ok=djlink_audio_picola_stream_set_rate_ppm(e->picola,t->new_rate) &&
        djlink_audio_picola_stream_process(e->picola,t->pcm,t->input_frames,output,DJLINK_PCM_CACHED_BLOCK,&result);
    if(!ok || result.produced!=DJLINK_PCM_CACHED_BLOCK || result.consumed>t->input_frames ||
       !e->picola->initialized || e->picola->channels!=2 || e->picola->eof ||
       e->picola->source_micro!=(uint64_t)DJLINK_PCM_CACHED_BLOCK*t->new_rate) {
        memcpy(output,t->output,sizeof(t->output));
        e->fault=true;e->moving=false;e->error=DJLINK_CACHED_FAULT;e->reason=DJLINK_CACHED_WAIT_FAULT;
        transport_change(e);publish(e);return false;
    }
    t->view.position=t->target+(uint32_t)result.consumed;
    e->view=t->view;e->origin=t->target;e->rate_ppm=t->new_rate;e->target=t->target;
    transport_change(e);
    e->moving=false;e->was_starved=false;e->ramp=0;e->reason=DJLINK_CACHED_WAIT_NONE;
    for(uint32_t i=0;i<DJLINK_PCM_CACHED_BLOCK;i++) for(unsigned c=0;c<2;c++) {
        int32_t mixed=((int32_t)t->output[i*2+c]*(255-(int32_t)i)+(int32_t)output[i*2+c]*(int32_t)i)/255;
        output[i*2+c]=(int16_t)mixed;
    }
    publish(e);return true;
}
