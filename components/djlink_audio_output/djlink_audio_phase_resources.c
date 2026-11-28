#include "djlink_audio_phase_resources.h"

_Static_assert(ATOMIC_POINTER_LOCK_FREE==2,"Phase resources require lock-free pointer publication");
_Static_assert(sizeof(djlink_audio_phase_bundle_t)<=12*1024,"Update single-PICOLA phase PCM staging budget");
void djlink_audio_phase_resources_init(djlink_audio_phase_resources_t *r,djlink_audio_picola_stream_t *primary)
{
    if(!r) return;
    r->primary=primary;atomic_init(&r->bundle,NULL);
}
bool djlink_audio_phase_resources_prepare(djlink_audio_phase_resources_t *r,djlink_audio_phase_alloc_t alloc,
    djlink_audio_phase_free_t free_fn,void *ctx,
    const djlink_audio_phase_grid_t *grid)
{
    if(!r || !r->primary || !alloc || !free_fn) return false;
    djlink_audio_phase_bundle_t *existing=atomic_load_explicit(&r->bundle,memory_order_acquire);
    if(existing) return !grid || (existing->grid.frames==grid->frames && existing->grid.count==grid->count &&
        existing->grid.duration==grid->duration && existing->grid.generation==grid->generation);
    djlink_audio_phase_bundle_t *b=alloc(ctx,sizeof(*b));
    if(!b) return false;
    if(!djlink_audio_pcm_phase_init(&b->transaction,r->primary)) {free_fn(ctx,b);return false;}
    b->grid=grid?*grid:(djlink_audio_phase_grid_t){0};
    atomic_store_explicit(&r->bundle,b,memory_order_release);return true;
}
djlink_audio_pcm_phase_t *djlink_audio_phase_resources_candidate(djlink_audio_phase_resources_t *r)
{
    if(!r) return NULL;
    djlink_audio_phase_bundle_t *b=atomic_load_explicit(&r->bundle,memory_order_acquire);
    return b?&b->transaction:NULL;
}
const djlink_audio_phase_grid_t *djlink_audio_phase_resources_grid(djlink_audio_phase_resources_t *r)
{
    if(!r) return NULL;
    djlink_audio_phase_bundle_t *b=atomic_load_explicit(&r->bundle,memory_order_acquire);
    return b && b->grid.frames?&b->grid:NULL;
}
bool djlink_audio_phase_resources_snapshot_grid(djlink_audio_phase_resources_t *r,
    const djlink_audio_pcm_cached_engine_t *e,djlink_audio_phase_grid_t *out)
{
    if(!r || !e || !out || !e->view.cache || e->retired || e->quiescing || e->fault || !e->transport_epoch) return false;
    const djlink_audio_phase_grid_t *base=djlink_audio_phase_resources_grid(r);
    if(!base || out==base || base->generation!=e->epoch || e->epoch!=e->view.cache->epoch ||
       base->duration!=e->view.cache->duration) return false;
    *out=*base;out->transport_epoch=e->transport_epoch;return true;
}
static bool owned(const djlink_audio_phase_resources_t *r,
    const djlink_audio_picola_stream_t *p)
{return r->primary && p==r->primary;}
bool djlink_audio_phase_resources_sync(djlink_audio_phase_resources_t *r,djlink_audio_pcm_cached_engine_t *e,
    djlink_audio_picola_stream_t **active)
{
    if(!r || !e || !active) return false;
    if(!owned(r,e->picola)) return false;
    *active=e->picola;return true;
}
bool djlink_audio_phase_resources_release(djlink_audio_phase_resources_t *r,djlink_audio_pcm_cached_engine_t *e,
    djlink_audio_picola_stream_t **active,djlink_audio_phase_free_t free_fn,void *ctx)
{
    if(!r || !e || !active || !free_fn || !e->retired || !e->quiesced || e->view.active ||
       atomic_load(&e->command_state)) return false;
    djlink_audio_phase_bundle_t *b=atomic_load_explicit(&r->bundle,memory_order_acquire);
    if(!owned(r,e->picola) || !owned(r,*active)) return false;
    if(b && (b->transaction.view.active || b->transaction.view.spans[0].pcm || b->transaction.view.spans[1].pcm)) return false;
    if(b) djlink_audio_pcm_phase_abort(&b->transaction);
    atomic_store_explicit(&r->bundle,NULL,memory_order_release);
    if(b) free_fn(ctx,b);
    return true;
}
