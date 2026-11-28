#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DJLINK_DECK_VERSION 4
#define DJLINK_DECK_CAPABILITIES 15
#define DJLINK_DECK_MIN_MTU 123
#define DJLINK_DECK_BEAT 5
#define DJLINK_DECK_INVALIDATE 6
#define DJLINK_DECK_REQUEST 7
#define DJLINK_DECK_SNAPSHOT 8
#define DJLINK_DECK_RESULT 9
#define DJLINK_DECK_ACK 10
#define DJLINK_DECK_HISTORY 16
#define DJLINK_DECK_MIN_BPM 40000U
#define DJLINK_DECK_MAX_BPM 230000U
#define DJLINK_DECK_LEAD_US 2000000ULL
#define DJLINK_DECK_STAGE_US 100000ULL
#define DJLINK_DECK_APPLY_LATE_US 5000ULL

typedef enum {
    DJLINK_DECK_PLAY = 1, DJLINK_DECK_PAUSE, DJLINK_DECK_CUE_SET, DJLINK_DECK_CUE_GOTO,
    DJLINK_DECK_QUANTIZE, DJLINK_DECK_TEMPO, DJLINK_DECK_MASTER,
} djlink_deck_opcode_t;

typedef enum {
    DJLINK_DECK_ACCEPTED, DJLINK_DECK_NO_CHANGE, DJLINK_DECK_BUSY, DJLINK_DECK_NOT_READY,
    DJLINK_DECK_UNAUTHORIZED, DJLINK_DECK_STALE_REVISION, DJLINK_DECK_BAD_VALUE,
    DJLINK_DECK_OLD_REQUEST, DJLINK_DECK_CONFLICT, DJLINK_DECK_TOO_LATE,
} djlink_deck_result_code_t;

typedef enum {
    DJLINK_DECK_SCHEDULED = 1, DJLINK_DECK_CURRENT, DJLINK_DECK_SESSION_RESET,
} djlink_deck_snapshot_kind_t;

typedef enum {
    DJLINK_DECK_STAGED = 1, DJLINK_DECK_APPLIED, DJLINK_DECK_RESYNC_REQUIRED,
} djlink_deck_ack_status_t;

typedef struct {
    uint32_t request_seq, expected_revision, opcode, target;
    uint64_t argument;
} djlink_deck_request_t;

typedef struct {
    uint32_t bits;
    uint64_t position_q32, cue_q32;
} djlink_deck_record_t;

typedef struct {
    uint32_t revision, epoch, leader, bpm_milli;
    uint64_t effective_master_us, effective_slave_us, grid_index, grid_master_us;
    uint32_t origin, request_seq;
    djlink_deck_record_t decks[2];
    uint32_t kind;
} djlink_deck_snapshot_t;

typedef struct {
    uint32_t request_seq, revision, code;
    uint64_t effective_master_us;
} djlink_deck_result_t;

typedef struct {
    uint32_t revision, status;
    uint64_t local_applied_us;
} djlink_deck_ack_t;

typedef struct {
    uint32_t epoch, bpm_milli, model_sequence, reason;
    uint64_t beat_index, master_us, slave_us, period_q16, valid_until_us, projected_at_us;
} djlink_deck_beat_t;

typedef struct {
    uint32_t type, sender, session, sequence;
    union {
        djlink_deck_request_t request;
        djlink_deck_snapshot_t snapshot;
        djlink_deck_result_t result;
        djlink_deck_ack_t ack;
        djlink_deck_beat_t beat;
    } body;
} djlink_deck_frame_t;

typedef struct {
    uint32_t session, generation;
    bool connected, clock_valid;
    uint64_t master_now_us, slave_now_us;
    uint64_t mapped_master_us, mapped_slave_us, master_valid_until_us, slave_valid_until_us;
    uint64_t armed_master_us, armed_slave_us;
} djlink_deck_context_t;

typedef struct {
    bool used;
    uint32_t sender;
    djlink_deck_request_t request;
    djlink_deck_result_t result;
} djlink_deck_history_t;

typedef struct {
    uint32_t session, generation, highest_request[2];
    uint32_t receive_sequence;
    bool connected, pending, awaiting_peer, peer_applied, synchronized;
    djlink_deck_snapshot_t active, staged;
    djlink_deck_history_t history[DJLINK_DECK_HISTORY];
    unsigned history_next;
} djlink_deck_coordinator_t;

typedef struct {
    uint32_t session, generation, receive_sequence;
    uint64_t staged_valid_until_us;
    bool connected, pending, synchronized;
    djlink_deck_snapshot_t active, staged;
} djlink_deck_follower_t;

size_t djlink_deck_frame_size(uint32_t type);
bool djlink_deck_parse_line(const char *line, size_t length, uint32_t sender,
                            djlink_deck_request_t *request, bool *status);
bool djlink_deck_mtu_supported(uint16_t mtu);
bool djlink_deck_encode(uint8_t *bytes, size_t capacity, const djlink_deck_frame_t *frame);
bool djlink_deck_decode(const uint8_t *bytes, size_t length, djlink_deck_frame_t *frame);
bool djlink_deck_period(uint32_t bpm_milli, int32_t drift_ppb, int32_t slew_us, uint64_t *period_q16);
bool djlink_deck_grid_at(const djlink_deck_snapshot_t *state, uint64_t index, uint64_t *master_us);
bool djlink_deck_grid_next(const djlink_deck_snapshot_t *state, uint64_t earliest_us,
                           uint64_t *index, uint64_t *master_us);
bool djlink_deck_projection_target(const djlink_deck_snapshot_t *state, uint64_t now_us,
                                   uint64_t valid_until_us, uint64_t *index, uint64_t *master_us);
bool djlink_deck_transition_at(const djlink_deck_snapshot_t *previous, const djlink_deck_snapshot_t *next,
                               uint64_t index, uint64_t *master_us);
bool djlink_deck_position(const djlink_deck_snapshot_t *state, unsigned deck, uint64_t master_us,
                          uint64_t *position_q32);
bool djlink_deck_effective(const djlink_deck_snapshot_t *state, const djlink_deck_request_t *request,
                           uint64_t now_us, uint64_t *master_us);
bool djlink_deck_rise_safe(uint64_t now_us, uint64_t last_rise_us, uint64_t candidate_us,
                           uint64_t valid_until_us);
void djlink_deck_coordinator_init(djlink_deck_coordinator_t *coordinator, uint32_t session,
                                 uint32_t generation, uint64_t grid_master_us, uint64_t grid_index);
void djlink_deck_coordinator_disconnect(djlink_deck_coordinator_t *coordinator);
void djlink_deck_coordinator_bind(djlink_deck_coordinator_t *coordinator, uint32_t session, uint32_t generation);
bool djlink_deck_reset_plan(djlink_deck_coordinator_t *coordinator, const djlink_deck_context_t *context);
djlink_deck_result_t djlink_deck_request(djlink_deck_coordinator_t *coordinator, uint32_t sender,
                                        const djlink_deck_request_t *request,
                                        const djlink_deck_context_t *context, bool *duplicate);
bool djlink_deck_coordinator_apply(djlink_deck_coordinator_t *coordinator, uint64_t master_now_us);
bool djlink_deck_reject_staged(djlink_deck_coordinator_t *coordinator, djlink_deck_result_t *result);
bool djlink_deck_coordinator_ack(djlink_deck_coordinator_t *coordinator, const djlink_deck_frame_t *frame,
                                 uint32_t generation);
bool djlink_deck_current(djlink_deck_coordinator_t *coordinator, const djlink_deck_context_t *context,
                         djlink_deck_snapshot_t *snapshot);
void djlink_deck_follower_init(djlink_deck_follower_t *follower, uint32_t session, uint32_t generation);
void djlink_deck_follower_disconnect(djlink_deck_follower_t *follower);
void djlink_deck_follower_bind(djlink_deck_follower_t *follower, uint32_t session, uint32_t generation);
djlink_deck_ack_status_t djlink_deck_follower_stage(djlink_deck_follower_t *follower,
                                                  const djlink_deck_frame_t *frame,
                                                  const djlink_deck_context_t *context);
djlink_deck_ack_status_t djlink_deck_follower_apply(djlink_deck_follower_t *follower,
                                                  const djlink_deck_context_t *context);
