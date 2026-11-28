#include "djlink_recapture.h"
#include <string.h>
_Static_assert(sizeof(djlink_operation_event_t)==32,"operation event storage");
_Static_assert(sizeof(djlink_operation_journal_t)<=288,"retained journal budget");
_Static_assert(sizeof(djlink_recapture_t)<=256,"coordinator budget");
_Static_assert(sizeof(djlink_recapture_guard_t)<=192,"capture guard budget");
static bool id(uint32_t n) {return n && n<UINT32_MAX;}
bool djlink_operation_valid(const djlink_operation_event_t *e)
{
    return e && id(e->sequence) && id(e->parent) && id(e->epoch) && e->reason>=DJLINK_OP_SYNC &&
        e->reason<=DJLINK_OP_BEAT_JUMP && e->stage>=DJLINK_OP_BEGIN && e->stage<=DJLINK_OP_ABORT &&
        e->reference_us && e->reference_us<=INT64_MAX;
}
bool djlink_operation_equal(const djlink_operation_event_t *a,const djlink_operation_event_t *b)
{
    return a->sequence==b->sequence && a->parent==b->parent && a->epoch==b->epoch &&
        a->reason==b->reason && a->stage==b->stage && a->reference_us==b->reference_us && a->output_frame==b->output_frame;
}
bool djlink_operation_append(djlink_operation_journal_t *j,djlink_operation_event_t *e)
{
    if(!j || !e || j->gap || j->exhausted) return false;
    djlink_operation_event_t next=*e;next.sequence=j->current+1;
    if(j->current>=UINT32_MAX-1) {j->exhausted=j->gap=true;return false;}
    if(!djlink_operation_valid(&next)) return false;
    j->current=next.sequence;
    if(j->count==8) {j->gap=true;return false;}
    j->events[(j->head+j->count)%8]=next;j->count++;*e=next;return true;
}
bool djlink_operation_front(const djlink_operation_journal_t *j,djlink_operation_event_t *e)
{if(!j || !e || !j->count) return false;*e=j->events[j->head];return true;}
bool djlink_operation_ack(djlink_operation_journal_t *j,uint32_t seq)
{
    if(!j || seq>j->current || seq==UINT32_MAX) return false;
    if(seq<=j->acknowledged) return true;
    while(j->count && j->events[j->head].sequence<=seq) {j->head=(j->head+1)%8;j->count--;}
    j->acknowledged=seq;return true;
}
bool djlink_operation_baseline(djlink_operation_journal_t *j,uint32_t current,bool quiet,bool agreed)
{
    if(!j || j->exhausted || !quiet || !agreed || current!=j->current) return false;
    j->head=j->count=0;j->acknowledged=current;j->gap=false;return true;
}
bool djlink_capture_bind_equal(const djlink_capture_bind_t *a,const djlink_capture_bind_t *b)
{return a->sequence[0]==b->sequence[0] && a->sequence[1]==b->sequence[1] &&
    a->barrier[0]==b->barrier[0] && a->barrier[1]==b->barrier[1];}
void djlink_recapture_reset(djlink_recapture_t *s,uint32_t session)
{if(s) *s=(djlink_recapture_t){.session=session};}
void djlink_recapture_invalidate(djlink_recapture_t *s)
{
    if(!s) return;
    if(s->state==DJLINK_RECAP_PREPARING) s->cancel=true;
    s->pending=false;
    if(s->state!=DJLINK_RECAP_PREPARING)
        s->state=DJLINK_RECAP_WAIT;
}
static djlink_capture_bind_t current_bind(const djlink_recapture_t *s)
{
    return (djlink_capture_bind_t){.sequence={s->view[0].current,s->view[1].current},
        .barrier={s->view[0].barrier,s->view[1].barrier}};
}
static void barrier(djlink_recapture_t *s,int origin)
{
    djlink_recapture_invalidate(s);
    for(unsigned n=0;n<2;n++) {
        uint32_t cutoff=s->view[n].current>s->deck[n].seen?s->view[n].current:s->deck[n].seen;
        if((int)n==origin && s->view[n].barrier) cutoff=s->view[n].barrier;
        if(cutoff>s->deck[n].blocked) s->deck[n].blocked=cutoff;
    }
}
bool djlink_recapture_baseline(djlink_recapture_t *s,unsigned n,uint32_t seq,bool agreed)
{
    if(!s || n>1 || !agreed || seq==UINT32_MAX || seq!=s->view[n].current ||
       s->view[0].active || s->view[1].active || s->view[0].scratch || s->view[1].scratch) return false;
    uint32_t parent=s->deck[n].highest_parent;
    s->deck[n]=(djlink_operation_tracker_t){.seen=seq,.blocked=seq,.highest_parent=parent};
    s->view[n].gap=false;return true;
}
void djlink_recapture_view(djlink_recapture_t *s,unsigned n,djlink_operation_view_t v)
{
    if(!s || n>1 || v.current<s->view[n].current) return;
    if(v.current==UINT32_MAX || v.barrier>v.current || v.epoch==UINT32_MAX) v.gap=true;
    if(v.barrier<s->view[n].barrier) {v.barrier=s->view[n].barrier;v.gap=true;}
    bool hot=v.barrier>s->view[n].barrier;
    s->view[n]=v;
    if(v.gap) s->deck[n].gap=true;
    if(hot) barrier(s,(int)n);
    djlink_capture_bind_t b=current_bind(s);
    if(v.gap || ((v.active || v.scratch || !djlink_capture_bind_equal(&b,&s->bind)) &&
        (s->state==DJLINK_RECAP_PREPARING)))
        djlink_recapture_invalidate(s);
}
static bool permitted(unsigned reason)
{return reason==DJLINK_OP_PLAY || reason==DJLINK_OP_SCRATCH || reason==DJLINK_OP_SEEK || reason==DJLINK_OP_SYNC;}
bool djlink_recapture_event(djlink_recapture_t *s,unsigned n,const djlink_operation_event_t *e)
{
    if(!s || n>1 || !djlink_operation_valid(e)) return false;
    djlink_operation_tracker_t *t=&s->deck[n];
    if(e->sequence<t->seen) return true; /* Already consumed, never create rights. */
    if(e->sequence==t->seen) {
        if(!t->last.sequence) return true; /* Baseline consumed the old history. */
        if(djlink_operation_equal(e,&t->last)) return true;
        t->gap=true;djlink_recapture_invalidate(s);return false;
    }
    if(t->gap || e->sequence!=t->seen+1 || e->sequence>s->view[n].current ||
       (t->last.reference_us && e->reference_us<t->last.reference_us) ||
       (e->stage==DJLINK_OP_BEGIN && e->parent<=t->highest_parent)) {
        t->gap=true;djlink_recapture_invalidate(s);return false;
    }
    t->seen=e->sequence;t->last=*e;
    if(e->stage==DJLINK_OP_BEGIN) {
        t->highest_parent=e->parent;
        if(s->state==DJLINK_RECAP_PREPARING) djlink_recapture_invalidate(s);
        t->parent=e->parent;t->begin=e->sequence;t->reason=e->reason;
        if(e->reason==DJLINK_OP_SCRATCH) {t->scratch_parent=e->parent;t->scratch_begin=e->sequence;}
        if(e->reason==DJLINK_OP_HOTCUE || e->reason==DJLINK_OP_BEAT_JUMP || e->reason==DJLINK_OP_LOAD || e->reason==DJLINK_OP_ROLE ||
           e->reason==DJLINK_OP_PAUSE || e->reason==DJLINK_OP_ENGINE || e->reason==DJLINK_OP_OTHER)
            barrier(s,(e->reason==DJLINK_OP_HOTCUE || e->reason==DJLINK_OP_BEAT_JUMP)?(int)n:-1);
        return true;
    }
    bool scratch=e->reason==DJLINK_OP_SCRATCH && e->parent==t->scratch_parent;
    bool match=e->parent==t->parent && e->reason==t->reason;
    if(!scratch && !match) {t->gap=true;djlink_recapture_invalidate(s);return false;}
    uint32_t begin=scratch?t->scratch_begin:t->begin;
    if(scratch) t->scratch_parent=t->scratch_begin=0;
    if(match) t->parent=t->begin=t->reason=0;
    if(e->stage==DJLINK_OP_ABORT) {djlink_recapture_invalidate(s);return true;}
    if(permitted(e->reason) && begin>t->blocked) {
        s->pending=true;s->reason=e->reason;
        if(s->state!=DJLINK_RECAP_PREPARING)
            s->state=DJLINK_RECAP_WAIT;
    }
    return true;
}
void djlink_recapture_sync(djlink_recapture_t *s)
{if(s){djlink_recapture_invalidate(s);s->pending=true;s->reason=DJLINK_OP_SYNC;}}
bool djlink_recapture_step(djlink_recapture_t *s,uint64_t now,bool eligible,djlink_capture_grant_t *out)
{
    if(!s || !out || !id(s->session) || !now || now>INT64_MAX-3000000 || s->exhausted) return false;
    if(s->state==DJLINK_RECAP_PREPARING && now>s->deadline_us) {
        s->cancel=true;
    }
    if(!s->pending || (s->state==DJLINK_RECAP_PREPARING && !s->cancel) || !eligible) return false;
    for(unsigned n=0;n<2;n++) if(s->deck[n].gap || s->view[n].gap || s->view[n].active || s->view[n].scratch ||
        s->deck[n].parent || s->deck[n].scratch_parent || s->deck[n].seen!=s->view[n].current || !id(s->view[n].epoch)) return false;
    if(s->highest>=UINT32_MAX-1) {s->exhausted=true;return false;}
    s->id=++s->highest;s->bind=current_bind(s);s->deadline_us=now+3000000;
    s->pending=s->cancel=false;s->state=DJLINK_RECAP_PREPARING;s->result_state=0;
    *out=(djlink_capture_grant_t){s->id,s->reason,s->bind,s->deadline_us};return true;
}
bool djlink_recapture_result(djlink_recapture_t *s,uint32_t capture,uint32_t state)
{
    if(!s || capture!=s->id || !capture || state<DJLINK_V3_APPLIED || state>DJLINK_V3_FAILED) return false;
    if(s->result_state) return s->result_state==state;
    if(s->state==DJLINK_RECAP_RUNNING || s->state==DJLINK_RECAP_IDLE || s->state==DJLINK_RECAP_WAIT) return false;
    s->result_state=state;
    s->state=s->pending?DJLINK_RECAP_WAIT:(state==DJLINK_V3_APPLIED && !s->cancel)?DJLINK_RECAP_RUNNING:DJLINK_RECAP_IDLE;
    return true;
}
bool djlink_recapture_guard_open(djlink_recapture_guard_t *g,const djlink_capture_grant_t *r,
    uint32_t session,uint32_t generation,uint32_t token,uint32_t epoch)
{
    if(!g || !r || !id(r->id) || !permitted(r->reason) ||
       (g->session && g->session!=session) || r->id<=g->highest ||
       (g->highest && g->phase.state!=DJLINK_V3_APPLIED && g->phase.state!=DJLINK_V3_CANCELLED && g->phase.state!=DJLINK_V3_FAILED)) return false;
    djlink_phase_guard_t phase;
    if(!djlink_phase_guard_init(&phase,session,generation,token,epoch,r->deadline_us)) return false;
    g->phase=phase;g->bind=r->bind;g->session=session;g->highest=r->id;return true;
}
unsigned djlink_recapture_guard_receive(djlink_recapture_guard_t *g,const djlink_sync_v3_t *f,
    const djlink_capture_bind_t *bind,const djlink_capture_bind_t *latest,uint64_t now)
{
    if(!g || !f || !bind || !latest || f->context.request!=g->highest || f->context.apply!=g->highest ||
       !djlink_capture_bind_equal(bind,&g->bind)) return DJLINK_PHASE_REJECT;
    if(g->phase.state<DJLINK_V3_APPLIED && f->payload.phase.operation!=DJLINK_V3_CANCEL &&
       !djlink_capture_bind_equal(latest,&g->bind)) return DJLINK_PHASE_REJECT;
    unsigned r=djlink_phase_guard_receive(&g->phase,f,now);
    return r;
}
bool djlink_recapture_guard_commit(djlink_recapture_guard_t *g,const djlink_capture_bind_t *latest,
    uint32_t rev,uint32_t epoch,uint64_t now,uint64_t ref,uint32_t frame,uint32_t post)
{
    if(!g || !latest || !djlink_capture_bind_equal(latest,&g->bind)) return false;
    bool ok=djlink_phase_guard_commit(&g->phase,rev,epoch,now,ref,frame,post);
    return ok;
}
void djlink_recapture_guard_cancel(djlink_recapture_guard_t *g)
{if(g) djlink_phase_guard_cancel(&g->phase);}
