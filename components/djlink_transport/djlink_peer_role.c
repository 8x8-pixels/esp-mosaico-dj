#include "djlink_peer_role.h"
#include <stdbool.h>
#include <stddef.h>

static bool valid(const uint8_t *id)
{
    if (id == NULL) return false;
    bool all_zero = true, all_ff = true;
    for (unsigned i = 0; i < DJLINK_PEER_ID_SIZE; ++i) {
        all_zero = all_zero && id[i] == 0;
        all_ff = all_ff && id[i] == UINT8_MAX;
    }
    return !all_zero && !all_ff;
}

djlink_peer_role_t djlink_peer_role(const uint8_t local[DJLINK_PEER_ID_SIZE],
                                   const uint8_t peer[DJLINK_PEER_ID_SIZE])
{
    if (!valid(local) || !valid(peer)) return DJLINK_PEER_ROLE_INVALID;
    for (unsigned i = 0; i < DJLINK_PEER_ID_SIZE; ++i) {
        if (local[i] < peer[i]) return DJLINK_PEER_ROLE_CENTRAL;
        if (local[i] > peer[i]) return DJLINK_PEER_ROLE_PERIPHERAL;
    }
    return DJLINK_PEER_ROLE_INVALID;
}
