#include "djlink_audio_pcm_cached_view.h"
#include <string.h>

_Static_assert(sizeof(djlink_audio_pcm_cached_view_t)<=128,"PCM cached view budget");
static bool valid(const djlink_audio_pcm_cached_view_t *v)
{return v && v->cache && v->active && v->epoch==v->cache->epoch;}
bool djlink_audio_pcm_cached_view_init(djlink_audio_pcm_cached_view_t *v,djlink_audio_pcm_cache_t *c)
{
    if(!v || !c || !c->epoch || c->duration<2 || c->duration==UINT32_MAX) return false;
    *v=(djlink_audio_pcm_cached_view_t){.cache=c,.epoch=c->epoch};return true;
}
bool djlink_audio_pcm_cached_view_begin(djlink_audio_pcm_cached_view_t *v)
{
    if(!v || !v->cache || v->active || v->epoch!=v->cache->epoch) return false;
    v->active=true;v->starved=false;v->budget_exhausted=false;v->lookups=0;
    v->picola_calls=0;v->process_limit=2*DJLINK_PCM_CACHED_BLOCK+32;return true;
}
static bool release(djlink_audio_pcm_cached_view_t *v,unsigned slot)
{
    if(!v->spans[slot].pcm) return true;
    if(djlink_audio_pcm_cache_unpin(v->cache,v->spans[slot].token)!=DJLINK_PCM_CACHE_OK) return false;
    v->spans[slot]=(djlink_audio_pcm_span_t){0};return true;
}
bool djlink_audio_pcm_cached_view_end(djlink_audio_pcm_cached_view_t *v)
{
    if(!v || !v->active) return false;
    bool first=release(v,0),second=release(v,1);
    v->active=false;return first && second;
}
bool djlink_audio_pcm_cached_view_release(djlink_audio_pcm_cached_view_t *v)
{
    if (!v || v->active) return false;
    bool first = release(v, 0), second = release(v, 1);
    return first && second;
}
bool djlink_audio_pcm_cached_view_keep(djlink_audio_pcm_cached_view_t *v)
{
    if (!valid(v)) return false;
    bool ok = true;
    for (unsigned i = 0; i < 2; ++i) {
        if (v->spans[i].pcm &&
            (v->position < v->first[i] ||
             v->position - v->first[i] >= v->spans[i].frames)) {
            if (!release(v, i)) ok = false;
        }
    }
    v->active = false;
    return ok;
}
static int resolve(djlink_audio_pcm_cached_view_t *v,uint32_t frame,int preserve)
{
    if(!valid(v) || frame>=v->cache->duration) return -1;
    uint32_t base=(frame/DJLINK_PCM_CACHE_FRAMES)*DJLINK_PCM_CACHE_FRAMES;
    for(unsigned i=0;i<2;i++) if(v->spans[i].pcm && v->first[i]==base) return (int)i;
    if(v->lookups>=DJLINK_PCM_CACHED_LOOKUPS) {v->starved=true;v->budget_exhausted=true;return -1;}
    unsigned slot=preserve==0?1:0;
    if(preserve<0 && v->spans[0].pcm && !v->spans[1].pcm) slot=1;
    if(!release(v,slot)) return -1;
    ++v->lookups;
    if(djlink_audio_pcm_cache_pin(v->cache,base,1,DJLINK_PCM_CACHE_FRAMES,&v->spans[slot])!=DJLINK_PCM_CACHE_OK) {
        v->starved=true;return -1;
    }
    v->first[slot]=base;return (int)slot;
}
static bool pair_at(djlink_audio_pcm_cached_view_t *v,uint32_t frame,uint16_t fraction,
    bool interpolate,int16_t pair[2])
{
    if(!valid(v) || frame>=v->cache->duration || (interpolate && frame>=v->cache->duration-1)) return false;
    int a=resolve(v,frame,-1);if(a<0) return false;
    int b=a;
    if(interpolate) {b=resolve(v,frame+1,a);if(b<0) return false;}
    const int16_t *first=v->spans[a].pcm+(size_t)(frame-v->first[a])*2;
    const int16_t *next=interpolate?v->spans[b].pcm+(size_t)(frame+1-v->first[b])*2:first;
    if(pair) for(unsigned c=0;c<2;c++) pair[c]=(int16_t)(((int64_t)first[c]*(65536-fraction)+(int64_t)next[c]*fraction)/65536);
    return true;
}
bool djlink_audio_pcm_cached_view_seek(djlink_audio_pcm_cached_view_t *v,uint32_t frame,uint16_t fraction,bool interpolate)
{
    if(!interpolate && fraction) return false;
    if(!pair_at(v,frame,fraction,interpolate,NULL)) return false;
    v->position=frame;v->fraction=fraction;return true;
}
bool djlink_audio_pcm_cached_view_sample(djlink_audio_pcm_cached_view_t *v,int16_t pair[2])
{
    if(!pair || !valid(v)) return false;
    return pair_at(v,v->position,v->fraction,true,pair);
}
bool djlink_audio_pcm_cached_view_process(djlink_audio_pcm_cached_view_t *v,
    djlink_audio_picola_stream_t *p,int16_t *output,uint32_t frames,uint32_t *produced,bool *done)
{
    if(!valid(v) || !p || !p->initialized || p->channels!=2 || !output || !produced || !done ||
        !frames || frames>DJLINK_PCM_CACHED_BLOCK || v->fraction || v->position>v->cache->duration) return false;
    *produced=0;*done=false;
    for(unsigned iteration=0;iteration<32;iteration++) {
        if(v->picola_calls>=v->process_limit) {v->budget_exhausted=true;break;}
        const int16_t *input=NULL;uint32_t available=0;
        if(v->position<v->cache->duration) {
            int slot=resolve(v,v->position,-1);
            if(slot>=0) {
                uint32_t offset=v->position-v->first[slot];
                available=v->spans[slot].frames-offset;input=v->spans[slot].pcm+(size_t)offset*2;
            }
        } else if(!p->eof && !djlink_audio_picola_stream_finish(p)) return false;
        djlink_audio_picola_stream_result_t result;
        ++v->picola_calls;
        if(!djlink_audio_picola_stream_process(p,input,available,output+(size_t)*produced*2,frames-*produced,&result) ||
            result.consumed>available || result.produced>frames-*produced) return false;
        v->position+=(uint32_t)result.consumed;*produced+=(uint32_t)result.produced;*done=result.done;
        if(*produced==frames || result.done || (!result.produced && !result.consumed)) break;
    }
    if(*produced<frames && !*done) v->starved=true;
    memset(output+(size_t)*produced*2,0,(size_t)(frames-*produced)*2*sizeof(int16_t));return true;
}
