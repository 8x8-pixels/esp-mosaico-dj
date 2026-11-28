#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "djlink_deck.h"

#define DJLINK_DECK_APP_QUEUE_LENGTH 4

typedef enum {
    DJLINK_DECK_APP_RESULT_KNOWN = 1,
    DJLINK_DECK_APP_RESULT_UNKNOWN,
} djlink_deck_app_result_status_t;

typedef struct {
    uint32_t opcode;
    uint32_t target;
    uint64_t argument;
} djlink_deck_app_request_t;

typedef struct {
    uint32_t token;
    uint32_t status;
    djlink_deck_result_t result;
} djlink_deck_app_result_t;

typedef struct {
    uint32_t session;
    uint32_t generation;
    uint32_t publish_sequence;
    uint64_t published_local_us;
    bool connected;
    bool synchronized;
    bool has_staged;
    uint64_t staged_local_effective_us;
    djlink_deck_snapshot_t active;
    djlink_deck_snapshot_t staged;
    uint32_t request_queue_drop;
    uint32_t result_queue_drop;
    uint32_t late_count;
    uint32_t resync_count;
} djlink_deck_app_view_t;

bool djlink_deck_app_request_valid(const djlink_deck_app_request_t *request);
bool djlink_deck_app_prepare(const djlink_deck_app_request_t *request, uint32_t request_sequence,
                             const djlink_deck_snapshot_t *active, djlink_deck_request_t *prepared);
bool djlink_deck_app_view_valid(const djlink_deck_app_view_t *view);
