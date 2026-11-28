#pragma once
#include "djlink_sync_v3.h"
#include "djlink_rate_observation.h"
#define DJLINK_SYNC_V5_SIZE 176u
#define DJLINK_SYNC_V5_MIN_MTU 179u
#define DJLINK_V5_ADOPTION_KNOWN 8u
#define DJLINK_V5_SOURCE_VALID 16u
typedef struct { djlink_sync_v3_t deck;djlink_rate_observation_t observation; } djlink_sync_v5_t;
bool djlink_sync_v5_valid(const djlink_sync_v5_t *);
bool djlink_sync_v5_encode(uint8_t out[DJLINK_SYNC_V5_SIZE],const djlink_sync_v5_t *);
bool djlink_sync_v5_decode(const uint8_t *,size_t,djlink_sync_v5_t *);
bool djlink_sync_v5_receive_valid(const djlink_sync_v5_t *,uint32_t session,uint32_t last_sequence,
    bool central_receiver,bool version_verified);
/* Command/header identity remains caller-owned. Invalid or nonplaying points
 * become canonical zero metadata, with phase_valid cleared. */
void djlink_sync_v5_attach(djlink_sync_v5_t *,const djlink_rate_observation_t *);
static inline bool djlink_sync_v5_mtu_valid(unsigned mtu) {return mtu>=DJLINK_SYNC_V5_MIN_MTU;}
