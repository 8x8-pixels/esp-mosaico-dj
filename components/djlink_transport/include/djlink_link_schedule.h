#ifndef DJLINK_LINK_SCHEDULE_H
#define DJLINK_LINK_SCHEDULE_H

#include <stdbool.h>
#include <stdint.h>

#define DJLINK_LINK_DECK_PERIOD_US UINT64_C(100000)
#define DJLINK_LINK_DECK_STEADY_PERIOD_US UINT64_C(200000)

/* Alignment survives non-Hard operations; display WAIT is not a fast request. */
static inline uint64_t djlink_link_deck_period_us(bool aligned, bool hard_pending)
{
    return aligned && !hard_pending ? DJLINK_LINK_DECK_STEADY_PERIOD_US : DJLINK_LINK_DECK_PERIOD_US;
}

static inline uint64_t djlink_link_deck_due_us(uint64_t last_start, uint64_t period)
{
    return last_start ? last_start + period : 0;
}

typedef enum {
    DJLINK_LINK_IDLE,
    DJLINK_LINK_HEARTBEAT,
    DJLINK_LINK_CLOCK,
    DJLINK_LINK_DECK
} djlink_link_work_t;

/* Called only after connection/session/liveness validation. Due times are
 * advanced from actual send start, so slow exchanges never accumulate work. */
static inline djlink_link_work_t djlink_link_schedule(uint64_t now, bool busy,
    uint64_t heartbeat, uint64_t clock, uint64_t deck)
{
    if (busy) return DJLINK_LINK_IDLE;
    if (now >= heartbeat) return DJLINK_LINK_HEARTBEAT;
    if (now >= clock) return DJLINK_LINK_CLOCK;
    if (now >= deck) return DJLINK_LINK_DECK;
    return DJLINK_LINK_IDLE;
}

/* Milliseconds, rounded up; caller must also clamp the SDK conversion to one
 * tick. Busy exchanges wake on completion and retain the 50ms fallback. */
static inline uint32_t djlink_link_wait_ms(uint64_t now, bool busy,
    uint64_t heartbeat, uint64_t clock, uint64_t deck)
{
    if (busy) return 50;
    uint64_t due = heartbeat < clock ? heartbeat : clock;
    if (deck < due) due = deck;
    if (now >= due) return 1;
    uint64_t remaining = due - now;
    return remaining >= 50000 ? 50 : (uint32_t)((remaining + 999) / 1000);
}

#endif
