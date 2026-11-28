#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DJLINK_SYNC_V3_SIZE 120u
enum { DJLINK_V3_NONE, DJLINK_V3_PHASE, DJLINK_V3_RESULT, DJLINK_V3_RATE };
enum { DJLINK_V3_PREPARE=1, DJLINK_V3_CANCEL=2 };
/* RATE state 4 is a role notice only: header is Central/Follower, recipient is Master. */
#define DJLINK_V3_RATE_MASTER 4u
enum { DJLINK_V3_RECEIVED=1, DJLINK_V3_PREPARING, DJLINK_V3_APPLIED, DJLINK_V3_CANCELLED, DJLINK_V3_FAILED };
typedef struct {
    uint32_t request,revision,apply,master_generation,master_epoch;
    uint32_t follower_generation,follower_token,follower_epoch,base_ppm;
} djlink_sync_v3_context_t;
typedef struct {
    uint32_t bpm_q16,phase;
    uint64_t reference_us,expires_us;
    uint32_t master_token,operation;
} djlink_sync_v3_phase_t;
typedef struct {
    uint32_t state;
    uint64_t applied_us,reference_us;
    uint32_t source_frame,post_epoch,master_token;
} djlink_sync_v3_result_t;
typedef struct {
    uint32_t rate_ppm,state;
    uint64_t reference_us,expires_us;
    uint32_t master_token;
} djlink_sync_v3_rate_t;
typedef struct {
    uint32_t kind,session,sequence,generation,token,flags;
    uint64_t local_us;
    uint32_t phase,bpm_x100,rate_ppm,transport_epoch;
    djlink_sync_v3_context_t context;
    union { djlink_sync_v3_phase_t phase; djlink_sync_v3_result_t result; djlink_sync_v3_rate_t rate; } payload;
} djlink_sync_v3_t;
/* Failure preserves output. Role, session ownership, sequence freshness and
 * clock validity remain caller responsibilities. */
bool djlink_sync_v3_valid(const djlink_sync_v3_t *);
bool djlink_sync_v3_encode(uint8_t out[DJLINK_SYNC_V3_SIZE],const djlink_sync_v3_t *);
bool djlink_sync_v3_decode(const uint8_t *,size_t,djlink_sync_v3_t *);

/* Paired GATT role/session/freshness gate, including first NONE exchange.
 * central_receiver accepts only NONE/RESULT; Peripheral accepts NONE/commands. */
bool djlink_sync_v3_receive_valid(const djlink_sync_v3_t *,uint32_t session,uint32_t last_sequence,
    bool central_receiver,bool version_verified);
