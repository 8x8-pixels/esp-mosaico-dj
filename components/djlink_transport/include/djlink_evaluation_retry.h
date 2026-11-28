#pragma once
#include <stdbool.h>
#include <stdint.h>
#define DJLINK_EVALUATION_RETRY_US 20000u
typedef struct { uint64_t since_us;uint32_t deferred; } djlink_evaluation_retry_t;
/* Eligible only for same-context BUSY/FUTURE; clock/source invalidation must
 * pass false. Does not issue or refresh commands. No deadline renewal. */
static inline bool djlink_evaluation_defer(djlink_evaluation_retry_t *s,uint64_t now,bool eligible)
{
    if(!eligible || !now) {s->since_us=0;return false;}
    if(!s->since_us) s->since_us=now;
    if(now<s->since_us || now-s->since_us>=DJLINK_EVALUATION_RETRY_US) return false;
    if(s->deferred<UINT32_MAX) s->deferred++;
    return true;
}
