#pragma once

// Manual fader sensitivity is independent of the engine/SYNC operating range.
#define DJLINK_MANUAL_RATE_MIN 840u
#define DJLINK_MANUAL_RATE_MAX 1160u
// PICOLA's slow splice produces 2 periods and fast splice 1 period per cycle.
// cycle_output >= splice_frames gives the inclusive 0.5x..2x operating bound.
#define DJLINK_ENGINE_RATE_MIN 500u
#define DJLINK_ENGINE_RATE_MAX 2000u
#define DJLINK_RATE_UNITY_PPM 1000000u
#define DJLINK_ENGINE_RATE_MIN_PPM 500000u
#define DJLINK_ENGINE_RATE_MAX_PPM 2000000u
