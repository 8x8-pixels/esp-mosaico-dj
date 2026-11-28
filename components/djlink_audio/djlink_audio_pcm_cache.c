#include "djlink_audio_pcm_cache.h"
#include "djlink_audio_pcm_cache_internal.h"
#include <stddef.h>
#include <string.h>

_Static_assert(sizeof(djlink_audio_pcm_page_t)==32,"PCM page budget");
_Static_assert(sizeof(djlink_audio_pcm_hint_t)==32,"PCM hint budget");
_Static_assert(sizeof(djlink_audio_pcm_cache_t)<=3840,"PCM cache/control budget");

uint32_t djlink_audio_pcm_cache_state(const djlink_audio_pcm_page_t *p) {return p->state_pins&255U;}
uint32_t djlink_audio_pcm_cache_pin_count(const djlink_audio_pcm_page_t *p) {return p->state_pins>>8;}
static bool id_valid(uint32_t id) {return id && id<UINT32_MAX;}
static bool duration_valid(uint32_t n) {return n>=2 && n<UINT32_MAX;}
static djlink_audio_pcm_token_t token_for(const djlink_audio_pcm_cache_t *c,uint32_t i)
{
    const djlink_audio_pcm_page_t *p=&c->pages[i];
    return (djlink_audio_pcm_token_t){p->epoch,p->lease,p->request_id,i};
}
static bool equal(djlink_audio_pcm_token_t a,djlink_audio_pcm_token_t b)
{return a.epoch==b.epoch && a.lease==b.lease && a.request_id==b.request_id && a.page_id==b.page_id;}
static djlink_audio_pcm_page_t *matching(djlink_audio_pcm_cache_t *c,djlink_audio_pcm_token_t t)
{
    if(!c || t.page_id>=c->page_count || !id_valid(t.epoch) || !id_valid(t.lease) || !id_valid(t.request_id)) return NULL;
    return equal(t,token_for(c,t.page_id))?&c->pages[t.page_id]:NULL;
}
static int16_t *pcm_for(const djlink_audio_pcm_cache_t *c,uint32_t i)
{
    for(unsigned b=0;b<3;b++) {
        if(i<c->bindings[b].pages) return c->bindings[b].pcm+(size_t)i*DJLINK_PCM_CACHE_FRAMES*2;
        i-=c->bindings[b].pages;
    }
    return NULL;
}
static uint32_t expected(const djlink_audio_pcm_cache_t *c,uint32_t chunk)
{
    uint64_t first=(uint64_t)chunk*DJLINK_PCM_CACHE_FRAMES;
    if(first>=c->duration) return 0;
    uint32_t left=c->duration-(uint32_t)first;
    return left<DJLINK_PCM_CACHE_FRAMES?left:DJLINK_PCM_CACHE_FRAMES;
}
static void touch(djlink_audio_pcm_cache_t *c,uint32_t i)
{
    uint32_t old=c->pages[i].lru_rank;
    for(uint32_t j=0;j<c->page_count;j++) if(c->pages[j].lru_rank<old) ++c->pages[j].lru_rank;
    c->pages[i].lru_rank=0;
}
bool djlink_audio_pcm_cache_init(djlink_audio_pcm_cache_t *c,
    const djlink_audio_pcm_binding_t bindings[3],uint32_t epoch,uint32_t duration)
{
    if(!c || !bindings || !id_valid(epoch) || !duration_valid(duration)) return false;
    uint32_t count=0;
    for(unsigned i=0;i<3;i++) {
        if(bindings[i].pages>DJLINK_PCM_CACHE_PAGES-count) return false;
        count+=bindings[i].pages;
        if(!bindings[i].pages) continue;
        uintptr_t first=(uintptr_t)bindings[i].pcm;
        uintptr_t bytes=(uintptr_t)bindings[i].pages*DJLINK_PCM_CACHE_FRAMES*2*sizeof(int16_t);
        if(!first || first%_Alignof(int16_t) || first>UINTPTR_MAX-bytes) return false;
        for(unsigned j=0;j<i;j++) if(bindings[j].pages) {
            uintptr_t other=(uintptr_t)bindings[j].pcm;
            uintptr_t length=(uintptr_t)bindings[j].pages*DJLINK_PCM_CACHE_FRAMES*2*sizeof(int16_t);
            if(first<other+length && other<first+bytes) return false;
        }
    }
    if(!count) return false;
    /* Copy bindings first: caller may pass the object's quiescent binding array. */
    djlink_audio_pcm_binding_t copy[3];memcpy(copy,bindings,sizeof(copy));
    memset(c,0,sizeof(*c));memcpy(c->bindings,copy,sizeof(copy));
    c->protection_dirty=true;
    for(unsigned i=0;i<3;i++) c->catalog_dirty[i]=UINT32_MAX;
    c->epoch=epoch;c->duration=duration;c->page_count=count;
    for(uint32_t i=0;i<count;i++) {c->pages[i].epoch=epoch;c->pages[i].lru_rank=i;}
    return true;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_reserve_guarded_report(djlink_audio_pcm_cache_t *c,
    uint32_t chunk,uint32_t request_id,uint32_t guard_first,uint32_t guard_count,djlink_audio_pcm_token_t *out,uint32_t *evicted)
{
    if(evicted) *evicted=UINT32_MAX;
    if(out) memset(out,0,sizeof(*out));
    if(!c || !out || !id_valid(request_id)) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(!expected(c,chunk)) return DJLINK_PCM_CACHE_LIMIT;
    int candidate=-1;bool exhausted=false;
    for(uint32_t i=0;i<c->page_count;i++) {
        djlink_audio_pcm_page_t *p=&c->pages[i];uint32_t state=djlink_audio_pcm_cache_state(p);
        if(state!=DJLINK_PCM_PAGE_FREE && p->epoch==c->epoch && p->chunk==chunk) {
            *out=token_for(c,i);
            return state==DJLINK_PCM_PAGE_READY?DJLINK_PCM_CACHE_HIT:DJLINK_PCM_CACHE_PENDING;
        }
        if((state!=DJLINK_PCM_PAGE_FREE && state!=DJLINK_PCM_PAGE_READY) || djlink_audio_pcm_cache_pin_count(p)) continue;
        if(state==DJLINK_PCM_PAGE_READY && p->chunk>=guard_first && (uint64_t)p->chunk<(uint64_t)guard_first+guard_count) continue;
        if(p->lease>=UINT32_MAX-1) {exhausted=true;continue;}
        if(candidate<0) {candidate=(int)i;continue;}
        djlink_audio_pcm_page_t *best=&c->pages[candidate];
        uint32_t best_state=djlink_audio_pcm_cache_state(best);
        unsigned priority=(p->protect_mask&DJLINK_PCM_PROTECT_ACTIVE)?2:p->protect_mask?1:0;
        unsigned best_priority=(best->protect_mask&DJLINK_PCM_PROTECT_ACTIVE)?2:best->protect_mask?1:0;
        if((state==DJLINK_PCM_PAGE_FREE && best_state!=DJLINK_PCM_PAGE_FREE) ||
            (state==best_state && (priority<best_priority || (priority==best_priority && p->lru_rank>best->lru_rank)))) candidate=(int)i;
    }
    if(request_id<=c->last_request_id) return DJLINK_PCM_CACHE_STALE;
    if(candidate<0) return exhausted?DJLINK_PCM_CACHE_LIMIT:DJLINK_PCM_CACHE_FULL;
    djlink_audio_pcm_page_t *p=&c->pages[candidate];
    if(evicted && djlink_audio_pcm_cache_state(p)==DJLINK_PCM_PAGE_READY) *evicted=p->chunk;
    c->protection_dirty=true;
    c->catalog_dirty[(uint32_t)candidate/32]|=1U<<((uint32_t)candidate%32);
    ++p->lease;p->epoch=c->epoch;p->chunk=chunk;p->request_id=request_id;
    p->state_pins=DJLINK_PCM_PAGE_RESERVED;p->valid_frames=0;p->protect_mask=0;
    c->last_request_id=request_id;*out=token_for(c,(uint32_t)candidate);return DJLINK_PCM_CACHE_OK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_reserve_guarded(djlink_audio_pcm_cache_t *c,
    uint32_t chunk,uint32_t request_id,uint32_t guard_first,uint32_t guard_count,djlink_audio_pcm_token_t *out)
{return djlink_audio_pcm_cache_reserve_guarded_report(c,chunk,request_id,guard_first,guard_count,out,NULL);}

djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_reserve(djlink_audio_pcm_cache_t *c,
    uint32_t chunk,uint32_t request_id,djlink_audio_pcm_token_t *out)
{return djlink_audio_pcm_cache_reserve_guarded(c,chunk,request_id,0,0,out);}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_abort_reserved(djlink_audio_pcm_cache_t *c,djlink_audio_pcm_token_t t)
{
    djlink_audio_pcm_page_t *p=matching(c,t);
    if(!p) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(djlink_audio_pcm_cache_state(p)!=DJLINK_PCM_PAGE_RESERVED) return DJLINK_PCM_CACHE_BUSY;
    c->protection_dirty=true;
    c->catalog_dirty[t.page_id/32]|=1U<<(t.page_id%32);
    p->state_pins=DJLINK_PCM_PAGE_FREE;p->valid_frames=p->protect_mask=0;return DJLINK_PCM_CACHE_OK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_reserved_buffer(djlink_audio_pcm_cache_t *c,
    djlink_audio_pcm_token_t t,int16_t **pcm,uint32_t *frames)
{
    if(pcm) *pcm=NULL;
    if(frames) *frames=0;
    if(!pcm || !frames) return DJLINK_PCM_CACHE_BAD_TOKEN;
    djlink_audio_pcm_page_t *p=matching(c,t);
    if(!p) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(djlink_audio_pcm_cache_state(p)!=DJLINK_PCM_PAGE_RESERVED) return DJLINK_PCM_CACHE_BUSY;
    *pcm=pcm_for(c,t.page_id);*frames=expected(c,p->chunk);return DJLINK_PCM_CACHE_OK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_publish_reserved(djlink_audio_pcm_cache_t *c,
    djlink_audio_pcm_token_t t,uint32_t frames)
{
    djlink_audio_pcm_page_t *p=matching(c,t);
    if(!p) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(djlink_audio_pcm_cache_state(p)!=DJLINK_PCM_PAGE_RESERVED) return DJLINK_PCM_CACHE_BUSY;
    if(!frames || frames!=expected(c,p->chunk)) return DJLINK_PCM_CACHE_FAULT;
    c->protection_dirty=true;
    c->catalog_dirty[t.page_id/32]|=1U<<(t.page_id%32);
    p->valid_frames=frames;p->state_pins=DJLINK_PCM_PAGE_READY;touch(c,t.page_id);return DJLINK_PCM_CACHE_OK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_loan_reserved(djlink_audio_pcm_cache_t *c,
    djlink_audio_pcm_token_t t)
{
    djlink_audio_pcm_page_t *p=matching(c,t);
    if(!p) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(djlink_audio_pcm_cache_state(p)!=DJLINK_PCM_PAGE_RESERVED) return DJLINK_PCM_CACHE_BUSY;
    c->protection_dirty=true;
    c->catalog_dirty[t.page_id/32]|=1U<<(t.page_id%32);
    p->state_pins=DJLINK_PCM_PAGE_LOANED;return DJLINK_PCM_CACHE_OK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_complete_loan(djlink_audio_pcm_cache_t *c,
    djlink_audio_pcm_token_t t,bool success,uint32_t frames,bool keep_protection)
{
    djlink_audio_pcm_page_t *p=matching(c,t);
    if(!p) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(djlink_audio_pcm_cache_state(p)!=DJLINK_PCM_PAGE_LOANED) return DJLINK_PCM_CACHE_BAD_TOKEN;
    c->protection_dirty=true;
    c->catalog_dirty[t.page_id/32]|=1U<<(t.page_id%32);
    bool malformed=success && (!frames || frames!=expected(c,p->chunk));
    if(success && !malformed) {
        p->valid_frames=frames;p->state_pins=DJLINK_PCM_PAGE_READY;
        if(!keep_protection) p->protect_mask=0;
        touch(c,t.page_id);
    } else {p->state_pins=DJLINK_PCM_PAGE_FREE;p->valid_frames=p->protect_mask=0;}
    return malformed?DJLINK_PCM_CACHE_FAULT:DJLINK_PCM_CACHE_OK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_pin(djlink_audio_pcm_cache_t *c,
    uint32_t frame,int direction,uint32_t maximum,djlink_audio_pcm_span_t *span)
{
    if(span) memset(span,0,sizeof(*span));
    if(!c || !span) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(!maximum || (direction!=1 && direction!=-1)) return DJLINK_PCM_CACHE_LIMIT;
    if(frame>=c->duration) return DJLINK_PCM_CACHE_MISS;
    int available=-1;
    for(unsigned j=0;j<DJLINK_PCM_CACHE_PINS;j++) if(!c->pins[j].id) {available=(int)j;break;}
    for(uint32_t i=0;i<c->page_count;i++) {
        djlink_audio_pcm_page_t *p=&c->pages[i];
        if(p->epoch!=c->epoch || p->chunk!=frame/DJLINK_PCM_CACHE_FRAMES || djlink_audio_pcm_cache_state(p)!=DJLINK_PCM_PAGE_READY) continue;
        if(available<0 || c->next_pin_id>=UINT32_MAX-1) return DJLINK_PCM_CACHE_LIMIT;
        uint32_t offset=frame%DJLINK_PCM_CACHE_FRAMES;
        if(offset>=p->valid_frames) return DJLINK_PCM_CACHE_MISS;
        uint32_t count=direction>0?p->valid_frames-offset:offset+1;
        if(count>maximum) count=maximum;
        djlink_audio_pcm_pin_token_t pin={token_for(c,i),++c->next_pin_id};
        c->pins[available]=pin;p->state_pins+=256;touch(c,i);
        *span=(djlink_audio_pcm_span_t){pcm_for(c,i)+(size_t)offset*2,count,direction,pin};return DJLINK_PCM_CACHE_OK;
    }
    return DJLINK_PCM_CACHE_MISS;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_unpin(djlink_audio_pcm_cache_t *c,djlink_audio_pcm_pin_token_t t)
{
    if(!c || !id_valid(t.id)) return DJLINK_PCM_CACHE_BAD_TOKEN;
    for(unsigned i=0;i<DJLINK_PCM_CACHE_PINS;i++) if(c->pins[i].id==t.id && equal(c->pins[i].page,t.page)) {
        djlink_audio_pcm_page_t *p=matching(c,t.page);
        if(!p || djlink_audio_pcm_cache_state(p)!=DJLINK_PCM_PAGE_READY || !djlink_audio_pcm_cache_pin_count(p)) return DJLINK_PCM_CACHE_FAULT;
        p->state_pins-=256;memset(&c->pins[i],0,sizeof(c->pins[i]));return DJLINK_PCM_CACHE_OK;
    }
    return DJLINK_PCM_CACHE_BAD_TOKEN;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_protect(djlink_audio_pcm_cache_t *c,
    const djlink_audio_pcm_hint_t *hints,uint32_t count)
{
    if(!c || (!hints && count)) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(count>DJLINK_PCM_CACHE_HINTS) return DJLINK_PCM_CACHE_LIMIT;
    for(uint32_t j=0;j<count;j++) {
        const djlink_audio_pcm_hint_t *h=&hints[j];
        if(h->epoch!=c->epoch || !id_valid(h->interest_revision) || (j && h->interest_revision!=hints[0].interest_revision)) return DJLINK_PCM_CACHE_STALE;
        if(!h->chunk_count || (uint64_t)h->first_chunk+h->chunk_count>((uint64_t)c->duration+DJLINK_PCM_CACHE_FRAMES-1)/DJLINK_PCM_CACHE_FRAMES ||
            (h->direction!=1 && h->direction!=-1) || (h->priority!=DJLINK_PCM_PROTECT_CUE && h->priority!=DJLINK_PCM_PROTECT_ACTIVE)) return DJLINK_PCM_CACHE_LIMIT;
    }
    uint8_t masks[DJLINK_PCM_CACHE_PAGES]={0};unsigned active=0,cues=0;
    for(uint32_t i=0;i<c->page_count;i++) {
        djlink_audio_pcm_page_t *p=&c->pages[i];
        if(djlink_audio_pcm_cache_state(p)==DJLINK_PCM_PAGE_FREE || p->epoch!=c->epoch) continue;
        for(uint32_t j=0;j<count;j++) if(p->chunk>=hints[j].first_chunk && (uint64_t)p->chunk<(uint64_t)hints[j].first_chunk+hints[j].chunk_count) masks[i]|=(uint8_t)hints[j].priority;
        if(masks[i]&DJLINK_PCM_PROTECT_ACTIVE) ++active;
        if(masks[i]&DJLINK_PCM_PROTECT_CUE) ++cues;
    }
    if(active>24 || cues>32) return DJLINK_PCM_CACHE_LIMIT;
    c->protection_dirty=true;
    for(uint32_t i=0;i<c->page_count;i++) c->pages[i].protect_mask=masks[i];
    return DJLINK_PCM_CACHE_OK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_rebind(djlink_audio_pcm_cache_t *c,uint32_t epoch,uint32_t duration)
{
    if(!c) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(!id_valid(epoch) || c->epoch>=UINT32_MAX-1 || epoch!=c->epoch+1 || !duration_valid(duration)) return DJLINK_PCM_CACHE_LIMIT;
    for(uint32_t i=0;i<c->page_count;i++) if((djlink_audio_pcm_cache_state(&c->pages[i])!=DJLINK_PCM_PAGE_FREE &&
        djlink_audio_pcm_cache_state(&c->pages[i])!=DJLINK_PCM_PAGE_READY) || djlink_audio_pcm_cache_pin_count(&c->pages[i])) return DJLINK_PCM_CACHE_BUSY;
    for(unsigned j=0;j<DJLINK_PCM_CACHE_PINS;j++) if(c->pins[j].id) return DJLINK_PCM_CACHE_BUSY;
    c->protection_dirty=true;
    for(unsigned i=0;i<3;i++) c->catalog_dirty[i]=UINT32_MAX;
    c->epoch=epoch;c->duration=duration;c->last_request_id=0;
    for(uint32_t i=0;i<c->page_count;i++) {
        uint32_t lease=c->pages[i].lease;
        c->pages[i]=(djlink_audio_pcm_page_t){.epoch=epoch,.lease=lease,.lru_rank=i};
    }
    return DJLINK_PCM_CACHE_OK;
}

/* Index snapshots are owned by the same Audio task as descriptors. State FREE
 * is encoded as zero; all legal chunks fit in 19 bits (uint32 frame duration). */
static uint32_t catalog_lower(const djlink_audio_pcm_cache_t *c,uint32_t chunk)
{
    uint32_t lo=0,hi=c->catalog_count;
    while(lo<hi) {uint32_t mid=lo+(hi-lo)/2;
        if(c->catalog_slots[c->catalog_order[mid]]/4<chunk) lo=mid+1;else hi=mid;}
    return lo;
}
static void catalog_bit(djlink_audio_pcm_cache_t *c,uint32_t packed,bool insert)
{
    uint32_t chunk=packed/4,state=packed%4;
    if(!state || chunk<c->catalog_base || chunk-c->catalog_base>=c->catalog_length) return;
    uint32_t bit=1U<<(chunk-c->catalog_base);
    c->catalog_ready&=~bit;c->catalog_occupied&=~bit;
    if(insert) {c->catalog_occupied|=bit;if(state==DJLINK_PCM_PAGE_READY) c->catalog_ready|=bit;}
}
void djlink_audio_pcm_cache_catalog_sync(djlink_audio_pcm_cache_t *c)
{
restart:
    if(c->catalog_epoch!=c->epoch) {
        c->catalog_count=c->catalog_length=c->catalog_ready=c->catalog_occupied=0;
        memset(c->catalog_slots,0,sizeof(c->catalog_slots));
        for(unsigned w=0;w<3;w++) c->catalog_dirty[w]=UINT32_MAX;
        c->catalog_epoch=c->epoch;++c->catalog_rebuilds;
    }
    /* Remove every old entry first: another dirty slot may now own its chunk. */
    for(unsigned phase=0;phase<2;phase++) for(unsigned w=0;w<3;w++) {
        uint32_t bits=c->catalog_dirty[w];
        while(bits) {
            unsigned b=0;while(!(bits&(1U<<b))) ++b;
            bits&=~(1U<<b);uint32_t slot=w*32+b;
            if(slot>=c->page_count) continue;
            if(!phase) {
                uint32_t old=c->catalog_slots[slot];catalog_bit(c,old,false);
                if(old%4) {
                    uint32_t at=catalog_lower(c,old/4);
                    if(at>=c->catalog_count || c->catalog_order[at]!=slot) {
                        c->catalog_epoch=0;goto restart; /* Clear snapshots before one bounded rebuild. */
                    }
                    memmove(c->catalog_order+at,c->catalog_order+at+1,c->catalog_count-at-1);
                    --c->catalog_count;
                }
                c->catalog_slots[slot]=0;
            } else {
                const djlink_audio_pcm_page_t *page=&c->pages[slot];++c->catalog_reads;
                uint32_t state=page->epoch==c->epoch?djlink_audio_pcm_cache_state(page):0;
                uint32_t packed=state?page->chunk*4+state:0;
                c->catalog_slots[slot]=packed;
                if(state) {
                    uint32_t at=catalog_lower(c,page->chunk);
                    memmove(c->catalog_order+at+1,c->catalog_order+at,c->catalog_count-at);
                    c->catalog_order[at]=(uint8_t)slot;++c->catalog_count;
                    catalog_bit(c,packed,true);
                }
            }
        }
    }
    memset(c->catalog_dirty,0,sizeof(c->catalog_dirty));
}
void djlink_audio_pcm_cache_catalog_range(djlink_audio_pcm_cache_t *c,
    uint32_t first,uint32_t count,uint32_t *ready,uint32_t *occupied)
{
    *ready=*occupied=0;++c->catalog_queries;
    uint32_t at=catalog_lower(c,first);
    for(;at<c->catalog_count;at++) {
        uint32_t packed=c->catalog_slots[c->catalog_order[at]],offset=packed/4-first;
        if(offset>=count || offset>=32) break;
        *occupied|=1U<<offset;if(packed%4==DJLINK_PCM_PAGE_READY) *ready|=1U<<offset;
    }
}
void djlink_audio_pcm_cache_catalog_main(djlink_audio_pcm_cache_t *c,
    uint32_t first,uint32_t count,uint32_t *ready,uint32_t *occupied)
{
    if(first==c->catalog_base && count==c->catalog_length) {
        *ready=c->catalog_ready;*occupied=c->catalog_occupied;return;
    }
    uint32_t old_first=c->catalog_base,old_count=c->catalog_length;
    uint32_t r=0,o=0;
    for(uint32_t i=0;i<count && i<32;i++) {
        uint32_t chunk=first+i,bit=1U<<i;
        if(chunk>=old_first && chunk-old_first<old_count) {
            uint32_t old_bit=1U<<(chunk-old_first);
            if(c->catalog_ready&old_bit) r|=bit;
            if(c->catalog_occupied&old_bit) o|=bit;
        } else {
            uint32_t one_r,one_o;
            djlink_audio_pcm_cache_catalog_range(c,chunk,1,&one_r,&one_o);
            if(one_r) r|=bit;
            if(one_o) o|=bit;
        }
    }
    c->catalog_base=first;c->catalog_length=count;
    c->catalog_ready=*ready=r;c->catalog_occupied=*occupied=o;
}
