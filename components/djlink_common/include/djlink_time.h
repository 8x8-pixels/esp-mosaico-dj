#pragma once

#include <limits.h>
#include "djlink_protocol.h"

#define DJLINK_TIME_REQ 3
#define DJLINK_TIME_RESP 4
#define DJLINK_TIME_REQ_SIZE 24
#define DJLINK_TIME_RESP_SIZE 40
#define DJLINK_TIME_PERIOD_US 250000
#define DJLINK_TIME_TIMEOUT_US 1000000
#define DJLINK_TIME_MIN_MTU 43

typedef struct {
    uint8_t kind;
    uint32_t session;
    uint32_t sequence;
    uint64_t t1;
    uint64_t t2;
    uint64_t t3;
} djlink_time_frame_t;

typedef struct {
    bool pending;
    uint32_t session;
    uint32_t sequence;
    uint64_t t1;
} djlink_time_pending_t;

typedef struct {
    uint32_t rtt_us;
    int64_t offset_floor_us;
    unsigned offset_half_us;
} djlink_time_metrics_t;

static inline djlink_time_metrics_t djlink_time_metrics(const djlink_time_frame_t *frame, uint64_t t4)
{
    uint64_t rtt = (t4 - frame->t1) - (frame->t3 - frame->t2);
    return (djlink_time_metrics_t){
        .rtt_us = (uint32_t)rtt,
        .offset_floor_us = (int64_t)frame->t1 - (int64_t)frame->t2 + (int64_t)(rtt / 2),
        .offset_half_us = (unsigned)(rtt % 2),
    };
}

static inline void djlink_put_u64(uint8_t *bytes, uint64_t value)
{
    for (size_t index = 0; index < 8; ++index) { bytes[index] = (uint8_t)(value >> (8 * index)); }
}

static inline uint64_t djlink_get_u64(const uint8_t *bytes)
{
    uint64_t value = 0;
    for (size_t index = 0; index < 8; ++index) { value |= (uint64_t)bytes[index] << (8 * index); }
    return value;
}

static inline void djlink_time_encode(uint8_t *bytes, const djlink_time_frame_t *frame)
{
    bytes[0] = 'D'; bytes[1] = 'J'; bytes[2] = DJLINK_PROTOCOL_VERSION; bytes[3] = frame->kind;
    djlink_put_u32(bytes + 4, frame->kind == DJLINK_TIME_REQ ? 1 : 2);
    djlink_put_u32(bytes + 8, frame->session);
    djlink_put_u32(bytes + 12, frame->sequence);
    djlink_put_u64(bytes + 16, frame->t1);
    if (frame->kind == DJLINK_TIME_RESP) {
        djlink_put_u64(bytes + 24, frame->t2);
        djlink_put_u64(bytes + 32, frame->t3);
    }
}

static inline bool djlink_time_decode(const uint8_t *bytes, size_t length, djlink_time_frame_t *frame)
{
    if (length < 4 || bytes[0] != 'D' || bytes[1] != 'J' || bytes[2] != DJLINK_PROTOCOL_VERSION) { return false; }
    uint8_t kind = bytes[3];
    if ((kind != DJLINK_TIME_REQ && kind != DJLINK_TIME_RESP) ||
        length != (kind == DJLINK_TIME_REQ ? DJLINK_TIME_REQ_SIZE : DJLINK_TIME_RESP_SIZE) ||
        djlink_get_u32(bytes + 4) != (kind == DJLINK_TIME_REQ ? 1U : 2U)) { return false; }
    *frame = (djlink_time_frame_t) {
        .kind = kind, .session = djlink_get_u32(bytes + 8), .sequence = djlink_get_u32(bytes + 12),
        .t1 = djlink_get_u64(bytes + 16),
    };
    if (kind == DJLINK_TIME_RESP) {
        frame->t2 = djlink_get_u64(bytes + 24); frame->t3 = djlink_get_u64(bytes + 32);
    }
    return frame->session != 0 && frame->sequence != 0 && frame->t1 <= INT64_MAX &&
        frame->t2 <= INT64_MAX && frame->t3 <= INT64_MAX;
}

typedef enum {
    DJLINK_TIME_VALID,
    DJLINK_TIME_MISMATCH,
    DJLINK_TIME_INVALID_CLOCK,
    DJLINK_TIME_LATE,
    DJLINK_TIME_NEGATIVE_RTT,
} djlink_time_result_t;

static inline djlink_time_result_t djlink_time_observation_result(const djlink_time_pending_t *pending,
                                                                 const djlink_time_frame_t *frame, uint64_t t4)
{
    if (!pending->pending || frame->kind != DJLINK_TIME_RESP || frame->session != pending->session ||
        frame->sequence != pending->sequence || frame->t1 != pending->t1) { return DJLINK_TIME_MISMATCH; }
    if (frame->t1 > INT64_MAX || frame->t2 > INT64_MAX || frame->t3 > INT64_MAX || t4 > INT64_MAX ||
        t4 < frame->t1 || frame->t3 < frame->t2) { return DJLINK_TIME_INVALID_CLOCK; }
    uint64_t elapsed = t4 - frame->t1;
    if (elapsed >= DJLINK_TIME_TIMEOUT_US) { return DJLINK_TIME_LATE; }
    return frame->t3 - frame->t2 <= elapsed ? DJLINK_TIME_VALID : DJLINK_TIME_NEGATIVE_RTT;
}

static inline bool djlink_time_observation_valid(const djlink_time_pending_t *pending,
                                                const djlink_time_frame_t *frame, uint64_t t4)
{
    return djlink_time_observation_result(pending, frame, t4) == DJLINK_TIME_VALID;
}

static inline bool djlink_time_request_valid(const djlink_time_frame_t *frame, uint32_t session, uint32_t last_sequence)
{
    return frame->kind == DJLINK_TIME_REQ && frame->session == session && frame->sequence > last_sequence;
}
