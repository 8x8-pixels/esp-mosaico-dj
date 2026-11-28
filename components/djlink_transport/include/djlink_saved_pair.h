#pragma once
#include "djlink_validation_link.h"
#include <string.h>

#define DJLINK_SAVED_PAIR_SIZE 16
typedef struct { uint8_t local[6], peer[6]; } djlink_saved_pair_t;

static inline bool djlink_saved_pair_valid(const djlink_saved_pair_t *p)
{
    return p && djlink_peer_role(p->local,p->peer)!=DJLINK_PEER_ROLE_INVALID;
}
static inline bool djlink_saved_pair_matches(const djlink_saved_pair_t *p,
                                             const uint8_t local[6], const uint8_t peer[6])
{
    return djlink_saved_pair_valid(p) && local && peer && !memcmp(p->local,local,6) && !memcmp(p->peer,peer,6);
}
static inline bool djlink_saved_pair_encode(const djlink_saved_pair_t *p, uint8_t bytes[DJLINK_SAVED_PAIR_SIZE])
{
    if (!bytes || !djlink_saved_pair_valid(p)) return false;
    bytes[0]='P';bytes[1]='R';bytes[2]=1;bytes[3]=0;
    memcpy(bytes+4,p->local,6);memcpy(bytes+10,p->peer,6);return true;
}
static inline bool djlink_saved_pair_decode(const uint8_t *bytes, size_t size, const uint8_t local[6],
                                            djlink_saved_pair_t *p)
{
    if (!p) return false;
    *p=(djlink_saved_pair_t){0};
    if (!bytes || !local || size!=DJLINK_SAVED_PAIR_SIZE || bytes[0]!='P' || bytes[1]!='R' || bytes[2]!=1 || bytes[3]) return false;
    djlink_saved_pair_t value;
    memcpy(value.local,bytes+4,6);memcpy(value.peer,bytes+10,6);
    if (!djlink_saved_pair_valid(&value) || memcmp(value.local,local,6)) return false;
    *p=value;return true;
}
/* Supplies only this device's approval. ID verification and peer approval/session gates remain mandatory. */
static inline bool djlink_saved_pair_approve(const djlink_saved_pair_t *p,
                                             djlink_validation_link_t *link, uint32_t attempt, uint64_t now)
{
    return link && link->model.identity_ok && !link->model.approval_ok &&
        djlink_saved_pair_matches(p,link->local,link->peer) && djlink_validation_link_approve(link,attempt,now);
}
