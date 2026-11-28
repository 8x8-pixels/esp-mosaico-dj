#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "djlink_peer_role.h"
#include "djlink_connection_model.h"

#define DJLINK_VALIDATION_SIZE 24
typedef enum {
    DJLINK_VALIDATE_IDENTITY = 1, DJLINK_VALIDATE_APPROVAL,
    DJLINK_VALIDATE_PROPOSE, DJLINK_VALIDATE_COMMIT, DJLINK_VALIDATE_ACK, DJLINK_VALIDATE_HEARTBEAT,
} djlink_validation_kind_t;
typedef struct {
    djlink_validation_kind_t kind;
    djlink_peer_role_t role;
    bool approved;
    uint8_t sender[6], receiver[6];
    uint32_t session;
} djlink_validation_frame_t;
bool djlink_validation_encode(uint8_t out[DJLINK_VALIDATION_SIZE], const djlink_validation_frame_t *frame);
bool djlink_validation_decode(const uint8_t *data, size_t size, djlink_validation_frame_t *frame);
bool djlink_validation_matches(const djlink_validation_frame_t *frame, const uint8_t local[6],
                               const uint8_t peer[6], uint32_t expected_session);
// Returns false for rejected input; accepted duplicate frames may produce no action.
// GAP peer/handle, capability and MTU checks remain the caller's responsibility.
bool djlink_validation_receive(djlink_connection_model_t *model, uint32_t attempt,
    const uint8_t local[6], const uint8_t peer[6], const uint8_t *data, size_t size, unsigned *actions);
