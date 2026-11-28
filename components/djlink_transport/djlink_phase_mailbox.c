#include "djlink_phase_mailbox.h"
#include <limits.h>

_Static_assert(ATOMIC_INT_LOCK_FREE==2,"Phase mailbox requires lock-free unsigned atomics");
_Static_assert(UINT_MAX==UINT32_MAX,"Phase mailbox requires 32-bit unsigned");
_Static_assert(sizeof(djlink_phase_mailbox_t)<=512,"Phase mailbox fixed storage budget");
enum { FREE,WRITING,READY,READING };
#define CLOSED 0x80000000u
#define CLAIM 1u
void djlink_phase_mailbox_init(djlink_phase_mailbox_t *m)
{
    if(!m) return;
    atomic_init(&m->command_state,FREE);atomic_init(&m->result_state,FREE);atomic_init(&m->gate,2);
    m->committing=false;
    m->command_detail=m->result_detail=m->active_detail=(djlink_phase_detail_t){0};
}
bool djlink_phase_mailbox_send(djlink_phase_mailbox_t *m,const djlink_sync_v3_t *f)
{return djlink_phase_mailbox_send_detail(m,f,NULL);}
bool djlink_phase_mailbox_send_detail(djlink_phase_mailbox_t *m,const djlink_sync_v3_t *f,const djlink_phase_detail_t *detail)
{
    if(!m || !f || f->kind!=DJLINK_V3_PHASE || !djlink_sync_v3_valid(f)) return false;
    unsigned gate=atomic_load_explicit(&m->gate,memory_order_acquire),free=FREE;
    if((gate&CLOSED) || !atomic_compare_exchange_strong_explicit(&m->command_state,&free,WRITING,
        memory_order_acquire,memory_order_relaxed)) return false;
    m->command=*f;m->command_generation=gate>>1;
    m->command_detail=detail?*detail:(djlink_phase_detail_t){0};
    atomic_store_explicit(&m->command_state,READY,memory_order_release);return true;
}
bool djlink_phase_mailbox_cancel(djlink_phase_mailbox_t *m)
{
    if(!m) return false;
    unsigned gate=atomic_load_explicit(&m->gate,memory_order_acquire);
    if(gate&CLOSED) return false;
    if((gate>>1)>=DJLINK_PHASE_MAILBOX_GENERATIONS) {
        atomic_fetch_or_explicit(&m->gate,CLOSED,memory_order_acq_rel);return false;
    }
    atomic_fetch_add_explicit(&m->gate,2,memory_order_acq_rel);return true;
}
bool djlink_phase_mailbox_take(djlink_phase_mailbox_t *m,djlink_sync_v3_t *out,uint32_t *generation)
{djlink_phase_detail_t detail;return djlink_phase_mailbox_take_detail(m,out,generation,&detail);}
bool djlink_phase_mailbox_take_detail(djlink_phase_mailbox_t *m,djlink_sync_v3_t *out,uint32_t *generation,djlink_phase_detail_t *detail)
{
    if(!m || !out || !generation || !detail) return false;
    unsigned ready=READY;
    if(!atomic_compare_exchange_strong_explicit(&m->command_state,&ready,READING,
        memory_order_acquire,memory_order_relaxed)) return false;
    *out=m->command;*generation=m->command_generation;
    *detail=m->active_detail=m->command_detail;
    atomic_store_explicit(&m->command_state,FREE,memory_order_release);return true;
}
/* Reserve first, then inspect: the control consumer must never race payload reads. */
static bool reserve_result(djlink_phase_mailbox_t *m,uint32_t session,uint32_t capture,bool progress_only)
{
    unsigned state=FREE;
    if(atomic_compare_exchange_strong_explicit(&m->result_state,&state,WRITING,memory_order_acquire,memory_order_relaxed)) return true;
    state=READY;
    if(!atomic_compare_exchange_strong_explicit(&m->result_state,&state,WRITING,memory_order_acquire,memory_order_relaxed)) return false;
    if(m->result.session==session && m->result.context.request==capture &&
       (!progress_only || m->result.payload.result.state<DJLINK_V3_APPLIED)) return true;
    atomic_store_explicit(&m->result_state,READY,memory_order_release);return false;
}
bool djlink_phase_mailbox_discard(djlink_phase_mailbox_t *m,uint32_t session,uint32_t capture)
{
    if(!m || m->committing || !reserve_result(m,session,capture,false)) return false;
    atomic_store_explicit(&m->result_state,FREE,memory_order_release);return true;
}
bool djlink_phase_mailbox_begin_capture(djlink_phase_mailbox_t *m,uint32_t generation,uint32_t session,uint32_t capture)
{
    if(!m || !generation || generation>DJLINK_PHASE_MAILBOX_GENERATIONS || m->committing) return false;
    if(!reserve_result(m,session,capture,true)) return false;
    unsigned gate=generation<<1;
    if(!atomic_compare_exchange_strong_explicit(&m->gate,&gate,gate|CLAIM,
        memory_order_acq_rel,memory_order_acquire)) {
        atomic_store_explicit(&m->result_state,FREE,memory_order_release);return false;
    }
    m->committing=true;return true;
}
bool djlink_phase_mailbox_begin(djlink_phase_mailbox_t *m,uint32_t generation)
{return djlink_phase_mailbox_begin_capture(m,generation,0,0);}
bool djlink_phase_mailbox_current(const djlink_phase_mailbox_t *m,uint32_t generation)
{
    return m && generation && generation<=DJLINK_PHASE_MAILBOX_GENERATIONS &&
        (atomic_load_explicit(&m->gate,memory_order_acquire)&~CLAIM)==(generation<<1);
}
bool djlink_phase_mailbox_finish(djlink_phase_mailbox_t *m,const djlink_sync_v3_t *f)
{
    if(!m || !m->committing || !f || f->kind!=DJLINK_V3_RESULT || !djlink_sync_v3_valid(f)) return false;
    m->result=*f;m->result_detail=m->active_detail;
    atomic_store_explicit(&m->result_state,READY,memory_order_release);
    m->committing=false;atomic_fetch_and_explicit(&m->gate,~CLAIM,memory_order_release);return true;
}
void djlink_phase_mailbox_abort(djlink_phase_mailbox_t *m)
{
    if(!m || !m->committing) return;
    atomic_store_explicit(&m->result_state,FREE,memory_order_release);
    m->committing=false;atomic_fetch_and_explicit(&m->gate,~CLAIM,memory_order_release);
}
bool djlink_phase_mailbox_result(djlink_phase_mailbox_t *m,djlink_sync_v3_t *out)
{djlink_phase_detail_t detail;return djlink_phase_mailbox_result_detail(m,out,&detail);}
bool djlink_phase_mailbox_result_detail(djlink_phase_mailbox_t *m,djlink_sync_v3_t *out,djlink_phase_detail_t *detail)
{
    if(!m || !out || !detail) return false;
    unsigned ready=READY;
    if(!atomic_compare_exchange_strong_explicit(&m->result_state,&ready,READING,
        memory_order_acquire,memory_order_relaxed)) return false;
    *out=m->result;*detail=m->result_detail;atomic_store_explicit(&m->result_state,FREE,memory_order_release);return true;
}
bool djlink_phase_mailbox_report(djlink_phase_mailbox_t *m,const djlink_sync_v3_t *f,const djlink_phase_detail_t *d)
{
    if(!m || !f || !d || m->committing || f->kind!=DJLINK_V3_RESULT ||
       f->payload.result.state<DJLINK_V3_APPLIED || !djlink_sync_v3_valid(f)) return false;
    if(!reserve_result(m,f->session,f->context.request,true)) return false;
    m->result=*f;m->result_detail=*d;atomic_store_explicit(&m->result_state,READY,memory_order_release);return true;
}
