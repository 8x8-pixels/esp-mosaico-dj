#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t local_us;
    uint32_t position_frames, rate_ppm;
    bool valid, moving;
    uint32_t sequence, transport_epoch;
    uint32_t source_epoch,fraction_q16;
    uint64_t output_frame; /* Logical submitted-frame coordinate, not DAC completion. */
} djlink_audio_anchor_t;

/* Caller serializes all operations. No SDK dependencies or internal spin loop. */
typedef struct {
    uint64_t epoch;
    djlink_audio_anchor_t value;
    uint32_t sequence; /* Nonwrapping observation ID, independent of invalidation epoch. */
} djlink_audio_anchor_store_t;

static inline void djlink_audio_anchor_invalidate(djlink_audio_anchor_store_t *store)
{
    ++store->epoch;
    store->value.valid = false;
}

static inline bool djlink_audio_anchor_publish(djlink_audio_anchor_store_t *store, uint64_t epoch,
                                              djlink_audio_anchor_t value)
{
    if (epoch != store->epoch) return false;
    if (store->sequence>=UINT32_MAX-1) {store->value.valid=false;return false;}
    value.sequence=++store->sequence;
    store->value = value;
    return true;
}

static inline bool djlink_audio_anchor_usable(const djlink_audio_anchor_t *anchor, bool paused)
{
    return anchor->valid && anchor->local_us && anchor->sequence && anchor->transport_epoch &&
        anchor->source_epoch && anchor->fraction_q16<65536 && anchor->moving != paused;
}
