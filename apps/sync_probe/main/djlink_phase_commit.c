#include "djlink_phase_commit.h"

bool djlink_phase_audio_commit(djlink_phase_mailbox_t *m,uint32_t generation,
    djlink_phase_guard_t *g,djlink_audio_pcm_phase_t *t,djlink_audio_pcm_cached_engine_t *e,
    int16_t output[DJLINK_PCM_CACHED_BLOCK*2],uint32_t produced,
    uint64_t now,uint64_t reference,const djlink_sync_v3_t *sender)
{
    if(!m || !g || !t || !e || !sender) return false;
    djlink_phase_guard_t trial=*g;
    if(!t->ready || t->ticket!=g->context.apply || t->new_rate!=g->context.base_ppm ||
       sender->kind!=DJLINK_V3_NONE || !djlink_sync_v3_valid(sender) ||
       sender->session!=g->session || sender->generation!=g->generation || sender->token!=g->token ||
       !djlink_phase_guard_commit(&trial,g->context.revision,e->transport_epoch,now,reference,t->target,e->transport_epoch+1)) {
        djlink_audio_pcm_phase_abort(t);
        if(trial.state==DJLINK_V3_FAILED) *g=trial;
        return false;
    }
    djlink_sync_v3_t result=*sender;
    result.kind=DJLINK_V3_RESULT;result.context=trial.context;
    result.local_us=now;result.transport_epoch=trial.post_epoch;result.rate_ppm=trial.context.base_ppm;
    /* Mixed block has no valid single-source musical phase. */
    result.flags&=~2u;result.phase=0;result.bpm_x100=0;
    result.payload.result=(djlink_sync_v3_result_t){DJLINK_V3_APPLIED,trial.applied_us,trial.reference_us,
        trial.source_frame,trial.post_epoch,trial.phase.master_token};
    if(!djlink_sync_v3_valid(&result)) {djlink_audio_pcm_phase_abort(t);return false;}
    if(!djlink_phase_mailbox_begin_capture(m,generation,g->session,g->context.request)) {
        djlink_audio_pcm_phase_abort(t);
        if(!djlink_phase_mailbox_current(m,generation)) djlink_phase_guard_cancel(g);
        return false;
    }
    if(!djlink_audio_pcm_phase_commit(t,e,g->context.apply,output,produced)) {
        djlink_phase_mailbox_abort(m);if(e->fault) g->state=DJLINK_V3_FAILED;return false;
    }
    *g=trial;
    /* The result was validated before claim. Only this audio owner can finish
     * or abort this reservation; the consumer cannot access WRITING storage. */
    return djlink_phase_mailbox_finish(m,&result);
}
