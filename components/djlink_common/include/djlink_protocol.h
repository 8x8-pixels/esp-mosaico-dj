#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DJLINK_FRAME_SIZE 20
#define DJLINK_PROTOCOL_VERSION 4
#define DJLINK_CAPABILITIES 15
#define DJLINK_DEVICE_MOSAICO 1
#define DJLINK_DEVICE_COREBOARD 2
#define DJLINK_HELLO 1
#define DJLINK_SESSION 2

typedef struct {
    uint8_t kind;
    uint32_t device;
    uint32_t session;
    uint32_t sequence;
    uint32_t capabilities;
} djlink_frame_t;

static inline void djlink_put_u32(uint8_t *destination, uint32_t value)
{
    for (size_t index = 0; index < 4; ++index) {
        destination[index] = (uint8_t)(value >> (8 * index));
    }
}

static inline uint32_t djlink_get_u32(const uint8_t *source)
{
    uint32_t value = 0;
    for (size_t index = 0; index < 4; ++index) {
        value |= (uint32_t)source[index] << (8 * index);
    }
    return value;
}

static inline void djlink_encode(uint8_t *bytes, const djlink_frame_t *frame)
{
    bytes[0] = 'D';
    bytes[1] = 'J';
    bytes[2] = DJLINK_PROTOCOL_VERSION;
    bytes[3] = frame->kind;
    djlink_put_u32(bytes + 4, frame->device);
    djlink_put_u32(bytes + 8, frame->session);
    djlink_put_u32(bytes + 12, frame->sequence);
    djlink_put_u32(bytes + 16, frame->capabilities);
}

static inline bool djlink_decode(const uint8_t *bytes, size_t length, djlink_frame_t *frame)
{
    if (length != DJLINK_FRAME_SIZE || bytes[0] != 'D' || bytes[1] != 'J' ||
        bytes[2] != DJLINK_PROTOCOL_VERSION || (bytes[3] != DJLINK_HELLO && bytes[3] != DJLINK_SESSION)) {
        return false;
    }
    frame->kind = bytes[3];
    frame->device = djlink_get_u32(bytes + 4);
    frame->session = djlink_get_u32(bytes + 8);
    frame->sequence = djlink_get_u32(bytes + 12);
    frame->capabilities = djlink_get_u32(bytes + 16);
    return frame->session != 0 && frame->capabilities == DJLINK_CAPABILITIES;
}
