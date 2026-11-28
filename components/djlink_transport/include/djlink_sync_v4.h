#pragma once
#include "djlink_sync_v3.h"

/* MB v4 keeps the v3 payload layout. Not connected to production until Step 3. */
#define DJLINK_SYNC_V4_SIZE DJLINK_SYNC_V3_SIZE
#define DJLINK_V4_TRANSITION 8u
typedef djlink_sync_v3_t djlink_sync_v4_t;
bool djlink_sync_v4_valid(const djlink_sync_v4_t *);
bool djlink_sync_v4_encode(uint8_t out[DJLINK_SYNC_V4_SIZE],const djlink_sync_v4_t *);
bool djlink_sync_v4_decode(const uint8_t *,size_t,djlink_sync_v4_t *);
bool djlink_sync_v4_receive_valid(const djlink_sync_v4_t *,uint32_t session,uint32_t last_sequence,
    bool central_receiver,bool version_verified);
/* Upper bound in native beats; ceil, never wrap/saturate to a smaller bound. */
bool djlink_sync_v4_bound(double native_beats,uint32_t *q32);
