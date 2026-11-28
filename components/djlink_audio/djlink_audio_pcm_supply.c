#include "djlink_audio_pcm_supply.h"
#include "djlink_audio_pcm_cache_internal.h"
#include <stddef.h>
#include <string.h>

_Static_assert(sizeof(unsigned)==4 && sizeof(atomic_uint)==4,"32-bit FIFO counters");
_Static_assert(ATOMIC_INT_LOCK_FREE==2,"PCM supply requires lock-free counters");
_Static_assert(sizeof(djlink_audio_pcm_request_t)==32,"PCM request budget");
_Static_assert(sizeof(djlink_audio_pcm_completion_t)==32,"PCM completion budget");
_Static_assert(sizeof(djlink_audio_pcm_supply_t)<=1024+128+768,"PCM transport/worker budget");

static bool id_valid(uint32_t n) {return n && n<UINT32_MAX;}
static void fault(djlink_audio_pcm_supply_t *s) {atomic_store_explicit(&s->protocol_fault,1,memory_order_relaxed);}
static void fifo_init(djlink_audio_pcm_supply_fifo_t *q)
{atomic_init(&q->write,0);atomic_init(&q->read,0);}
/* Producer and consumer access only their own index relaxed; the opposite
 * acquire pairs with publication/release of the payload slot. */
static bool space(djlink_audio_pcm_supply_fifo_t *q,uint32_t *index,bool *corrupt)
{
    uint32_t w=atomic_load_explicit(&q->write,memory_order_relaxed);
    uint32_t r=atomic_load_explicit(&q->read,memory_order_acquire);
    *index=w;*corrupt=(uint32_t)(w-r)>DJLINK_PCM_SUPPLY_CAPACITY;
    return (uint32_t)(w-r)<DJLINK_PCM_SUPPLY_CAPACITY;
}
static void push(djlink_audio_pcm_supply_fifo_t *q,uint32_t index,const void *message)
{
    memcpy(q->slots[index%DJLINK_PCM_SUPPLY_CAPACITY],message,32);
    atomic_store_explicit(&q->write,index+1,memory_order_release);
}
static int pop(djlink_audio_pcm_supply_fifo_t *q,void *message)
{
    uint32_t r=atomic_load_explicit(&q->read,memory_order_relaxed);
    uint32_t w=atomic_load_explicit(&q->write,memory_order_acquire);
    if((uint32_t)(w-r)>DJLINK_PCM_SUPPLY_CAPACITY) return -1;
    if((uint32_t)(w-r)==0) return 0;
    memcpy(message,q->slots[r%DJLINK_PCM_SUPPLY_CAPACITY],32);
    atomic_store_explicit(&q->read,r+1,memory_order_release);return true;
}
static bool empty(const djlink_audio_pcm_supply_fifo_t *q)
{return atomic_load_explicit(&q->read,memory_order_acquire)==atomic_load_explicit(&q->write,memory_order_acquire);}
static bool compatible(const djlink_audio_pcm_cache_t *c,const djlink_audio_pcm_supply_t *s)
{
    if(!c || !s || c->epoch!=s->epoch || c->duration!=s->duration || c->page_count!=s->page_count) return false;
    for(unsigned i=0;i<3;i++) if(c->bindings[i].pcm!=s->bindings[i].pcm || c->bindings[i].pages!=s->bindings[i].pages) return false;
    return true;
}
bool djlink_audio_pcm_supply_init(djlink_audio_pcm_supply_t *s,const djlink_audio_pcm_cache_t *c,uint32_t interest)
{
    if(!s || !c || !id_valid(interest) || !id_valid(c->epoch) || c->duration<2 ||
        c->duration==UINT32_MAX || !c->page_count || c->page_count>DJLINK_PCM_CACHE_PAGES) return false;
    for(uint32_t i=0;i<c->page_count;i++) if(djlink_audio_pcm_cache_state(&c->pages[i])==DJLINK_PCM_PAGE_RESERVED ||
        djlink_audio_pcm_cache_state(&c->pages[i])==DJLINK_PCM_PAGE_LOANED || djlink_audio_pcm_cache_pin_count(&c->pages[i])) return false;
    memset(s,0,sizeof(*s));memcpy(s->bindings,c->bindings,sizeof(s->bindings));
    s->epoch=c->epoch;s->duration=c->duration;s->page_count=c->page_count;
    fifo_init(&s->requests);fifo_init(&s->completions);
    atomic_init(&s->interest_revision,interest);atomic_init(&s->quiesced,0);
    atomic_init(&s->stop_requested,0);atomic_init(&s->stop_ack,0);atomic_init(&s->protocol_fault,0);
    return true;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_supply_set_interest(djlink_audio_pcm_supply_t *s,uint32_t interest)
{
    if(!s) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(!id_valid(interest)) return DJLINK_PCM_CACHE_LIMIT;
    if(atomic_load_explicit(&s->quiesced,memory_order_acquire)) return DJLINK_PCM_CACHE_BUSY;
    if(interest<atomic_load_explicit(&s->interest_revision,memory_order_relaxed)) return DJLINK_PCM_CACHE_STALE;
    atomic_store_explicit(&s->interest_revision,interest,memory_order_release);return DJLINK_PCM_CACHE_OK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_submit(djlink_audio_pcm_cache_t *c,
    djlink_audio_pcm_supply_t *s,djlink_audio_pcm_token_t t,uint32_t interest,uint32_t batch,uint32_t flags)
{
    if(!compatible(c,s)) return DJLINK_PCM_CACHE_STALE;
    if(atomic_load_explicit(&s->protocol_fault,memory_order_relaxed)) return DJLINK_PCM_CACHE_FAULT;
    if(atomic_load_explicit(&s->quiesced,memory_order_acquire)) return DJLINK_PCM_CACHE_BUSY;
    if(!id_valid(interest) || !id_valid(batch) || flags) return DJLINK_PCM_CACHE_LIMIT;
    if(interest!=atomic_load_explicit(&s->interest_revision,memory_order_relaxed)) return DJLINK_PCM_CACHE_STALE;
    int16_t *pcm;uint32_t frames;
    djlink_audio_pcm_cache_result_t result=djlink_audio_pcm_cache_reserved_buffer(c,t,&pcm,&frames);
    if(result!=DJLINK_PCM_CACHE_OK) return result;
    uint32_t index;bool corrupt;
    if(!space(&s->requests,&index,&corrupt)) {
        if(corrupt) {fault(s);return DJLINK_PCM_CACHE_FAULT;}
        return DJLINK_PCM_CACHE_FULL;
    }
    if(s->outstanding>=DJLINK_PCM_SUPPLY_CAPACITY) return DJLINK_PCM_CACHE_FULL;
    djlink_audio_pcm_request_t request={t.epoch,t.lease,t.request_id,t.page_id,c->pages[t.page_id].chunk,interest,batch,flags};
    result=djlink_audio_pcm_cache_loan_reserved(c,t);
    if(result!=DJLINK_PCM_CACHE_OK) return result;
    ++s->outstanding;push(&s->requests,index,&request);return DJLINK_PCM_CACHE_OK;
}
static djlink_audio_pcm_cache_result_t collect_results(djlink_audio_pcm_cache_t *c,
    djlink_audio_pcm_supply_t *s,uint32_t limit,uint32_t *collected,djlink_audio_pcm_completion_t *results)
{
    if(collected) *collected=0;
    if(!compatible(c,s)) return DJLINK_PCM_CACHE_STALE;
    if(!collected || !limit || limit>4) return DJLINK_PCM_CACHE_LIMIT;
    djlink_audio_pcm_completion_t message;
    while(*collected<limit) {
        int received=pop(&s->completions,&message);
        if(received<=0) {if(received<0) fault(s);break;}
        if(results) results[*collected]=message;
        ++*collected;
        djlink_audio_pcm_token_t token={message.epoch,message.lease,message.request_id,message.page_id};
        bool legal=message.result<=DJLINK_PCM_SUPPLY_PROTOCOL_ERROR && id_valid(message.interest_revision);
        bool ok=legal && message.result==DJLINK_PCM_SUPPLY_OK;
        bool keep=message.interest_revision==atomic_load_explicit(&s->interest_revision,memory_order_relaxed);
        djlink_audio_pcm_cache_result_t result=djlink_audio_pcm_cache_complete_loan(c,token,ok,message.valid_frames,keep);
        if(result==DJLINK_PCM_CACHE_OK || result==DJLINK_PCM_CACHE_FAULT) {
            if(s->outstanding) --s->outstanding;else fault(s);
        }
        if(result!=DJLINK_PCM_CACHE_OK || !legal || message.result==DJLINK_PCM_SUPPLY_PROTOCOL_ERROR) fault(s);
    }
    return atomic_load_explicit(&s->protocol_fault,memory_order_relaxed)?DJLINK_PCM_CACHE_FAULT:DJLINK_PCM_CACHE_OK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_collect(djlink_audio_pcm_cache_t *c,
    djlink_audio_pcm_supply_t *s,uint32_t limit,uint32_t *collected)
{return collect_results(c,s,limit,collected,NULL);}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_collect_results(djlink_audio_pcm_cache_t *c,
    djlink_audio_pcm_supply_t *s,uint32_t limit,uint32_t *collected,djlink_audio_pcm_completion_t results[4])
{
    if(!results) {if(collected) *collected=0;return DJLINK_PCM_CACHE_BAD_TOKEN;}
    return collect_results(c,s,limit,collected,results);
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_supply_quiesce(const djlink_audio_pcm_cache_t *c,djlink_audio_pcm_supply_t *s)
{
    if(!compatible(c,s)) return DJLINK_PCM_CACHE_STALE;
    for(uint32_t i=0;i<c->page_count;i++) if(djlink_audio_pcm_cache_state(&c->pages[i])==DJLINK_PCM_PAGE_RESERVED ||
        djlink_audio_pcm_cache_pin_count(&c->pages[i])) return DJLINK_PCM_CACHE_BUSY;
    atomic_store_explicit(&s->quiesced,1,memory_order_release);return DJLINK_PCM_CACHE_OK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_supply_request_stop(djlink_audio_pcm_supply_t *s,uint32_t id)
{
    if(!s) return DJLINK_PCM_CACHE_BAD_TOKEN;
    if(!id_valid(id)) return DJLINK_PCM_CACHE_LIMIT;
    if(!atomic_load_explicit(&s->quiesced,memory_order_acquire)) return DJLINK_PCM_CACHE_BUSY;
    uint32_t old=atomic_load_explicit(&s->stop_requested,memory_order_relaxed);
    if(old && old!=id) return DJLINK_PCM_CACHE_BUSY;
    atomic_store_explicit(&s->stop_requested,id,memory_order_release);return DJLINK_PCM_CACHE_OK;
}
bool djlink_audio_pcm_supply_stopped(const djlink_audio_pcm_supply_t *s,uint32_t id)
{return s && id_valid(id) && atomic_load_explicit(&s->stop_ack,memory_order_acquire)==id;}
static bool cancelled(const djlink_audio_pcm_supply_t *s)
{return atomic_load_explicit(&s->stop_requested,memory_order_acquire) ||
    s->current.interest_revision!=atomic_load_explicit(&s->interest_revision,memory_order_acquire);}
static void returning(djlink_audio_pcm_supply_t *s,uint32_t result)
{
    const djlink_audio_pcm_request_t *r=&s->current;
    s->returning=(djlink_audio_pcm_completion_t){r->epoch,r->lease,r->request_id,r->page_id,
        result,result==DJLINK_PCM_SUPPLY_OK?s->count:0,s->next_frame,r->interest_revision};
    s->phase=DJLINK_PCM_WORKER_RETURN;
}
static int16_t *destination(const djlink_audio_pcm_supply_t *s)
{
    uint32_t page=s->current.page_id;
    for(unsigned b=0;b<3;b++) {
        if(page<s->bindings[b].pages) return s->bindings[b].pcm+(size_t)page*DJLINK_PCM_CACHE_FRAMES*2+(size_t)s->copied*2;
        page-=s->bindings[b].pages;
    }
    return NULL;
}
int djlink_audio_pcm_supply_step(djlink_audio_pcm_supply_t *s,const djlink_audio_pcm_source_ops_t *ops,uint32_t quantum)
{
    if(!s || !ops || !ops->prepare || !ops->copy || !ops->close || !quantum || quantum>DJLINK_PCM_SUPPLY_QUANTUM) return DJLINK_PCM_SUPPLY_FAULT;
    if(atomic_load_explicit(&s->stop_ack,memory_order_relaxed)) return DJLINK_PCM_SUPPLY_STOPPED;
    if(s->phase==DJLINK_PCM_WORKER_RETURN) {
        uint32_t index;bool corrupt;
        if(!space(&s->completions,&index,&corrupt)) {
            if(corrupt) {fault(s);return DJLINK_PCM_SUPPLY_FAULT;}
            return DJLINK_PCM_SUPPLY_BLOCKED;
        }
        push(&s->completions,index,&s->returning);s->phase=DJLINK_PCM_WORKER_IDLE;
        return DJLINK_PCM_SUPPLY_RETURNED;
    }
    if(s->phase!=DJLINK_PCM_WORKER_IDLE && cancelled(s)) {
        returning(s,DJLINK_PCM_SUPPLY_CANCELLED);return DJLINK_PCM_SUPPLY_WORK;
    }
    if(s->phase==DJLINK_PCM_WORKER_IDLE) {
        int received=pop(&s->requests,&s->current);
        if(received<0) {fault(s);return DJLINK_PCM_SUPPLY_FAULT;}
        if(!received) {
            uint32_t stop=atomic_load_explicit(&s->stop_requested,memory_order_acquire);
            if(!stop) return DJLINK_PCM_SUPPLY_IDLE;
            /* The first empty observation may precede the last enqueue and
             * QUIESCE. Acquiring stop orders that enqueue; recheck afterwards
             * before closing or ACKing, otherwise that last token is stranded. */
            received=pop(&s->requests,&s->current);
            if(received<0) {fault(s);return DJLINK_PCM_SUPPLY_FAULT;}
            if(!received) {
                if(!s->stop_closed) {
                    s->position_valid=false;
                    if(!ops->close(ops->context)) return DJLINK_PCM_SUPPLY_CLOSE_FAILED;
                    s->opened=false;s->stop_closed=true;return DJLINK_PCM_SUPPLY_WORK;
                }
                atomic_store_explicit(&s->stop_ack,stop,memory_order_release);return DJLINK_PCM_SUPPLY_STOPPED;
            }
        }
        uint64_t first=(uint64_t)s->current.chunk*DJLINK_PCM_CACHE_FRAMES;
        s->copied=0;s->count=0;
        if(s->current.epoch!=s->epoch || !id_valid(s->current.lease) || !id_valid(s->current.request_id) ||
            s->current.page_id>=s->page_count || first>=s->duration || s->current.flags ||
            !id_valid(s->current.interest_revision) || !id_valid(s->current.batch_id)) {
            returning(s,DJLINK_PCM_SUPPLY_PROTOCOL_ERROR);return DJLINK_PCM_SUPPLY_WORK;
        }
        uint32_t left=s->duration-(uint32_t)first;
        s->count=left<DJLINK_PCM_CACHE_FRAMES?left:DJLINK_PCM_CACHE_FRAMES;
        if(cancelled(s)) returning(s,DJLINK_PCM_SUPPLY_CANCELLED);
        else s->phase=s->opened && s->position_valid && s->next_frame==first?DJLINK_PCM_WORKER_COPY:DJLINK_PCM_WORKER_PREPARE;
        return DJLINK_PCM_SUPPLY_WORK;
    }
    if(s->phase==DJLINK_PCM_WORKER_PREPARE) {
        if(s->opened) {
            s->position_valid=false;
            if(!ops->close(ops->context)) return DJLINK_PCM_SUPPLY_CLOSE_FAILED;
            s->opened=false;return DJLINK_PCM_SUPPLY_WORK;
        }
        s->opened=true;s->position_valid=false;
        uint32_t result=ops->prepare(ops->context,s->current.chunk*DJLINK_PCM_CACHE_FRAMES);
        if(result==DJLINK_PCM_SUPPLY_OK) {
            s->next_frame=s->current.chunk*DJLINK_PCM_CACHE_FRAMES;s->position_valid=true;s->phase=DJLINK_PCM_WORKER_COPY;
            if(cancelled(s)) returning(s,DJLINK_PCM_SUPPLY_CANCELLED);
        } else returning(s,result<=DJLINK_PCM_SUPPLY_PROTOCOL_ERROR?result:DJLINK_PCM_SUPPLY_PROTOCOL_ERROR);
        return DJLINK_PCM_SUPPLY_WORK;
    }
    if(s->phase!=DJLINK_PCM_WORKER_COPY) {fault(s);return DJLINK_PCM_SUPPLY_FAULT;}
    uint32_t count=s->count-s->copied;
    if(count>quantum) count=quantum;
    uint32_t result=ops->copy(ops->context,destination(s),count);
    if(result!=DJLINK_PCM_SUPPLY_OK) {
        s->position_valid=false;
        returning(s,result<=DJLINK_PCM_SUPPLY_PROTOCOL_ERROR?result:DJLINK_PCM_SUPPLY_PROTOCOL_ERROR);
    } else {
        s->copied+=count;s->next_frame+=count;
        if(cancelled(s)) returning(s,DJLINK_PCM_SUPPLY_CANCELLED);
        else if(s->copied==s->count) returning(s,DJLINK_PCM_SUPPLY_OK);
    }
    return DJLINK_PCM_SUPPLY_WORK;
}
djlink_audio_pcm_cache_result_t djlink_audio_pcm_cache_retire(djlink_audio_pcm_cache_t *c,
    djlink_audio_pcm_supply_t *s,uint32_t epoch)
{
    if(!compatible(c,s)) return DJLINK_PCM_CACHE_STALE;
    uint32_t stop=atomic_load_explicit(&s->stop_requested,memory_order_acquire);
    if(!atomic_load_explicit(&s->quiesced,memory_order_acquire) || !djlink_audio_pcm_supply_stopped(s,stop) ||
        s->outstanding || !empty(&s->requests) || !empty(&s->completions)) return DJLINK_PCM_CACHE_BUSY;
    if(atomic_load_explicit(&s->protocol_fault,memory_order_relaxed)) return DJLINK_PCM_CACHE_FAULT;
    return djlink_audio_pcm_cache_rebind(c,epoch,c->duration);
}
