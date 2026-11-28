#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t session, active_session, kind, token, generation, master_epoch, follower_epoch;
    uint32_t packet_generation, packet_epoch, packet_flags;
    uint64_t expires_us;
} djlink_ui_sync_command_diag_t;

enum {
    DJLINK_SYNC_DIAG_LINK = 1, DJLINK_SYNC_DIAG_NONE = 2,
    DJLINK_SYNC_DIAG_SESSION = 4, DJLINK_SYNC_DIAG_EXPIRED = 8,
    DJLINK_SYNC_DIAG_TOKEN = 16, DJLINK_SYNC_DIAG_GENERATION = 32
};

static inline unsigned djlink_ui_sync_conditions(const djlink_ui_sync_command_diag_t *d,
    uint64_t now, unsigned link, uint32_t token, uint32_t generation)
{
    return (link!=5?DJLINK_SYNC_DIAG_LINK:0) | (!d->kind?DJLINK_SYNC_DIAG_NONE:0) |
        (d->session!=d->active_session?DJLINK_SYNC_DIAG_SESSION:0) |
        (d->expires_us && now>=d->expires_us?DJLINK_SYNC_DIAG_EXPIRED:0) |
        (d->token!=token?DJLINK_SYNC_DIAG_TOKEN:0) |
        (d->generation!=generation?DJLINK_SYNC_DIAG_GENERATION:0);
}

typedef struct {
    bool initialized;
    unsigned link, sync;
    uint32_t token;
    uint64_t since_us;
    uint32_t locked_token, locked_session;
    uint64_t locked_expires_us;
} djlink_ui_sync_trace_t;

static inline void djlink_ui_sync_remember_locked(djlink_ui_sync_trace_t *s,
    uint32_t token, uint32_t session, uint64_t expires, bool valid, unsigned link, unsigned sync)
{
    if(s->locked_token!=token) {
        s->locked_token=s->locked_session=0;s->locked_expires_us=0;
    }
    if(valid && link==5 && sync==3) {
        s->locked_token=token;s->locked_session=session;s->locked_expires_us=expires;
    }
}

typedef struct {
    unsigned from_link, from;
    uint32_t from_token;
    uint64_t held_us;
} djlink_ui_sync_change_t;

/* GUI-control snapshot transitions, not render frames or internal lock edges. */
static inline bool djlink_ui_sync_trace(djlink_ui_sync_trace_t *s, uint64_t now,
    unsigned link, unsigned sync, uint32_t token, djlink_ui_sync_change_t *change)
{
    if(s->initialized && s->link==link && s->sync==sync && s->token==token) return false;
    *change=(djlink_ui_sync_change_t){
        .from_link=s->initialized?s->link:255, .from=s->initialized?s->sync:255,
        .from_token=s->token, .held_us=s->initialized && now>=s->since_us?now-s->since_us:0};
    s->initialized=true;s->link=link;s->sync=sync;s->token=token;s->since_us=now;
    return true;
}
