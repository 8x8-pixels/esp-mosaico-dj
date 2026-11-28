#pragma once
#include "djlink_validation.h"

typedef struct {
    djlink_connection_model_t model;
    uint8_t local[6], peer[6];
    uint64_t expires_us;
    uint32_t proposed_session;
    djlink_validation_kind_t last_received_kind;
} djlink_validation_link_t;

// Only initializes the validation stage of an established GAP connection.
bool djlink_validation_link_begin(djlink_validation_link_t *link, const uint8_t local[6],
    const uint8_t peer[6], djlink_peer_role_t actual_role, uint32_t attempt, uint64_t expires_us);
bool djlink_validation_link_approve(djlink_validation_link_t *link, uint32_t attempt, uint64_t now_us);
// Central chooses one nonzero session after both approvals; it cannot be replaced.
bool djlink_validation_link_propose(djlink_validation_link_t *link, uint32_t session, uint64_t now_us);
bool djlink_validation_link_receive(djlink_validation_link_t *link, uint32_t attempt,
    const uint8_t *data, size_t size, uint64_t now_us, unsigned *actions);
bool djlink_validation_link_frame(djlink_validation_link_t *link, djlink_validation_kind_t kind,
    uint64_t now_us, uint8_t out[DJLINK_VALIDATION_SIZE]);
// Preserve the ID exchange before exposing automatic approval in a GATT read reply.
djlink_validation_kind_t djlink_validation_link_reply_kind(const djlink_validation_link_t *link);
unsigned djlink_validation_link_tick(djlink_validation_link_t *link, uint64_t now_us);
