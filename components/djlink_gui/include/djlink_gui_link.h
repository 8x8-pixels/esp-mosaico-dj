#pragma once
#include "djlink_rate_observation.h"
#include "djlink_ui_snapshot.h"
#include "djlink_sync_v3.h"
#include "djlink_phase_mailbox.h"
#include "djlink_ui_sync_trace.h"

typedef struct {
    djlink_ui_link_state_t state;
    djlink_ui_sync_state_t sync;
    uint32_t attempt; // Nonzero, never reused while a GUI decision may remain queued.
    uint8_t peer[6];
    uint32_t sync_token, track_generation;
    unsigned sync_rate_ppm, sync_base_rate_ppm;
    uint64_t command_expires_us;
    bool has_phase;
    djlink_sync_v3_t phase_command;
    djlink_phase_detail_t phase_detail;
    uint32_t result_ack,revision_ack,state_ack;
    djlink_ui_sync_command_diag_t diagnostic;
} djlink_gui_link_view_t;

enum {
    DJLINK_LOSS_PEER = 1, DJLINK_LOSS_CLOCK = 2, DJLINK_LOSS_MAPPING = 4,
    DJLINK_LOSS_MASTER_ANCHOR = 8, DJLINK_LOSS_FOLLOWER_ANCHOR = 16,
    DJLINK_LOSS_MASTER_STOP = 32, DJLINK_LOSS_FOLLOWER_STOP = 64,
    DJLINK_LOSS_AGE = 128, DJLINK_LOSS_GAP = 256,
    DJLINK_LOSS_MASTER_CONTEXT = 512, DJLINK_LOSS_FOLLOWER_CONTEXT = 1024,
    DJLINK_LOSS_RANGE = 2048, DJLINK_LOSS_PHASE = 4096,
    DJLINK_LOSS_IDENTITY = 8192, DJLINK_LOSS_ROLE = 16384, DJLINK_LOSS_EVALUATION = 32768
};
typedef struct {
    uint64_t at_us;
    uint32_t session, token, master_generation, master_epoch, follower_generation, follower_epoch;
    unsigned conditions, kind, state, controller_operating, master_flags, follower_flags;
    int32_t error_us, master_age_us, follower_age_us;
    unsigned error_valid, clock_ready, peer_fresh;
    unsigned follower_local;
} djlink_gui_sync_context_t;
// Clock owner value-copy only; main owns formatting. False means unavailable/full.
bool djlink_gui_sync_context_publish(const djlink_gui_sync_context_t *context);
typedef struct {
    uint64_t local_us;
    uint32_t generation, sync_token, phase_q32, native_bpm_x100;
    uint32_t anchor_sequence,transport_epoch;
    uint32_t pcm_epoch;
    unsigned rate_ppm;
    bool playing, phase_valid, sync_requested, source_changing; /* Audio fields are UI telemetry; transport queries Audio directly. */
    djlink_rate_observation_t rate_observation;
    bool has_phase_result;
    djlink_sync_v3_t phase_result;
    djlink_phase_detail_t phase_detail;
} djlink_gui_deck_view_t;
bool djlink_gui_deck_view(djlink_gui_deck_view_t *view);
typedef struct { uint32_t attempt; bool approved; } djlink_gui_link_decision_t;
// Task context, GUI initialized. Latest status overwrites previous pending status.
// Stop publishers/consumers before runtime_destroy; queue lifetime is not reference counted.
bool djlink_gui_link_publish(const djlink_gui_link_view_t *view);
// Communication owner consumes decisions and checks its current attempt/peer.
bool djlink_gui_link_decision(djlink_gui_link_decision_t *decision);
