#pragma once
#include "djlink_sync_v5.h"
#include "djlink_recapture.h"
#define DJLINK_SYNC_V7_SIZE 268u
#define DJLINK_SYNC_V7_MIN_MTU 271u
enum { DJLINK_V7_SCRATCH=1, DJLINK_V7_ACTIVE=2, DJLINK_V7_GAP=4,
    DJLINK_V7_RESET=8, DJLINK_V7_RESET_ACK=16 };
typedef struct {
    djlink_sync_v5_t base;
    uint32_t current,barrier,state_flags,epoch,event_ack;
    djlink_operation_event_t event;
    djlink_capture_bind_t bind;
    uint32_t result_ack,revision_ack,state_ack;
    uint32_t capture_reason,intent_token,intent_sequence;
} djlink_sync_v7_t;
bool djlink_sync_v7_valid(const djlink_sync_v7_t *);
bool djlink_sync_v7_encode(uint8_t out[DJLINK_SYNC_V7_SIZE],const djlink_sync_v7_t *);
bool djlink_sync_v7_decode(const uint8_t *,size_t,djlink_sync_v7_t *);
bool djlink_sync_v7_receive_valid(const djlink_sync_v7_t *,uint32_t session,uint32_t last,bool central,bool verified);
/* RESULT headers describe the current deck, while a retained terminal may
 * belong to its previous token/load. Receiving is not completion authority. */
bool djlink_sync_v7_result_matches(const djlink_sync_v7_t *,uint32_t session,
    const djlink_sync_v3_context_t *issued,const djlink_capture_bind_t *,uint32_t master_token);
static inline bool djlink_sync_v7_mtu_valid(unsigned mtu) {return mtu>=DJLINK_SYNC_V7_MIN_MTU;}
