#include "djlink_audio_sync_store.h"
#include <string.h>

_Static_assert(sizeof(djlink_sync_snapshot_t)<=512,"snapshot budget");
_Static_assert(sizeof(djlink_sync_store_t)-sizeof(djlink_sync_snapshot_t)<=256,"registry budget");

static bool advance(djlink_sync_store_t *s)
{
    if(s->exhausted || s->snapshot.revision==UINT32_MAX) {
        s->exhausted=true;s->snapshot.history.point.valid=false;return false;
    }
    s->snapshot.revision++;return true;
}
void djlink_sync_store_init(djlink_sync_store_t *s)
{if(s) {*s=(djlink_sync_store_t){0};s->snapshot.revision=1;}}
uint32_t djlink_sync_store_prepare_begin(djlink_sync_store_t *s)
{
    if(!s || s->exhausted || s->preparing || s->object_serial==UINT32_MAX) return 0;
    s->preparing=true;return ++s->object_serial;
}
bool djlink_sync_store_prepare_set(djlink_sync_store_t *s,const djlink_sync_metadata_t *m)
{
    if(!s || !s->preparing || s->prepared || !m || !m->count ||
       m->count>DJLINK_SYNC_METADATA_MAX_BEATS || !m->source_epoch || m->id!=s->object_serial ||
       m==s->active || m==s->retired) return false;
    s->prepared=m;return true;
}
const djlink_sync_metadata_t *djlink_sync_store_prepare_abort(djlink_sync_store_t *s)
{
    if(!s) return NULL;
    const djlink_sync_metadata_t *m=s->prepared;s->prepared=NULL;
    if(!s->changing) s->preparing=false; /* A destructive change still needs a terminal commit. */
    return m;
}
bool djlink_sync_store_change_begin(djlink_sync_store_t *s,const djlink_sync_metadata_t **detached)
{
    if(!s || !detached || !s->preparing || s->changing ||
       (s->active_readers && s->retired) || !advance(s)) return false;
    *detached=NULL;
    if(s->active_readers) {
        s->retired=s->active;s->retired_readers=s->active_readers;
    } else *detached=s->active;
    s->active=NULL;s->active_readers=0;s->changing=true;
    uint32_t revision=s->snapshot.revision;
    s->snapshot=(djlink_sync_snapshot_t){.revision=revision,.flags=DJLINK_SYNC_SOURCE_CHANGING};
    return true;
}
bool djlink_sync_store_change_commit(djlink_sync_store_t *s,const djlink_sync_snapshot_t *source)
{
    if(!s || !source || !s->preparing || !s->changing || s->exhausted ||
       (source->source_epoch && (!source->request_id || !source->duration || source->sample_rate!=48000)) ||
       (s->prepared && (s->prepared->source_epoch!=source->source_epoch || s->prepared->duration!=source->duration)) ||
       (!source->source_epoch && (s->prepared || (source->flags&DJLINK_SYNC_SOURCE_READY)))) return false;
    uint32_t revision=s->snapshot.revision;
    s->snapshot=*source;s->snapshot.revision=revision;s->snapshot.app_generation=0;
    s->snapshot.history=(djlink_audio_local_history_t){0};
    s->active=s->prepared;s->prepared=NULL;s->preparing=s->changing=false;
    s->snapshot.object_id=s->active?s->active->id:0;
    return true;
}
bool djlink_sync_store_bind(djlink_sync_store_t *s,uint32_t revision,uint32_t epoch,uint32_t request,uint32_t app)
{
    if(!s || s->changing || s->exhausted || !epoch || !request || !app ||
       s->snapshot.revision!=revision || s->snapshot.source_epoch!=epoch || s->snapshot.request_id!=request ||
       (s->snapshot.app_generation && s->snapshot.app_generation!=app)) return false;
    s->snapshot.app_generation=app;return true;
}
bool djlink_sync_store_invalidate(djlink_sync_store_t *s,uint32_t transport,uint32_t flags)
{
    if(!s || s->changing || !advance(s)) return false;
    s->snapshot.transport_epoch=transport;s->snapshot.flags=flags;
    s->snapshot.history.point.valid=s->snapshot.history.point.phase_valid=false;return true;
}
bool djlink_sync_store_publish(djlink_sync_store_t *s,const djlink_sync_snapshot_t *v)
{
    if(!s || !v || s->changing || s->exhausted || s->snapshot.revision!=v->revision ||
       !v->source_epoch || s->snapshot.source_epoch!=v->source_epoch ||
       s->snapshot.transport_epoch!=v->transport_epoch || s->snapshot.request_id!=v->request_id ||
       s->snapshot.flags!=v->flags || (s->snapshot.flags&DJLINK_SYNC_SOURCE_CHANGING) ||
       v->sample_rate!=48000 || v->duration!=s->snapshot.duration) return false;
    const djlink_rate_observation_t *p=&v->history.point;
    if(p->valid && (p->source_epoch!=v->source_epoch || p->transport_epoch!=v->transport_epoch ||
       p->sample_rate!=v->sample_rate || !v->history.count || v->history.count>DJLINK_AUDIO_RATE_EVENTS ||
       p->source_micro>(uint64_t)v->duration*1000000 || !(v->flags&DJLINK_SYNC_SOURCE_READY) ||
       (v->flags&(DJLINK_SYNC_SOURCE_PAUSED|DJLINK_SYNC_SOURCE_SCRATCH|DJLINK_SYNC_SOURCE_FAULT|DJLINK_SYNC_SOURCE_CHANGING)))) return false;
    uint32_t app=s->snapshot.app_generation,object=s->snapshot.object_id;
    s->snapshot=*v;s->snapshot.app_generation=app;s->snapshot.object_id=object;
    s->snapshot.history.point.phase_valid=false;return true;
}
bool djlink_sync_store_acquire(djlink_sync_store_t *s,unsigned reader,djlink_sync_snapshot_t *out,djlink_sync_lease_t *l)
{
    if(!s || !out || !l || l->object || (reader!=DJLINK_SYNC_READER_CLOCK && reader!=DJLINK_SYNC_READER_BLE) ||
       s->changing || s->exhausted || !s->snapshot.app_generation || !s->active ||
       s->active->source_epoch!=s->snapshot.source_epoch ||
       ((s->active_readers|s->retired_readers)&reader)) return false;
    unsigned owner=reader==DJLINK_SYNC_READER_CLOCK?0:1;
    if(s->lease_serial[owner]==UINT32_MAX) return false;
    s->active_readers|=reader;*out=s->snapshot;
    *l=(djlink_sync_lease_t){s->active,out->revision,out->source_epoch,out->transport_epoch,
        out->app_generation,out->request_id,reader,++s->lease_serial[owner]};return true;
}
bool djlink_sync_store_release(djlink_sync_store_t *s,djlink_sync_lease_t *l)
{
    if(!s || !l || !l->object || (l->reader!=DJLINK_SYNC_READER_CLOCK && l->reader!=DJLINK_SYNC_READER_BLE)) return false;
    if(l->ticket!=s->lease_serial[l->reader==DJLINK_SYNC_READER_CLOCK?0:1]) return false;
    unsigned *mask=l->object==s->active?&s->active_readers:l->object==s->retired?&s->retired_readers:NULL;
    if(!mask || !(*mask&l->reader)) return false;
    bool current=!s->changing && !s->exhausted && l->object==s->active && l->revision==s->snapshot.revision &&
        l->source_epoch==s->snapshot.source_epoch && l->transport_epoch==s->snapshot.transport_epoch &&
        l->request_id==s->snapshot.request_id && l->app_generation==s->snapshot.app_generation;
    *mask&=~l->reader;l->object=NULL;return current;
}
const djlink_sync_metadata_t *djlink_sync_store_reap(djlink_sync_store_t *s)
{
    if(!s || s->retired_readers) return NULL;
    const djlink_sync_metadata_t *m=s->retired;s->retired=NULL;return m;
}
