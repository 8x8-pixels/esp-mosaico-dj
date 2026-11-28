/* Single NimBLE owner for retained journal; clock owns capture state.
 * Shared values below use clock_context_lock, Audio uses its SPSC boundary. */
/* Journal writer: NimBLE. Clock only copies retained front and advances its
 * own ACK. Release requires both recipients, so neither can miss an event. */
static djlink_operation_journal_t local_operations;
static djlink_sync_v7_t operation_packet;
static uint32_t operation_session,operation_clock_ack,operation_peer_ack,operation_remote_ack;
static uint32_t operation_sent;
static uint32_t local_result_ack,local_revision_ack,local_state_ack;
static uint32_t remote_result_ack,remote_revision_ack,remote_state_ack;
static bool operation_baseline=true;
static djlink_recapture_t operation_capture;
static djlink_sync_v7_t operation_issued;
static unsigned operation_issued_master;
static uint32_t operation_capture_reason;
static void operation_refresh(void)
{
    static djlink_operation_event_t events[8];
    unsigned count=0;while(count<8 && djlink_audio_output_operation_event(&events[count])) count++;
    uint32_t parent=0;djlink_operation_view_t v=djlink_audio_output_operation_view(&parent);
    bool reset=false;
    portENTER_CRITICAL(&clock_context_lock);
    if(operation_session!=link.model.session) {
        operation_session=link.model.session;local_operations=(djlink_operation_journal_t){.current=v.current,.acknowledged=v.current};
        operation_clock_ack=operation_peer_ack=operation_sent=v.current;operation_remote_ack=0;
        operation_baseline=true;count=0;
        local_result_ack=local_revision_ack=local_state_ack=remote_result_ack=remote_revision_ack=remote_state_ack=0;
    }
    for(unsigned n=0;n<count;n++) if(events[n].sequence>local_operations.current) {
        if(events[n].sequence!=local_operations.current+1) local_operations.gap=true;
        else (void)djlink_operation_append(&local_operations,&events[n]);
    }
    if(v.gap || local_operations.gap) operation_baseline=true;
    bool quiet=!v.active && !(peer_deck.state_flags&(DJLINK_V7_ACTIVE|DJLINK_V7_SCRATCH));
    if(peer_v7 && quiet && (peer_deck.state_flags&DJLINK_V7_RESET)) {
        operation_remote_ack=peer_deck.current;
    }
    if(operation_baseline && peer_v7 && quiet && (peer_deck.state_flags&DJLINK_V7_RESET_ACK) && peer_deck.event_ack==v.current) {
        local_operations=(djlink_operation_journal_t){.current=v.current,.acknowledged=v.current};
        operation_clock_ack=operation_peer_ack=v.current;operation_baseline=false;reset=true;
    }
    if(peer_v7 && peer_deck.event_ack<=v.current && peer_deck.event_ack>operation_peer_ack)
        operation_peer_ack=peer_deck.event_ack;
    if(!central && peer_deck.event.sequence) {
        if(peer_deck.event.sequence==operation_remote_ack+1) operation_remote_ack++;
        else if(peer_deck.event.sequence>operation_remote_ack+1) {local_operations.gap=true;operation_baseline=true;}
    }
    uint32_t ack=central && operation_clock_ack<operation_peer_ack?operation_clock_ack:operation_peer_ack;
    (void)djlink_operation_ack(&local_operations,ack);
    operation_packet=(djlink_sync_v7_t){.current=v.current,.barrier=v.barrier,.epoch=v.epoch,
        .intent_token=v.intent_token,.intent_sequence=v.intent_sequence,.event_ack=operation_remote_ack,.result_ack=remote_result_ack,.revision_ack=remote_revision_ack,.state_ack=remote_state_ack};
    operation_packet.state_flags=(v.active?DJLINK_V7_ACTIVE:0)|(v.scratch?DJLINK_V7_SCRATCH:0)|
        ((v.gap||local_operations.gap)?DJLINK_V7_GAP:0)|(operation_baseline?DJLINK_V7_RESET:0)|
        ((peer_v7 && quiet && (peer_deck.state_flags&DJLINK_V7_RESET))?DJLINK_V7_RESET_ACK:0);
    (void)djlink_operation_front(&local_operations,&operation_packet.event);
    djlink_capture_bind_t latest={.sequence={peer_deck.current,v.current},.barrier={peer_deck.barrier,v.barrier}};
    portEXIT_CRITICAL(&clock_context_lock);
    if(reset) (void)djlink_audio_output_operation_reset(v.current);
    djlink_phase_driver_context(&phase_driver,&latest);
}
static bool operation_ack_valid(const djlink_sync_v7_t *f)
{
    bool valid;
    portENTER_CRITICAL(&clock_context_lock);
    if(operation_session!=f->base.deck.session) valid=f->event_ack==0;
    else valid=f->event_ack<=operation_peer_ack || f->event_ack<=operation_sent ||
        (operation_baseline && (f->state_flags&DJLINK_V7_RESET_ACK) &&
         !(f->state_flags&DJLINK_V7_ACTIVE) && !(operation_packet.state_flags&DJLINK_V7_ACTIVE) &&
         f->event_ack==operation_packet.current);
    portEXIT_CRITICAL(&clock_context_lock);
    return valid;
}
static bool operation_follow(uint32_t session,unsigned master,const djlink_sync_v7_t *local,const djlink_sync_v7_t *peer,bool fresh)
{
    static uint32_t bound_session,last_token,last_generation,barriers[2],blocked_token;
    static unsigned bound_master;
    static bool baseline,pending_sync;
    if(bound_session!=session) {
        bound_session=session;bound_master=0;last_token=last_generation=0;baseline=false;pending_sync=false;
        barriers[0]=barriers[1]=blocked_token=0;
        djlink_recapture_reset(&operation_capture,session);
    }
    unsigned role=master?master:bound_master?bound_master:2;
    const djlink_sync_v7_t *frames[2]={role==1?local:peer,role==1?peer:local};
    if(master && bound_master!=master) {
        djlink_recapture_invalidate(&operation_capture);
        if((bound_master?bound_master:2)!=master) {
            /* Unassigned roles use slot order 2 above, including first SYNC.
             * Trackers belong to physical Decks; only their musical slots swap.
             * Keep capture IDs and the cancelled capture's original bind. */
            djlink_operation_tracker_t tracker=operation_capture.deck[0];
            operation_capture.deck[0]=operation_capture.deck[1];operation_capture.deck[1]=tracker;
            djlink_operation_view_t view=operation_capture.view[0];
            operation_capture.view[0]=operation_capture.view[1];operation_capture.view[1]=view;
        }
        /* A musical-role change is not a journal reset. Keep the remapped
         * consumed cursors: current may include a COMPLETE not yet sent. */
        bound_master=master;last_token=last_generation=0;
        barriers[0]=frames[0]->barrier;barriers[1]=frames[1]->barrier;blocked_token=0;
    }
    bool ready=fresh;
    for(unsigned n=0;n<2;n++) {
        const djlink_sync_v7_t *f=frames[n];
        djlink_operation_view_t v={.current=f->current,.barrier=f->barrier,.epoch=f->epoch,
            .active=(f->state_flags&DJLINK_V7_ACTIVE)!=0,.scratch=(f->state_flags&DJLINK_V7_SCRATCH)!=0,
            .gap=(f->state_flags&(DJLINK_V7_GAP|DJLINK_V7_RESET))!=0};
        djlink_recapture_view(&operation_capture,n,v);
        if(v.gap || !v.epoch) ready=false;
    }
    const djlink_sync_v3_t *follower=&frames[1]->base.deck;
    if(master && (follower->token!=last_token || follower->generation!=last_generation)) {
        djlink_recapture_invalidate(&operation_capture);
        if((follower->flags&4) && follower->token!=last_token) pending_sync=true;
        last_token=follower->token;last_generation=follower->generation;
    }
    for(unsigned n=0;n<2;n++) if(frames[n]->barrier!=barriers[n]) {
        barriers[n]=frames[n]->barrier;
        if(barriers[n]) {pending_sync=false;blocked_token=follower->token;}
    }
    if(!ready) {djlink_recapture_invalidate(&operation_capture);baseline=false;}
    if(ready && !baseline) {
        baseline=djlink_recapture_baseline(&operation_capture,0,frames[0]->current,true) &&
            djlink_recapture_baseline(&operation_capture,1,frames[1]->current,true);
    }
    if(baseline) for(unsigned n=0;n<2;n++) if(frames[n]->event.sequence)
        {djlink_operation_event_t event=frames[n]->event;
         if(event.reason==DJLINK_OP_SYNC) event.reason=DJLINK_OP_ROLE;
         (void)djlink_recapture_event(&operation_capture,n,&event);}
    if(ready && baseline && pending_sync && master && follower->token!=blocked_token &&
       frames[1]->intent_token==follower->token && frames[1]->intent_sequence>frames[1]->barrier &&
       operation_capture.deck[0].seen==frames[0]->current && operation_capture.deck[1].seen==frames[1]->current) {
        djlink_recapture_sync(&operation_capture);pending_sync=false;
    }
    if(!master) {djlink_recapture_invalidate(&operation_capture);pending_sync=false;}
    portENTER_CRITICAL(&clock_context_lock);
    if(baseline && operation_session==session) {
        operation_clock_ack=operation_capture.deck[role==1?0:1].seen;
        operation_remote_ack=operation_capture.deck[role==1?1:0].seen;
    }
    portEXIT_CRITICAL(&clock_context_lock);
    return ready && baseline;
}
static void operation_result(const djlink_sync_v7_t *local,const djlink_sync_v7_t *peer)
{
    if(!operation_issued_master || !operation_capture.id) return;
    bool is_local=operation_issued_master==2;
    const djlink_sync_v7_t *f=is_local?local:peer;
    bool present=f->base.deck.kind==DJLINK_V3_RESULT && f->base.deck.context.request==operation_capture.id;
    if(present && f->capture_reason==operation_issued.capture_reason &&
       f->base.deck.payload.result.state>=DJLINK_V3_APPLIED &&
       djlink_sync_v7_result_matches(f,operation_capture.session,&operation_issued.base.deck.context,
           &operation_issued.bind,operation_issued.base.deck.payload.phase.master_token)) {
        unsigned state=f->base.deck.payload.result.state;
        if(djlink_recapture_result(&operation_capture,operation_capture.id,state)) {
            portENTER_CRITICAL(&clock_context_lock);
            if(operation_session==operation_capture.session) {
                if(is_local) {local_result_ack=operation_capture.id;local_revision_ack=f->base.deck.context.revision;local_state_ack=state;}
                else {remote_result_ack=operation_capture.id;remote_revision_ack=f->base.deck.context.revision;remote_state_ack=state;}
            }
            portEXIT_CRITICAL(&clock_context_lock);
        }
    }
}
