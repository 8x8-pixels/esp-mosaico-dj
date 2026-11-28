#pragma once

#include "djlink_clock.h"
#include "djlink_deck.h"

bool djlink_deck_master_context(const djlink_clock_t *clock, uint32_t session, uint32_t generation,
                                uint64_t planned_us, uint64_t now_us, uint64_t target_us,
                                djlink_deck_context_t *context);
bool djlink_deck_slave_context(const djlink_deck_beat_t *projection, const djlink_deck_snapshot_t *snapshot,
                               uint32_t session, uint32_t generation, uint64_t now_us,
                               djlink_deck_context_t *context);
