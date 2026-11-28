#pragma once

#include <stdint.h>

#define DJLINK_PEER_ID_SIZE 6

typedef enum {
    DJLINK_PEER_ROLE_INVALID = 0,
    DJLINK_PEER_ROLE_CENTRAL,
    DJLINK_PEER_ROLE_PERIPHERAL,
} djlink_peer_role_t;

// Canonical byte order, independent of BLE address storage order and SDK types.
// Equal/invalid identities must never start a connection.
djlink_peer_role_t djlink_peer_role(const uint8_t local[DJLINK_PEER_ID_SIZE],
                                   const uint8_t peer[DJLINK_PEER_ID_SIZE]);
