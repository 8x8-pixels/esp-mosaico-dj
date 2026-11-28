#include "djlink_audio_phase_block.h"
#include "djlink_rate.h"
#include <math.h>
#include <string.h>

static bool stable(const djlink_audio_pcm_cached_engine_t *e)
{
    return e && e->picola && e->picola->initialized && e->view.cache && !e->view.active &&
        !e->fault && !e->retired && !e->quiescing && !e->pending && !e->scratching && !e->loop_wait &&
        e->epoch==e->view.cache->epoch && e->transport_epoch && !atomic_load(&e->command_state);
}
static uint64_t head(const djlink_audio_pcm_cached_engine_t *e)
{return (uint64_t)e->origin*1000000+e->picola->source_micro;}
bool djlink_audio_phase_block_capture(djlink_audio_phase_block_t *b,const djlink_audio_pcm_cached_engine_t *e,
    uint64_t time,uint64_t output_frame)
{
    if(!b) return false;
    *b=(djlink_audio_phase_block_t){0};
    if(!stable(e) || !time || time>INT64_MAX || head(e)>=(uint64_t)e->view.cache->duration*1000000) return false;
    if(!e->paused && (e->picola->eof || e->rate_ppm!=e->picola->rate_ppm ||
        e->picola->requested_rate_ppm!=e->picola->rate_ppm)) return false;
    *b=(djlink_audio_phase_block_t){.reference_us=time,.output_frame=output_frame,.source_micro=head(e),
        .picola=e->picola,.source_epoch=e->epoch,.transport_epoch=e->transport_epoch,
        .origin=e->origin,.loops=e->loops,.rate_ppm=e->picola->rate_ppm,.valid=true,.paused=e->paused};
    return true;
}
bool djlink_audio_phase_block_finish(djlink_audio_phase_block_t *b,const djlink_audio_pcm_cached_engine_t *e)
{
    if(!b) return false;
    bool valid=b->valid;b->valid=false;
    if(!valid || !stable(e) || b->picola!=e->picola || b->source_epoch!=e->epoch ||
       b->transport_epoch!=e->transport_epoch || b->origin!=e->origin || b->loops!=e->loops || b->paused!=e->paused) return false;
    if(b->paused) b->valid=!e->moving && head(e)==b->source_micro;
    else b->valid=e->moving && !e->picola->eof && e->rate_ppm==b->rate_ppm &&
        e->picola->rate_ppm==b->rate_ppm && e->picola->requested_rate_ppm==b->rate_ppm &&
        head(e)==b->source_micro+(uint64_t)DJLINK_PCM_CACHED_BLOCK*b->rate_ppm;
    return b->valid;
}
bool djlink_audio_phase_block_target(const djlink_audio_phase_block_t *b,const djlink_audio_phase_grid_t *grid,
    const djlink_audio_phase_request_t *goal,uint32_t *target)
{
    if(!b || !b->valid || b->paused || !grid || !goal || grid->generation!=b->source_epoch ||
       grid->transport_epoch!=b->transport_epoch || goal->generation!=b->source_epoch ||
       goal->transport_epoch!=b->transport_epoch) return false;
    djlink_audio_phase_request_t r=*goal;
    r.head=(double)b->source_micro/1000000.0;r.apply_us=b->reference_us;
    return djlink_audio_phase_target(grid,&r,target);
}

bool djlink_audio_rate_block_capture(djlink_audio_rate_block_t *b,const djlink_audio_pcm_cached_engine_t *e,
    uint64_t time,uint64_t output_frame,unsigned sample_rate)
{
    if(!b) return false;
    *b=(djlink_audio_rate_block_t){0};
    if(!stable(e) || e->paused || !time || time>INT64_MAX || !sample_rate || e->picola->eof ||
       e->picola->rate_journal.exhausted) return false;
    b->picola=e->picola;b->reference_us=time;b->output_frame=output_frame;
    b->stream_frame=e->picola->rate_journal.output_frames;b->source_micro=head(e);
    b->source_epoch=e->epoch;b->transport_epoch=e->transport_epoch;b->origin=e->origin;b->loops=e->loops;
    b->sample_rate=sample_rate;b->generation=e->picola->rate_journal.generation;
    b->sequence=e->picola->rate_journal.sequence;b->start_rate_ppm=e->picola->rate_journal.source_rate_ppm;
    b->valid=true;return true;
}
bool djlink_audio_rate_block_finish(djlink_audio_rate_block_t *b,const djlink_audio_pcm_cached_engine_t *e)
{
    if(!b) return false;
    bool captured=b->valid;b->valid=false;
    if(!captured || !stable(e) || e->paused || !e->moving || e->view.starved || e->picola!=b->picola ||
       e->epoch!=b->source_epoch || e->transport_epoch!=b->transport_epoch ||
       e->origin!=b->origin || e->loops!=b->loops || e->picola->eof) return false;
    if(!djlink_audio_picola_stream_rate_snapshot(e->picola,b->generation,b->sequence,&b->trace) || b->trace.gap ||
       b->trace.output_frames<b->stream_frame || b->trace.output_frames-b->stream_frame!=DJLINK_PCM_CACHED_BLOCK)
        return false;
    b->valid=true;return true;
}
bool djlink_audio_rate_block_event_time(const djlink_audio_rate_block_t *b,unsigned index,
    uint64_t *frame,uint64_t *time)
{
    if(!b || !b->valid || !frame || !time || !b->sample_rate || index>=b->trace.count) return false;
    uint64_t at=b->trace.events[index].output_frame;
    if(at<b->stream_frame || at-b->stream_frame>DJLINK_PCM_CACHED_BLOCK) return false;
    uint64_t offset=at-b->stream_frame,us=offset*1000000/b->sample_rate;
    if(b->output_frame>UINT64_MAX-offset || b->reference_us>INT64_MAX-us) return false;
    *frame=b->output_frame+offset;*time=b->reference_us+us;return true;
}

static bool observation_context(const djlink_rate_observation_t *a,const djlink_rate_observation_t *b)
{
    return a->source_epoch==b->source_epoch && a->transport_epoch==b->transport_epoch &&
        a->journal_generation==b->journal_generation && a->sample_rate==b->sample_rate;
}
bool djlink_audio_rate_block_observe(const djlink_audio_rate_block_t *b,
    const djlink_rate_observation_t *previous,djlink_rate_observation_t *out)
{
    if(!out) return false;
    djlink_rate_observation_t v=previous?*previous:(djlink_rate_observation_t){0};
    v.valid=v.phase_valid=false;
    if(!b || !b->valid || b->trace.gap || !b->sample_rate || b->trace.count>DJLINK_AUDIO_RATE_EVENTS ||
       b->trace.generation!=b->generation || b->trace.output_frames<b->stream_frame ||
       b->trace.output_frames-b->stream_frame!=DJLINK_PCM_CACHED_BLOCK ||
       (uint64_t)b->sequence+b->trace.count!=b->trace.sequence) { *out=v;return false; }
    bool same=previous && previous->source_epoch==b->source_epoch && previous->transport_epoch==b->transport_epoch &&
        previous->journal_generation==b->generation && previous->sample_rate==b->sample_rate;
    if(same && previous->sequence>=UINT32_MAX-1) {*out=v;return false;}
    uint64_t pos=b->source_micro,frame=b->stream_frame;
    unsigned rate=b->start_rate_ppm;
    if(rate<DJLINK_ENGINE_RATE_MIN_PPM || rate>DJLINK_ENGINE_RATE_MAX_PPM) {*out=v;return false;}
    v.adoption_known=same && previous->valid && previous->adoption_known && previous->output_frame==b->output_frame &&
        previous->source_micro==b->source_micro && previous->adoption_sequence==b->sequence;
    if(!v.adoption_known) v.adoption_frame=v.adoption_us=0;
    for(unsigned n=0;n<b->trace.count;n++) {
        const djlink_audio_rate_event_t *e=&b->trace.events[n];
        if(e->sequence!=(uint64_t)b->sequence+n+1 || e->output_frame<frame ||
           e->output_frame-b->stream_frame>DJLINK_PCM_CACHED_BLOCK ||
           e->rate_ppm<DJLINK_ENGINE_RATE_MIN_PPM || e->rate_ppm>DJLINK_ENGINE_RATE_MAX_PPM ||
           e->request_sequence>b->trace.request_sequence || e->kind!=DJLINK_AUDIO_RATE_ADOPT ||
           (e->output_frame-frame)>(UINT64_MAX-pos)/rate) {*out=v;return false;}
        pos+=(e->output_frame-frame)*rate;
        uint64_t origin=(uint64_t)b->origin*1000000;
        if(e->source_micro>UINT64_MAX-origin || pos!=origin+e->source_micro ||
           !djlink_audio_rate_block_event_time(b,n,&v.adoption_frame,&v.adoption_us)) {*out=v;return false;}
        v.adoption_known=true;frame=e->output_frame;rate=e->rate_ppm;
    }
    uint64_t remain=b->trace.output_frames-frame,origin=(uint64_t)b->origin*1000000;
    uint64_t us=DJLINK_PCM_CACHED_BLOCK*1000000ULL/b->sample_rate;
    if(remain>(UINT64_MAX-pos)/rate || b->trace.source_micro>UINT64_MAX-origin ||
       pos+remain*rate!=origin+b->trace.source_micro || rate!=b->trace.source_rate_ppm ||
       b->reference_us>INT64_MAX-us || b->output_frame>UINT64_MAX-DJLINK_PCM_CACHED_BLOCK) {*out=v;return false;}
    v.local_us=b->reference_us+us;v.output_frame=b->output_frame+DJLINK_PCM_CACHED_BLOCK;
    v.source_micro=pos+remain*rate;v.rate_ppm=rate;v.sample_rate=b->sample_rate;
    v.source_epoch=b->source_epoch;v.transport_epoch=b->transport_epoch;v.journal_generation=b->generation;
    v.adoption_sequence=b->trace.sequence;v.request_sequence=b->trace.request_sequence;
    v.applied_request_sequence=b->trace.applied_request_sequence;
    v.sequence=same?previous->sequence+1:1;v.valid=true;v.phase_q32=v.bpm_x100=0;
    *out=v;return true;
}
bool djlink_audio_observation_between(const djlink_rate_observation_t *a,const djlink_rate_observation_t *b,
    uint64_t frame,uint64_t *out)
{
    if(!a || !b || !out || !a->valid || !b->valid || !observation_context(a,b) ||
       b->sequence<=a->sequence || b->output_frame<=a->output_frame || b->local_us<=a->local_us ||
       frame<a->output_frame || frame>b->output_frame) return false;
    if(frame==a->output_frame) {*out=a->source_micro;return true;}
    if(frame==b->output_frame) {*out=b->source_micro;return true;}
    if(a->rate_ppm<DJLINK_ENGINE_RATE_MIN_PPM || a->rate_ppm>DJLINK_ENGINE_RATE_MAX_PPM ||
       b->rate_ppm<DJLINK_ENGINE_RATE_MIN_PPM || b->rate_ppm>DJLINK_ENGINE_RATE_MAX_PPM ||
       b->adoption_sequence<a->adoption_sequence) return false;
    uint64_t split=b->output_frame;
    if(b->adoption_sequence==a->adoption_sequence) {if(b->rate_ppm!=a->rate_ppm) return false;}
    else if((uint64_t)a->adoption_sequence+1==b->adoption_sequence && b->adoption_known &&
        b->adoption_frame>=a->output_frame && b->adoption_frame<=b->output_frame) split=b->adoption_frame;
    else return false;
    uint64_t left=split-a->output_frame,right=b->output_frame-split;
    if(left>(UINT64_MAX-a->source_micro)/a->rate_ppm) return false;
    uint64_t pos=a->source_micro+left*a->rate_ppm;
    if(right>(UINT64_MAX-pos)/b->rate_ppm || pos+right*b->rate_ppm!=b->source_micro) return false;
    *out=frame<=split?a->source_micro+(frame-a->output_frame)*a->rate_ppm:pos+(frame-split)*b->rate_ppm;
    return true;
}
bool djlink_audio_observation_project(const djlink_rate_observation_t *o,uint64_t time,
    const unsigned *pending,unsigned count,bool complete,double *low,double *high)
{
    if(!o || !o->valid || !low || !high || time<o->local_us || time-o->local_us>1000000 ||
       !o->sample_rate || count>DJLINK_AUDIO_RATE_EVENTS || (count && !pending) ||
       o->rate_ppm<DJLINK_ENGINE_RATE_MIN_PPM || o->rate_ppm>DJLINK_ENGINE_RATE_MAX_PPM) return false;
    if(time==o->local_us) {
        *low=nextafter((double)o->source_micro,-INFINITY);
        *high=nextafter((double)o->source_micro,INFINITY);return true;
    }
    if(!complete) return false;
    unsigned min=o->rate_ppm,max=min;
    for(unsigned n=0;n<count;n++) {
        if(pending[n]<DJLINK_ENGINE_RATE_MIN_PPM || pending[n]>DJLINK_ENGINE_RATE_MAX_PPM) return false;
        if(pending[n]<min) min=pending[n];
        if(pending[n]>max) max=pending[n];
    }
    long double frames=(long double)(time-o->local_us)*o->sample_rate/1000000.0L;
    double a=(double)((long double)o->source_micro+frames*min),b=(double)((long double)o->source_micro+frames*max);
    if(!isfinite(a) || !isfinite(b)) return false;
    *low=nextafter(a,-INFINITY);*high=nextafter(b,INFINITY);return true;
}
bool djlink_audio_history_append(const djlink_audio_rate_block_t *b,const djlink_rate_observation_t *o,
    djlink_audio_local_history_t *h)
{
    if(!h) return false;
    if(!b || !b->valid || !o || !o->valid) {h->point.valid=false;return false;}
    bool continuous=h->point.valid && observation_context(&h->point,o) && h->point.output_frame==b->output_frame &&
        h->point.source_micro==b->source_micro;
    if(!continuous) {
        h->count=1;h->events[0]=(djlink_audio_rate_event_t){.output_frame=b->output_frame,
            .source_micro=b->source_micro,.rate_ppm=b->start_rate_ppm,.kind=DJLINK_AUDIO_RATE_BASELINE};
    }
    for(unsigned n=0;n<b->trace.count;n++) {
        if(h->count==DJLINK_AUDIO_RATE_EVENTS) {
            memmove(h->events,h->events+1,(DJLINK_AUDIO_RATE_EVENTS-1)*sizeof(h->events[0]));h->count--;
        }
        djlink_audio_rate_event_t *e=&h->events[h->count++];*e=b->trace.events[n];
        uint64_t ignored;
        if(!djlink_audio_rate_block_event_time(b,n,&e->output_frame,&ignored)) {h->point.valid=false;return false;}
        e->source_micro=(uint64_t)b->origin*1000000+b->trace.events[n].source_micro;
    }
    h->point=*o;return true;
}
static bool history_query(const djlink_audio_local_history_t *h,uint64_t time,uint64_t *out,unsigned *rate)
{
    if(!h || !out || !h->point.valid || !h->count || h->count>DJLINK_AUDIO_RATE_EVENTS ||
       time>h->point.local_us || h->point.local_us-time>1000000 || !h->point.sample_rate) return false;
    long double frames=(long double)(h->point.local_us-time)*h->point.sample_rate/1000000.0L;
    long double frame=(long double)h->point.output_frame-frames;
    if(frame<h->events[0].output_frame) return false;
    unsigned n=h->count-1;while(n && frame<h->events[n].output_frame) n--;
    const djlink_audio_rate_event_t *e=&h->events[n];
    long double pos=e->source_micro+(frame-e->output_frame)*e->rate_ppm;
    if(pos<0 || pos>UINT64_MAX) return false;
    *out=(uint64_t)(pos+.5L);*rate=e->rate_ppm;return true;
}
bool djlink_audio_history_at(const djlink_audio_local_history_t *h,uint64_t time,uint64_t *out)
{unsigned rate;return history_query(h,time,out,&rate);}
bool djlink_audio_history_observe(const djlink_audio_local_history_t *h,uint64_t time,djlink_rate_observation_t *out)
{
    if(!out) return false;
    uint64_t source;unsigned rate;
    if(!history_query(h,time,&source,&rate)) return false;
    *out=h->point;out->source_micro=source;out->rate_ppm=rate;out->local_us=time;out->phase_valid=false;
    /* Evaluation at a fractional sample time, never a new wire observation. */
    out->sequence=0;out->output_frame=0;out->adoption_known=false;out->adoption_us=out->adoption_frame=0;
    return true;
}
