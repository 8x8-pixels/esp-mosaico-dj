#include "djlink_audio_phase_seek.h"
#include <math.h>
#include <stddef.h>

bool djlink_audio_phase_grid_init(djlink_audio_phase_grid_t *g,const uint32_t *frames,
    uint32_t count,uint32_t duration,uint32_t generation,uint32_t epoch)
{
    if(!g || !frames || count<2 || count>DJLINK_PHASE_GRID_MAX || !duration || !generation || !epoch) return false;
    for(uint32_t i=0;i<count;i++)
        if(frames[i]>=duration || (i && frames[i]<=frames[i-1])) return false;
    *g=(djlink_audio_phase_grid_t){frames,count,duration,generation,epoch};
    return true;
}

bool djlink_audio_phase_target(const djlink_audio_phase_grid_t *g,
    const djlink_audio_phase_request_t *r,uint32_t *target)
{
    if(!g || !r || !target || !g->frames || g->count<2 || g->count>DJLINK_PHASE_GRID_MAX ||
       r->generation!=g->generation || r->transport_epoch!=g->transport_epoch ||
       r->apply_us<r->reference_us || r->apply_us>r->expires_us ||
       r->expires_us<r->reference_us || r->expires_us-r->reference_us>1000000 ||
       !isfinite(r->head) || !isfinite(r->phase) || !isfinite(r->effective_bpm) ||
       r->phase<0 || r->phase>=1 || r->effective_bpm<=0 || r->effective_bpm>1000 ||
       r->head<g->frames[0] || r->head>=g->frames[g->count-1]) return false;
    uint32_t lo=0,hi=g->count-1;
    while(hi-lo>1) {
        uint32_t mid=lo+(hi-lo)/2;
        if(g->frames[mid]<=r->head) lo=mid; else hi=mid;
    }
    double phase=(r->head-g->frames[lo])/(g->frames[lo+1]-g->frames[lo]);
    double wanted=r->phase+(double)(r->apply_us-r->reference_us)*r->effective_bpm/60000000.0;
    wanted-=floor(wanted);
    double error=wanted-phase;
    error-=floor(error+0.5); /* Exactly half a beat chooses backward. */
    double coordinate=(double)lo+phase+error;
    if(coordinate<0 || coordinate>=(double)(g->count-1)) return false;
    uint32_t i=(uint32_t)coordinate;
    double frame=g->frames[i]+(coordinate-i)*(g->frames[i+1]-g->frames[i]);
    double rounded=ceil(frame-0.5); /* Nearest; ties choose lower frame. */
    if(rounded<0 || rounded>=(double)g->duration-1) return false;
    *target=(uint32_t)rounded;
    return true;
}

bool djlink_audio_observation_phase(djlink_rate_observation_t *o,const djlink_audio_phase_grid_t *g)
{
    if(!o) return false;
    o->phase_valid=false;o->phase_q32=o->bpm_x100=0;
    if(!o->valid || !g || !g->frames || g->count<2 || g->count>DJLINK_PHASE_GRID_MAX || !o->sample_rate ||
       g->generation!=o->source_epoch || g->transport_epoch!=o->transport_epoch ||
       o->source_micro<(uint64_t)g->frames[0]*1000000 ||
       o->source_micro>=(uint64_t)g->frames[g->count-1]*1000000) return false;
    uint32_t lo=0,hi=g->count-1;
    while(hi-lo>1) {uint32_t mid=lo+(hi-lo)/2;
        if((uint64_t)g->frames[mid]*1000000<=o->source_micro) lo=mid;else hi=mid;}
    uint64_t width=(uint64_t)(g->frames[hi]-g->frames[lo])*1000000;
    if(!width) return false;
    double phase=(double)(o->source_micro-(uint64_t)g->frames[lo]*1000000)/(double)width;
    double bpm=(double)o->sample_rate*6000000000.0/(double)width;
    if(!isfinite(bpm) || bpm<1 || bpm>100000) return false;
    o->phase_q32=(uint32_t)(phase*4294967296.0);o->bpm_x100=(uint32_t)lround(bpm);o->phase_valid=true;return true;
}
