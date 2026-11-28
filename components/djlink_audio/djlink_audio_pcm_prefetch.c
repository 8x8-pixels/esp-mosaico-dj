#include "djlink_audio_pcm_prefetch.h"
#include "djlink_audio_hotcue.h"
#include "djlink_audio_pcm_cache_internal.h"
#include <string.h>

_Static_assert(sizeof(djlink_audio_pcm_prefetch_t)<=256+512,"PCM hints/scheduler budget");
_Static_assert(sizeof(djlink_audio_pcm_cache_t)+sizeof(djlink_audio_pcm_supply_t)+
    sizeof(djlink_audio_pcm_cached_engine_t)+384+sizeof(djlink_audio_pcm_prefetch_t)<=8192,"PCM full management budget");
typedef struct {
    uint32_t first,count,anchor,head,guard_first,guard_count,rate;
    uint32_t base,length,ready,occupied,safe,bg_safe;
    uint32_t hint_ready[8],hint_busy[8],cue_ready[8],cue_busy[8];
    int direction;
} catalog_t;
static uint32_t minimum(uint32_t a,uint32_t b) {return a<b?a:b;}
static uint32_t maximum(uint32_t a,uint32_t b) {return a>b?a:b;}
static uint64_t add(uint64_t a,uint64_t b) {return UINT64_MAX-a<b?UINT64_MAX:a+b;}
static uint32_t chunks(const djlink_audio_pcm_prefetch_t *p) {return (uint32_t)(((uint64_t)p->duration+8191)/8192);}
static bool inside(uint32_t chunk,uint32_t first,uint32_t count)
{return chunk>=first && (uint64_t)chunk<(uint64_t)first+count;}
bool djlink_audio_pcm_prefetch_init(djlink_audio_pcm_prefetch_t *p,const djlink_audio_pcm_cache_t *c,
    const djlink_audio_pcm_prefetch_config_t *config)
{
    djlink_audio_pcm_prefetch_config_t cfg=config?*config:(djlink_audio_pcm_prefetch_config_t){225000,50000,125000};
    if(!p || !c || !c->epoch || c->epoch==UINT32_MAX || c->duration<2 || c->duration==UINT32_MAX ||
        !cfg.decode_page_us || cfg.prepare_us>10000000 || cfg.decode_page_us>10000000 || cfg.margin_us>10000000) return false;
    *p=(djlink_audio_pcm_prefetch_t){.config=cfg,.epoch=c->epoch,.duration=c->duration};return true;
}
bool djlink_audio_pcm_prefetch_set_cues(djlink_audio_pcm_prefetch_t *p,const uint32_t positions[8],uint32_t mask)
{
    if(!p || mask>255 || (!positions && mask)) return false;
    uint32_t copy[8]={0};
    for(unsigned i=0;i<8;i++) if(mask&(1U<<i)) {if(positions[i]>=p->duration) return false;copy[i]=positions[i];}
    if(mask==p->cue_mask && !memcmp(copy,p->cues,sizeof(copy))) return true;
    for (unsigned i = 0; i < 8; ++i) {
        uint32_t first = copy[i] / 8192;
        uint64_t end = (uint64_t)copy[i] + DJLINK_AUDIO_HOTCUE_PREPARE_FRAMES;
        if (end > p->duration) end = p->duration;
        p->cue_first_chunk[i] = first;
        p->cue_chunk_count[i] = (uint32_t)((end + 8191) / 8192) - first;
    }
    p->cues_dirty=true;
    if(p->cues_dirty) p->cue_ready_mask=0;
    memcpy(p->cues,copy,sizeof(copy));p->cue_mask=mask;return true;
}
bool djlink_audio_pcm_prefetch_retarget(djlink_audio_pcm_prefetch_t *p,djlink_audio_pcm_cached_engine_t *e,uint32_t target)
{
    if(p->epoch!=e->epoch || p->failure_capacity || p->direction<0 || p->interest!=atomic_load(&e->supply->interest_revision)) return false;
    uint32_t chunk=target/8192;
    if(p->batch_count && inside(chunk,p->batch_first,p->batch_count)) {p->kind=DJLINK_PREFETCH_MAIN;return true;}
    uint32_t bits=0;
    for(uint32_t i=0;i<e->view.cache->page_count;i++) {
        const djlink_audio_pcm_page_t *page=&e->view.cache->pages[i];
        if(page->epoch==e->epoch && inside(page->chunk,chunk,16) && djlink_audio_pcm_cache_state(page)==DJLINK_PCM_PAGE_READY) bits|=1U<<(page->chunk-chunk);
    }
    if(!(bits&1U)) return false;
    if(!p->batch_count) return !e->supply->outstanding;
    if(p->batch_first<=chunk || p->batch_first-chunk>minimum(15,p->lead_pages+2)) return false;
    uint32_t mask=(1U<<(p->batch_first-chunk))-1;
    if((bits&mask)!=mask) return false;
    p->kind=DJLINK_PREFETCH_MAIN;return true;
}
void djlink_audio_pcm_prefetch_preview(djlink_audio_pcm_prefetch_t *p,uint32_t target,bool enabled,uint64_t deadline_us)
{
    p->preview_first=target/8192;
    p->preview_count=enabled && target<p->duration?minimum(2,chunks(p)-p->preview_first):0;
    p->preview_deadline_us=deadline_us;
}
static void clear_batch(djlink_audio_pcm_prefetch_t *p)
{p->batch_count=p->batch_cursor=0;p->kind=DJLINK_PREFETCH_NONE;p->batch_started=false;memset(p->requests,0,sizeof(p->requests));}
static bool cancel_batch(djlink_audio_pcm_prefetch_t *p,djlink_audio_pcm_cached_engine_t *e)
{
    uint32_t current=atomic_load(&e->supply->interest_revision);
    if(current>=UINT32_MAX-1 || djlink_audio_pcm_supply_set_interest(e->supply,current+1)!=DJLINK_PCM_CACHE_OK) return false;
    p->interest=current+1;p->decoder_known=false;clear_batch(p);return true;
}
static djlink_audio_pcm_retry_t *error_slot(djlink_audio_pcm_prefetch_t *p,uint32_t chunk)
{
    for(unsigned i=0;i<8;i++) if(p->errors[i].failures && p->errors[i].chunk==chunk) return &p->errors[i];
    return NULL;
}
bool djlink_audio_pcm_prefetch_retry_pending(const djlink_audio_pcm_prefetch_t *p,uint32_t chunk)
{
    if(!p || p->failure_capacity) return false;
    for(unsigned i=0;i<8;i++) if(p->errors[i].failures && p->errors[i].chunk==chunk) return p->errors[i].failures==1;
    return false;
}
static bool retry_allowed(djlink_audio_pcm_prefetch_t *p,uint32_t chunk)
{
    djlink_audio_pcm_retry_t *r=error_slot(p,chunk);
    return !p->failure_capacity && (!r || (r->failures==1 && p->tick>=r->retry_tick));
}
static bool reports(djlink_audio_pcm_prefetch_t *p,djlink_audio_pcm_cached_engine_t *e)
{
    bool failed=false;
    for(uint32_t j=0;j<e->completed_count;j++) {
        const djlink_audio_pcm_completion_t *r=&e->completed[j];
        for(unsigned i=0;i<8;i++) if(p->requests[i]==r->request_id) p->requests[i]=0;
        if(r->interest_revision!=p->interest) continue;
        uint32_t chunk=e->view.cache->pages[r->page_id].chunk;
        djlink_audio_pcm_retry_t *slot=error_slot(p,chunk);
        if(r->result==DJLINK_PCM_SUPPLY_OK) {
            p->decoder_next=r->next_frame;p->decoder_known=true;
            if(slot) memset(slot,0,sizeof(*slot));
        } else {
            p->decoder_known=false;
            if(r->result==DJLINK_PCM_SUPPLY_CANCELLED) continue;
            if(!slot) for(unsigned i=0;i<8;i++) if(!p->errors[i].failures) {slot=&p->errors[i];slot->chunk=chunk;break;}
            if(!slot) p->failure_capacity=true;
            else {slot->failures=minimum(slot->failures+1,2);slot->retry_tick=p->tick+1;}
            p->last_result=r->result;failed=true;
        }
    }
    if(failed && p->batch_count && !cancel_batch(p,e)) return false;
    bool waiting=false;for(unsigned i=0;i<8;i++) if(p->requests[i]) waiting=true;
    if(p->batch_count && p->batch_cursor==p->batch_count && !waiting) clear_batch(p);
    return true;
}
static uint32_t head(const djlink_audio_pcm_cached_engine_t *e)
{
    uint64_t f=e->scratching?e->view.position:(uint64_t)e->origin+e->picola->source_micro/1000000;
    return f<e->view.cache->duration?(uint32_t)f:e->view.cache->duration-1;
}
static void shape(djlink_audio_pcm_prefetch_t *p,djlink_audio_pcm_cached_engine_t *e,catalog_t *c)
{
    uint32_t frame=e->pending?e->target:e->loop_wait?0:e->view.position;
    if(e->scratching && e->blocked_direction==p->direction && e->pending_q16>=0) frame=(uint32_t)(e->pending_q16/65536);
    if(frame>=p->duration) frame=p->duration-1;
    c->anchor=frame;c->head=head(e);c->direction=e->pending || e->loop_wait?1:p->direction;
    int speed=atomic_load(&e->speed);
    c->rate=e->scratching?(uint32_t)(speed<0?-speed:speed)*1000:e->paused?0:e->rate_ppm;
    uint32_t batch=minimum(8,maximum(1,e->view.cache->page_count>2?e->view.cache->page_count-2:1));
    uint64_t time=(uint64_t)p->config.prepare_us+(uint64_t)p->config.decode_page_us*(c->direction<0?batch:1)+p->config.margin_us;
    uint64_t frames=(time*48*c->rate+999999999)/1000000000;
    uint32_t desired=maximum(8,(uint32_t)((frames+8191)/8192)+2);
    uint32_t extra=(e->loop && !e->scratching?2:0)+(e->pending?2:0)+p->preview_count;
    uint32_t limit=minimum(16-extra,maximum(1,e->view.cache->page_count-batch));
    uint32_t lead=minimum(desired,limit>3?limit-3:limit-1);
    p->lead_pages=lead;if(lead<desired) p->risk|=DJLINK_PREFETCH_CAPACITY;
    uint32_t anchor=frame/8192;
    if(c->direction>0) {
        c->first=e->pending?anchor:minimum(anchor>2?anchor-2:0,c->head/8192>2?c->head/8192-2:0);
        uint32_t end=minimum(chunks(p),anchor+lead+1);
        while(end-c->first>limit && end>anchor+1) --end;
        if(end-c->first>limit) c->first=end-limit;
        c->count=end-c->first;
    } else {
        c->first=anchor>lead?anchor-lead:0;
        uint32_t end=minimum(chunks(p),anchor+3);
        if(end-c->first>limit) end=c->first+limit;
        if(end<=anchor) {end=anchor+1;c->first=end-limit;}
        c->count=end-c->first;
    }
    if(!e->loop_wait) {
        c->guard_first=c->head/8192;uint32_t last=c->guard_first;
        if(e->pending || e->scratching) last=minimum(p->duration-1,c->head+1)/8192;
        else {
            uint32_t input=minimum(e->view.position,p->duration-1)/8192;
            c->guard_first=minimum(c->guard_first,input);last=maximum(last,input);
        }
        c->guard_count=last-c->guard_first+1;
    }
    c->base=c->direction<0 && c->first>7?c->first-7:c->direction<0?0:c->first;
    uint32_t end=c->first+c->count;
    if(c->direction>0) end=minimum(chunks(p),end+7);
    c->length=minimum(32,end-c->base);
}
static void hint(djlink_audio_pcm_prefetch_t *p,uint32_t first,uint32_t count,uint32_t priority,int direction,uint64_t deadline)
{
    if(!count || p->hint_count==8) return;
    p->hints[p->hint_count++]=(djlink_audio_pcm_hint_t){p->epoch,p->interest,first,count,direction,priority,deadline};
}
static void hints(djlink_audio_pcm_prefetch_t *p,djlink_audio_pcm_cached_engine_t *e,const catalog_t *c,uint64_t now)
{
    p->hint_count=0;hint(p,c->first,c->count,DJLINK_PCM_PROTECT_ACTIVE,c->direction,now);
    if(p->batch_count) hint(p,p->batch_first,p->batch_count,DJLINK_PCM_PROTECT_ACTIVE,1,p->needed_deadline_us);
    if(e->pending && !inside(c->head/8192,c->first,c->count)) hint(p,c->guard_first,c->guard_count,DJLINK_PCM_PROTECT_ACTIVE,1,now);
    p->preview_hint=p->hint_count;
    hint(p,p->preview_first,p->preview_count,DJLINK_PCM_PROTECT_ACTIVE,1,p->preview_deadline_us);
    if(e->loop && !e->scratching) hint(p,0,minimum(2,chunks(p)),DJLINK_PCM_PROTECT_ACTIVE,1,UINT64_MAX);

}
static uint32_t cue_first(const djlink_audio_pcm_prefetch_t *p,unsigned slot) {return p->cue_first_chunk[slot];}
static uint32_t cue_count(const djlink_audio_pcm_prefetch_t *p,unsigned slot)
{
    return p->cue_chunk_count[slot];
}
static uint32_t cue_bits(const djlink_audio_pcm_prefetch_t *p,uint32_t chunk)
{
    uint32_t mask=0;
    for(unsigned j=0;j<8;j++) if((p->cue_mask&(1U<<j)) && inside(chunk,cue_first(p,j),cue_count(p,j))) mask|=1U<<j;
    return mask;
}
static void cue_admission(djlink_audio_pcm_prefetch_t *p,uint32_t pages)
{
    uint32_t limit=pages>26?minimum(8,(pages-26)/4):0,allowed=0;
    if(limit && p->urgent_slot && p->urgent_slot<=8 && (p->cue_mask&(1U<<(p->urgent_slot-1)))) {
        allowed|=1U<<(p->urgent_slot-1);--limit;
    }
    for(unsigned j=0;j<8 && limit;j++) if((p->cue_mask&(1U<<j)) && !(allowed&(1U<<j))) {allowed|=1U<<j;--limit;}
    p->cue_admitted_mask=allowed;
}
static void protect_cues(djlink_audio_pcm_prefetch_t *p,djlink_audio_pcm_cache_t *cache)
{
    for(uint32_t i=0;i<cache->page_count;i++) if(djlink_audio_pcm_cache_state(&cache->pages[i])!=DJLINK_PCM_PAGE_FREE &&
        (cue_bits(p,cache->pages[i].chunk)&p->cue_admitted_mask)) cache->pages[i].protect_mask|=DJLINK_PCM_PROTECT_CUE;
}
static bool catalog_capacity(const djlink_audio_pcm_cache_t *cache,catalog_t *c)
{
    c->safe=c->bg_safe=0;
    for(uint32_t i=0;i<cache->page_count;i++) {
        const djlink_audio_pcm_page_t *page=&cache->pages[i];
        uint32_t state=djlink_audio_pcm_cache_state(page);
        if(page->lease<UINT32_MAX-1 && !djlink_audio_pcm_cache_pin_count(page) &&
            (state==DJLINK_PCM_PAGE_FREE || (state==DJLINK_PCM_PAGE_READY &&
             !inside(page->chunk,c->guard_first,c->guard_count)))) {
            ++c->safe;
            if(state==DJLINK_PCM_PAGE_FREE || !inside(page->chunk,c->first,c->count)) ++c->bg_safe;
        }
    }
    return c->bg_safe!=0;
}
static void catalog(djlink_audio_pcm_prefetch_t *p,djlink_audio_pcm_cache_t *cache,
    catalog_t *c,bool background)
{
    djlink_audio_pcm_cache_catalog_sync(cache);
    djlink_audio_pcm_cache_catalog_main(cache,c->base,c->length,&c->ready,&c->occupied);
    for(uint32_t j=1;background && j<p->hint_count;j++) {
        uint32_t occupied;
        djlink_audio_pcm_cache_catalog_range(cache,p->hints[j].first_chunk,p->hints[j].chunk_count,&c->hint_ready[j],&occupied);
        c->hint_busy[j]=occupied&~c->hint_ready[j];
    }
    for(unsigned j=0;j<8;j++) if(p->cue_mask&(1U<<j)) {
        uint32_t occupied;
        djlink_audio_pcm_cache_catalog_range(cache,cue_first(p,j),cue_count(p,j),&c->cue_ready[j],&occupied);
        if(background) c->cue_busy[j]=occupied&~c->cue_ready[j];
    }
}
static bool ready(const catalog_t *c,uint32_t chunk) {return inside(chunk,c->base,c->length) && (c->ready&(1U<<(chunk-c->base)));}
static bool busy(const catalog_t *c,uint32_t chunk) {return inside(chunk,c->base,c->length) && (c->occupied&(1U<<(chunk-c->base))) && !ready(c,chunk);}
static uint64_t deadline(uint64_t now,uint32_t frame,uint32_t chunk,int dir,uint32_t rate)
{
    uint64_t edge=dir>0?(uint64_t)chunk*8192:(uint64_t)(chunk+1)*8192-1;
    uint64_t distance=dir>0?(edge>frame?edge-frame:0):(frame>edge?frame-edge:0);
    if(!distance) return now;
    return rate?add(now,distance*1000000000ULL/(48ULL*rate)):UINT64_MAX;
}
static bool need(const catalog_t *c,djlink_audio_pcm_cached_engine_t *e,uint32_t *chunk)
{
    uint32_t anchor=c->anchor/8192;
    if(e->scratching && c->anchor%8192==8191 && c->anchor+1<e->view.cache->duration && !ready(c,anchor+1)) {*chunk=anchor+1;return true;}
    if(c->direction>0) for(uint32_t i=anchor;i<c->first+c->count;i++) {if(!ready(c,i)) {*chunk=i;return true;}}
    if(c->direction<0) for(int64_t i=anchor;i>=(int64_t)c->first;i--) {if(!ready(c,(uint32_t)i)) {*chunk=(uint32_t)i;return true;}}
    return false;
}
static bool start_batch(djlink_audio_pcm_prefetch_t *p,djlink_audio_pcm_cached_engine_t *e,
    uint32_t first,uint32_t count,uint32_t kind,uint64_t now)
{
    if(!count) return true;
    if(p->batch_id>=UINT32_MAX-1) return false;
    ++p->batch_id;p->batch_first=first;p->batch_count=count;p->batch_cursor=0;p->kind=kind;
    p->started_us=now;p->batch_started=false;
    p->setup_us=p->decoder_known && p->decoder_next==(uint64_t)first*8192 && !e->supply->outstanding?0:p->config.prepare_us;
    /* A cancelled callback cannot be interrupted. Old loaned requests may
     * still owe one prepare/copy boundary before the new prepare can start. */
    if(e->supply->outstanding) p->setup_us+=maximum(p->config.prepare_us,p->config.decode_page_us);
    memset(p->requests,0,sizeof(p->requests));return true;
}
static uint32_t range_missing(uint32_t ready_bits,uint32_t busy_bits,uint32_t count)
{
    for(uint32_t i=0;i<count;i++) if(!(ready_bits&(1U<<i))) return busy_bits&(1U<<i)?UINT32_MAX:i;
    return UINT32_MAX;
}
static bool same_protection(const djlink_audio_pcm_hint_t *a,const djlink_audio_pcm_hint_t *b)
{
    return a->epoch==b->epoch && a->interest_revision==b->interest_revision &&
        a->first_chunk==b->first_chunk && a->chunk_count==b->chunk_count &&
        a->direction==b->direction && a->priority==b->priority;
}
bool djlink_audio_pcm_prefetch_step(djlink_audio_pcm_prefetch_t *p,djlink_audio_pcm_cached_engine_t *e,uint64_t now)
{
    if(!p || !e || p->epoch!=e->epoch || p->duration!=e->view.cache->duration || p->tick==UINT64_MAX || (p->tick && now<p->last_us)) return false;
    djlink_audio_pcm_hint_t previous_hints[5];
    uint32_t previous_count=p->hint_count,previous_admission=p->cue_admitted_mask;
    if (previous_count <= 5) memcpy(previous_hints,p->hints,previous_count*sizeof(previous_hints[0]));
    bool cues_changed=p->cues_dirty;
    ++p->tick;p->last_us=now;p->risk=p->sent=0;
    if(e->quiescing || e->quiesced || e->retired || e->fault) {clear_batch(p);p->cue_ready_mask=0;return true;}
    int speed=atomic_load(&e->speed),dir=e->scratching?(speed<0?-1:speed>0?1:p->direction?p->direction:1):1;
    uint32_t interest=atomic_load(&e->supply->interest_revision);
    bool changed=interest!=p->interest || (p->direction && dir!=p->direction);
    if(changed) {
        if(p->direction && dir!=p->direction && interest==p->interest && !cancel_batch(p,e)) return false;
        p->interest=atomic_load(&e->supply->interest_revision);clear_batch(p);
        p->decoder_known=false;
        memset(p->errors,0,sizeof(p->errors));p->failure_capacity=false;
    }
    p->direction=dir;p->op_id=e->op_id;
    if(p->cues_dirty && p->kind==DJLINK_PREFETCH_CUE && !cancel_batch(p,e)) return false;
    if(p->kind==DJLINK_PREFETCH_PREVIEW && (!p->preview_count || !inside(p->batch_first,p->preview_first,p->preview_count)) && !cancel_batch(p,e)) return false;
    p->cues_dirty=false;
    if(!reports(p,e)) return false;
    cue_admission(p,e->view.cache->page_count);
    catalog_t c={0};shape(p,e,&c);hints(p,e,&c,now);catalog(p,e->view.cache,&c,!e->supply->outstanding && !e->scratching);
    uint32_t wanted=0;bool missing=need(&c,e,&wanted);
    uint32_t next=c.direction>0?c.first+c.count:c.first?c.first-1:UINT32_MAX;
    p->needed_deadline_us=missing?deadline(now,c.anchor,wanted,c.direction,c.rate):
        next<chunks(p)?deadline(now,c.anchor,next,c.direction,c.rate):UINT64_MAX;
    if(p->batch_count && p->kind!=DJLINK_PREFETCH_MAIN && missing) {
        uint64_t finish=add(p->started_us,(uint64_t)p->setup_us+(uint64_t)p->config.decode_page_us*p->batch_count);
        uint64_t remaining=finish>now?finish-now:0;
        if(p->needed_deadline_us<=add(now,remaining+p->config.prepare_us+p->config.decode_page_us+p->config.margin_us)) {
            if(!cancel_batch(p,e)) return false;
        }
    }
    if(!p->batch_count && missing) {
        if(busy(&c,wanted)) p->risk|=DJLINK_PREFETCH_FIFO;
        else if(!retry_allowed(p,wanted)) p->risk|=DJLINK_PREFETCH_FAILURE;
        else {
            (void)catalog_capacity(e->view.cache,&c);
            uint32_t count=minimum(8,c.safe),first=wanted;
            if(!count) p->risk|=DJLINK_PREFETCH_CAPACITY;
            else {
                bool backward=c.direction<0 && wanted<=c.anchor/8192;
                uint32_t n=1;
                if(backward) {
                    while(n<count && first && inside(first-1,c.base,c.length) && !ready(&c,first-1) && !busy(&c,first-1) && retry_allowed(p,first-1)) {--first;++n;}
                } else while(n<count && first+n<chunks(p) && inside(first+n,c.base,c.length) && !ready(&c,first+n) && !busy(&c,first+n) && retry_allowed(p,first+n)) ++n;
                if(!start_batch(p,e,first,n,DJLINK_PREFETCH_MAIN,now)) return false;
            }
        }
    }
    if(!p->batch_count && !missing && !e->supply->outstanding && !e->scratching && catalog_capacity(e->view.cache,&c)) {
        for(uint32_t j=1;j<p->hint_count;j++) {
            const djlink_audio_pcm_hint_t *h=&p->hints[j];
            bool loop=e->loop && h->first_chunk==0 && h->priority==DJLINK_PCM_PROTECT_ACTIVE;
            bool preview=p->preview_count && j==p->preview_hint;
            if(!loop && !preview) continue;
            uint32_t offset=range_missing(c.hint_ready[j],c.hint_busy[j],h->chunk_count);
            if(offset==UINT32_MAX || !retry_allowed(p,h->first_chunk+offset)) continue;
            uint32_t count=1;
            while(count<minimum(8,c.bg_safe) && offset+count<h->chunk_count &&
                !(c.hint_ready[j]&(1U<<(offset+count))) && !(c.hint_busy[j]&(1U<<(offset+count))) && retry_allowed(p,h->first_chunk+offset+count)) ++count;
            uint64_t cost=2ULL*p->config.prepare_us+(uint64_t)p->config.decode_page_us*(count+1)+p->config.margin_us;
            if(!e->paused && p->needed_deadline_us<add(now,cost)) continue;
            if(preview && p->preview_deadline_us<add(now,cost)) p->risk|=DJLINK_PREFETCH_DEADLINE;
            if(!start_batch(p,e,h->first_chunk+offset,count,preview?DJLINK_PREFETCH_PREVIEW:DJLINK_PREFETCH_LOOP,now)) return false;
            break;
        }
        for(unsigned j=0;j<8 && !p->batch_count;j++) {
            unsigned slot=(p->cue_cursor+j)%8;
            if(j==0 && p->urgent_slot && p->urgent_slot<=8) slot=p->urgent_slot-1;
            if(!(p->cue_admitted_mask&(1U<<slot))) continue;
            uint32_t offset=range_missing(c.cue_ready[slot],c.cue_busy[slot],cue_count(p,slot));
            if(offset==UINT32_MAX || !retry_allowed(p,cue_first(p,slot)+offset)) continue;
            uint32_t count=1;
            while(count<minimum(8,c.bg_safe) && offset+count<cue_count(p,slot) &&
                !(c.cue_ready[slot]&(1U<<(offset+count))) && !(c.cue_busy[slot]&(1U<<(offset+count))) &&
                retry_allowed(p,cue_first(p,slot)+offset+count)) ++count;
            uint64_t cost=2ULL*p->config.prepare_us+(uint64_t)p->config.decode_page_us*(count+1)+p->config.margin_us;
            if(!e->paused && p->needed_deadline_us<add(now,cost)) continue;
            if(!start_batch(p,e,cue_first(p,slot)+offset,count,DJLINK_PREFETCH_CUE,now)) return false;
        }
        if(!p->batch_count && e->paused && c.head/8192>c.first) {
            uint32_t top=c.head/8192-1;
            for(int64_t ch=top;ch>=(int64_t)c.first;ch--) if(!ready(&c,(uint32_t)ch)) {
                if(!busy(&c,(uint32_t)ch) && retry_allowed(p,(uint32_t)ch)) {
                    uint32_t first=(uint32_t)ch,count=1;
                    while(count<minimum(2,c.safe) && first>c.first && !ready(&c,first-1) && !busy(&c,first-1) && retry_allowed(p,first-1)) {--first;++count;}
                    if(!start_batch(p,e,first,count,DJLINK_PREFETCH_HISTORY,now)) return false;
                }
                break;
            }
        }
    }
    p->cue_cursor=(p->cue_cursor+1)%8;
    hints(p,e,&c,now);
    if(p->hint_count>5) return false;
    bool rebuild=e->view.cache->protection_dirty || !p->protection_valid || cues_changed ||
        previous_admission!=p->cue_admitted_mask || previous_count!=p->hint_count;
    for(unsigned i=0;!rebuild && i<p->hint_count;i++)
        if(!same_protection(&previous_hints[i],&p->hints[i])) rebuild=true;
    if(rebuild) {
        if(djlink_audio_pcm_cache_protect(e->view.cache,p->hints,p->hint_count)!=DJLINK_PCM_CACHE_OK) {
            p->protection_valid=false;return false;
        }
        protect_cues(p,e->view.cache);
        e->view.cache->protection_dirty=false;
        p->protection_valid=true;
    }
    p->cue_ready_mask=0;
    for(unsigned j=0;j<8;j++) if((p->cue_mask&(1U<<j)) && c.cue_ready[j]==((1U<<cue_count(p,j))-1)) p->cue_ready_mask|=1U<<j;
    if(p->batch_count) {
        uint32_t needed=missing && inside(wanted,p->batch_first,p->batch_count)?wanted-p->batch_first+1:1;
        p->needed_eta_us=add(p->batch_started?p->started_us:now,(uint64_t)p->setup_us+(uint64_t)p->config.decode_page_us*needed+p->config.margin_us);
        if(missing && p->needed_eta_us>p->needed_deadline_us) p->risk|=DJLINK_PREFETCH_DEADLINE;
        uint64_t supply_time=(uint64_t)(c.direction<0?p->setup_us:0)+(uint64_t)p->config.decode_page_us*p->batch_count;
        if(c.rate && supply_time*48*c.rate>(uint64_t)p->batch_count*8192*1000000000ULL) p->risk|=DJLINK_PREFETCH_THROUGHPUT;
    } else p->needed_eta_us=now;
    for(unsigned attempt=0;attempt<2 && p->batch_cursor<p->batch_count;attempt++) {
        if(e->supply->outstanding>=16) {p->risk|=DJLINK_PREFETCH_FIFO;break;}
        if(e->view.cache->last_request_id>=UINT32_MAX-1) return false;
        uint32_t chunk=p->batch_first+p->batch_cursor;
        djlink_audio_pcm_token_t token;uint32_t evicted;
        bool primary=p->kind==DJLINK_PREFETCH_MAIN || p->kind==DJLINK_PREFETCH_HISTORY;
        uint32_t guard_first=primary?c.guard_first:c.first,guard_count=primary?c.guard_count:c.count;
        djlink_audio_pcm_cache_result_t result=djlink_audio_pcm_cache_reserve_guarded_report(e->view.cache,chunk,
            e->view.cache->last_request_id+1,guard_first,guard_count,&token,&evicted);
        if(result==DJLINK_PCM_CACHE_HIT || result==DJLINK_PCM_CACHE_PENDING) {++p->batch_cursor;continue;}
        if(result==DJLINK_PCM_CACHE_FULL) {p->risk|=DJLINK_PREFETCH_CAPACITY;break;}
        if(result!=DJLINK_PCM_CACHE_OK) return false;
        if(evicted!=UINT32_MAX) p->cue_ready_mask&=~cue_bits(p,evicted);
        /* New RESERVED descriptors need their batch protection before another
         * reservation; exact mask follows the next bounded protect pass. */
        e->view.cache->pages[token.page_id].protect_mask=DJLINK_PCM_PROTECT_ACTIVE |
            ((cue_bits(p,chunk)&p->cue_admitted_mask)?DJLINK_PCM_PROTECT_CUE:0);
        result=djlink_audio_pcm_cache_submit(e->view.cache,e->supply,token,p->interest,p->batch_id,0);
        if(result!=DJLINK_PCM_CACHE_OK) {
            (void)djlink_audio_pcm_cache_abort_reserved(e->view.cache,token);
            if(result==DJLINK_PCM_CACHE_FULL) {p->risk|=DJLINK_PREFETCH_FIFO;break;}
            return false;
        }
        if(!p->batch_started) {p->started_us=now;p->batch_started=true;}
        p->requests[p->batch_cursor++]=token.request_id;++p->sent;
    }
    return true;
}
