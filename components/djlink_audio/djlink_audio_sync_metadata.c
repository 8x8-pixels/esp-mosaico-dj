#include "djlink_audio_sync_store.h"
#include "djlink_audio_hotcue.h"
#include "djlink_audio_seek.h"

_Static_assert(sizeof(djlink_sync_beat_t)==12,"metadata entry budget");
_Static_assert(sizeof(djlink_sync_metadata_t)==32,"metadata header budget");

size_t djlink_sync_metadata_bytes(uint32_t count)
{
    if(!count || count>DJLINK_SYNC_METADATA_MAX_BEATS) return 0;
    return sizeof(djlink_sync_metadata_t)+(size_t)count*sizeof(djlink_sync_beat_t);
}
bool djlink_sync_metadata_build(djlink_sync_metadata_t *m,size_t capacity,uint32_t count,
    uint32_t duration,uint32_t rate,uint32_t skipped,uint32_t id,uint32_t epoch,
    djlink_sync_beat_reader_t read,void *context)
{
    if(!m || capacity<sizeof(*m)) return false;
    m->count=0;
    size_t bytes=djlink_sync_metadata_bytes(count);
    if(!bytes || capacity<bytes || !duration || (rate!=44100 && rate!=48000) ||
       skipped>1 || !id || !epoch || !read) return false;
    m->duration=duration;m->index_rate=rate;m->skip_frames=skipped;
    m->id=id;m->source_epoch=epoch;m->reserved=0;m->geometry=count>=2;
    for(uint32_t i=0;i<count;i++) {
        djlink_sync_beat_t *b=&m->beats[i];
        if(!read(context,i,&b->analysis_ms,&b->bpm_x100) ||
           (i && b->analysis_ms<m->beats[i-1].analysis_ms)) return false;
        b->frame=UINT32_MAX;
        if(!djlink_audio_hotcue_import_position(b->analysis_ms,rate,skipped,duration,&b->frame) ||
           (i && b->frame<=m->beats[i-1].frame)) m->geometry=0;
    }
    m->count=count;return true;
}
bool djlink_sync_metadata_observe(const djlink_sync_metadata_t *m,djlink_rate_observation_t *o)
{
    if(!o) return false;
    o->phase_valid=false;o->phase_q32=o->bpm_x100=0;
    if(!m || !m->count || m->count>DJLINK_SYNC_METADATA_MAX_BEATS || !o->valid ||
       o->source_epoch!=m->source_epoch || o->sample_rate!=48000 ||
       o->source_micro>(uint64_t)m->duration*1000000) return false;
    uint32_t ms;
    if(!djlink_audio_analysis_time_ms((uint32_t)(o->source_micro/1000000),m->index_rate,m->skip_frames,&ms)) return false;
    uint32_t lo=0,hi=m->count;
    while(lo<hi) {uint32_t mid=lo+(hi-lo)/2;
        if(m->beats[mid].analysis_ms<=ms) lo=mid+1;else hi=mid;}
    uint32_t bpm=m->beats[lo?lo-1:0].bpm_x100;
    if(!bpm || bpm>100000) return false;
    o->bpm_x100=bpm;
    if(!m->geometry || o->source_micro<(uint64_t)m->beats[0].frame*1000000 ||
       o->source_micro>=(uint64_t)m->beats[m->count-1].frame*1000000) return true;
    lo=0;hi=m->count-1;
    while(hi-lo>1) {uint32_t mid=lo+(hi-lo)/2;
        if((uint64_t)m->beats[mid].frame*1000000<=o->source_micro) lo=mid;else hi=mid;}
    uint64_t width=(uint64_t)(m->beats[hi].frame-m->beats[lo].frame)*1000000;
    if(!width) return true;
    double phase=(double)(o->source_micro-(uint64_t)m->beats[lo].frame*1000000)/(double)width;
    o->phase_q32=(uint32_t)(phase*4294967296.0);o->phase_valid=true;return true;
}

unsigned djlink_sync_snapshot_observe(const djlink_sync_snapshot_t *s,const djlink_sync_metadata_t *m,
    uint64_t time,djlink_rate_observation_t *out)
{
    if(!out) return DJLINK_SYNC_OBSERVE_CONTEXT;
    *out=(djlink_rate_observation_t){0};
    if(!s || !m || !s->app_generation || !s->source_epoch || s->source_epoch!=m->source_epoch ||
       s->object_id!=m->id || s->duration!=m->duration || s->sample_rate!=48000) return DJLINK_SYNC_OBSERVE_CONTEXT;
    if(!(s->flags&DJLINK_SYNC_SOURCE_READY) ||
       (s->flags&(DJLINK_SYNC_SOURCE_PAUSED|DJLINK_SYNC_SOURCE_SCRATCH|DJLINK_SYNC_SOURCE_FAULT|DJLINK_SYNC_SOURCE_CHANGING))) {
        /* Static tempo is usable by a paused deck, but never a moving source point. */
        out->valid=true;out->source_epoch=s->source_epoch;out->sample_rate=s->sample_rate;
        out->source_micro=(uint64_t)s->position_frames*1000000;
        (void)djlink_sync_metadata_observe(m,out);
        out->valid=out->phase_valid=false;out->phase_q32=0;return DJLINK_SYNC_OBSERVE_STATE;
    }
    const djlink_rate_observation_t *p=&s->history.point;
    if(!p->valid || p->source_epoch!=s->source_epoch || p->transport_epoch!=s->transport_epoch ||
       p->sample_rate!=s->sample_rate) return DJLINK_SYNC_OBSERVE_HISTORY;
    if(time>p->local_us) return DJLINK_SYNC_OBSERVE_FUTURE;
    if(!time) *out=*p;
    else if(!djlink_audio_history_observe(&s->history,time,out)) return DJLINK_SYNC_OBSERVE_HISTORY;
    if(!djlink_sync_metadata_observe(m,out) || !out->phase_valid) {
        out->valid=out->phase_valid=false;return DJLINK_SYNC_OBSERVE_METADATA;
    }
    return DJLINK_SYNC_OBSERVE_OK;
}
