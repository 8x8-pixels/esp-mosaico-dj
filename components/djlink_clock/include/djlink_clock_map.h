#pragma once
#include <stdbool.h>
#include "djlink_clock_sample.h"

#define DJLINK_CLOCK_MAP_POINTS 64u
#define DJLINK_CLOCK_MAP_WINDOW_US 16000000ULL
#define DJLINK_CLOCK_MAP_RTT_US 60000u
#define DJLINK_CLOCK_MAP_INITIAL_SPAN_US 500000ULL
#define DJLINK_CLOCK_MAP_SLOPE_SPAN_US 8000000ULL
#define DJLINK_CLOCK_MAP_RECENT_US 2000000ULL

typedef struct {
    uint64_t tx_us,rx_us,master_mid,peer_mid;
    uint32_t rtt_us;
    bool master_half,peer_half;
} djlink_clock_map_point_t;
typedef struct {
    uint32_t session,observations,rejected;
    uint64_t master_ref_us,peer_ref_us,fit_us,sample_us,window_start_us,span_us,age_us;
    double a,correction_us,residual_us;
    unsigned points,used,min_rtt_us;
    bool available;
} djlink_clock_map_estimate_t;
/* One owner, one sample window and one affine map. Numeric scratch is BSS-owned,
 * never a second estimator. No allocation, SDK lock, logging or quality states. */
typedef struct {
    djlink_clock_map_point_t points[DJLINK_CLOCK_MAP_POINTS];
    double x[DJLINK_CLOCK_MAP_POINTS],y[DJLINK_CLOCK_MAP_POINTS],scratch[DJLINK_CLOCK_MAP_POINTS];
    bool inlier[DJLINK_CLOCK_MAP_POINTS];
    djlink_clock_map_estimate_t estimate;
    uint64_t last_t1,last_t2,last_t4;
    uint32_t sequence;
    unsigned count;
} djlink_clock_map_t;
void djlink_clock_map_reset(djlink_clock_map_t *,uint32_t session);
/* True means a frame/RTT-admissible point, not that the fit changed. */
bool djlink_clock_map_add(djlink_clock_map_t *,const djlink_clock_sample_t *);
djlink_clock_map_estimate_t djlink_clock_map_snapshot(const djlink_clock_map_t *,uint64_t now);
/* Fresh input requirement for Hard targets only. It does not reset availability. */
bool djlink_clock_map_recent(const djlink_clock_map_estimate_t *);
bool djlink_clock_map_to_master(const djlink_clock_map_estimate_t *,uint64_t peer_us,double *master_us);
bool djlink_clock_map_to_peer(const djlink_clock_map_estimate_t *,uint64_t master_us,double *peer_us);
bool djlink_clock_map_age(const djlink_clock_map_estimate_t *,uint64_t peer_us,uint64_t now,double *age_us);
