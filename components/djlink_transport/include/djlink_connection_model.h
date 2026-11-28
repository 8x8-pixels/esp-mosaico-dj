#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "djlink_peer_role.h"

typedef enum {
    DJLINK_CONN_INIT, DJLINK_CONN_DISCOVERABLE, DJLINK_CONN_STOPPING,
    DJLINK_CONN_DIALING, DJLINK_CONN_VALIDATING, DJLINK_CONN_CONNECTED,
    DJLINK_CONN_CLOSING, DJLINK_CONN_BACKOFF, DJLINK_CONN_FAULT,
} djlink_connection_state_t;

typedef enum {
    DJLINK_CONN_STARTED, DJLINK_CONN_CANDIDATE, DJLINK_CONN_STOPPED,
    DJLINK_CONN_ACCEPTED, DJLINK_CONN_DIALED, DJLINK_CONN_IDENTITY_OK,
    DJLINK_CONN_APPROVAL_OK, DJLINK_CONN_PEER_APPROVAL_OK, DJLINK_CONN_SESSION_PROPOSED, DJLINK_CONN_COMMIT, DJLINK_CONN_COMMIT_ACK,
    DJLINK_CONN_FAILURE, DJLINK_CONN_CLEANED, DJLINK_CONN_RETRY,
    DJLINK_CONN_CLEANUP_FAILED,
} djlink_connection_event_kind_t;

enum {
    DJLINK_CONN_ACT_NONE = 0, DJLINK_CONN_ACT_DISCOVER = 1,
    DJLINK_CONN_ACT_STOP = 2, DJLINK_CONN_ACT_DIAL = 4,
    DJLINK_CONN_ACT_VALIDATE = 8, DJLINK_CONN_ACT_CLOSE = 16,
    DJLINK_CONN_ACT_ACK = 32, DJLINK_CONN_ACT_READY = 64,
};

typedef struct {
    djlink_connection_event_kind_t kind;
    uint32_t attempt;
    uint32_t session;
    djlink_peer_role_t role; // CANDIDATE only; adapter validates peer policy/ID.
} djlink_connection_event_t;

typedef struct {
    djlink_connection_state_t state;
    djlink_peer_role_t role;
    uint32_t attempt, session;
    bool identity_ok, approval_ok, peer_approval_ok;
} djlink_connection_model_t;

void djlink_connection_model_init(djlink_connection_model_t *model);
// Single owner. Adapter supplies validated facts and enforces per-operation deadlines.
unsigned djlink_connection_model_event(djlink_connection_model_t *model,
                                      djlink_connection_event_t event);
// Adapter must additionally match peer identity and connection handle.
bool djlink_connection_model_allows(const djlink_connection_model_t *model,
                                    uint32_t attempt, uint32_t session);
