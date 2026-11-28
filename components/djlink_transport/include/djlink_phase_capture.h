#pragma once
#include "djlink_sync_v3.h"
#include "djlink_follow.h"
/* Central single owner. All musical anchors are expressed in Central seconds;
 * target_reference/bpm are explicitly converted into Follower seconds. */
typedef struct {
    uint32_t session,generation,token,master_generation,master_token,master_epoch,pre_epoch,capture_id;
    uint64_t eligible_us,last_master_us;
    djlink_sync_v3_t phase;
    djlink_sync_v3_result_t applied;
    bool terminal;
} djlink_phase_capture_t;
typedef struct {
    djlink_sync_v3_t master,follower;
    djlink_follow_anchor_t master_anchor,follower_anchor;
    uint64_t now_us,follower_now_us,target_reference_us;
    uint64_t target_observed_us; /* Optional evaluated-target key; zero keeps legacy master key. */
    uint32_t target_phase_q32;
    double target_bpm;
    bool phase_allowed;
    uint32_t capture_id; /* Zero retains the legacy initial-only protocol. */
    bool no_capture; /* No movement grant; do not create PHASE. */
} djlink_phase_capture_input_t;
/* Returns NONE/PHASE with a valid MASTER header. Does not refresh a target
 * deadline when the MASTER observation is unchanged. APPLIED requires matching
 * identity. Post-context and operating/base-rate ownership belong to Central. */
djlink_sync_v3_t djlink_phase_capture_step(djlink_phase_capture_t *,const djlink_phase_capture_input_t *);
