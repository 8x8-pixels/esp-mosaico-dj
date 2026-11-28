#include "djlink_discovery.h"
#include "djlink_peer_role.h"
#include <string.h>

static const uint8_t uuid[16] = {7,0,0,0,0xa1,0x4d,0x88,0xa5,0xc1,0x4b,0x72,0x6e,0x21,0x4a,0x6f,0xb8};

static bool valid_id(const uint8_t *id)
{
    if (!id) return false;
    unsigned zeros = 0, ones = 0;
    for (unsigned i = 0; i < 6; ++i) { zeros += id[i] == 0; ones += id[i] == 255; }
    return zeros != 6 && ones != 6;
}

bool djlink_discovery_encode(uint8_t out[DJLINK_DISCOVERY_SIZE], const uint8_t local[6])
{
    if (!out || !valid_id(local)) return false;
    memcpy(out, uuid, 16); out[16] = 1; memcpy(out + 17, local, 6);
    return true;
}

bool djlink_discovery_decode(const uint8_t *data, size_t size, const uint8_t local[6], uint8_t peer[6])
{
    if (!peer) return false;
    // Parse before writing the output, so output may alias local or data.
    uint8_t id[6];
    if (!data || size != DJLINK_DISCOVERY_SIZE || memcmp(data, uuid, 16) || data[16] != 1 ||
        djlink_peer_role(local, data + 17) == DJLINK_PEER_ROLE_INVALID) return false;
    memcpy(id, data + 17, 6); memcpy(peer, id, 6);
    return true;
}
