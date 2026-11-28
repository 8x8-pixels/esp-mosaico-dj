#include <limits.h>
#include "djlink_audio_timeline.h"

#define AUDIO_MINUTE_MILLI_US 60000000000ULL
#define AUDIO_CORRECTION_SCALE 1000000000ULL

static bool add_u64(uint64_t first, uint64_t second, uint64_t *result)
{
    if (result == NULL || second > UINT64_MAX - first) { return false; }
    *result = first + second;
    return true;
}

static bool mul_div(uint64_t value, uint64_t factor, uint64_t divisor,
                    uint64_t *quotient, uint64_t *remainder)
{
    if (quotient == NULL || divisor == 0 || divisor > UINT64_MAX / 3) { return false; }
    uint64_t whole = value / divisor, fraction = value % divisor, result = 0, rest = 0;
    for (unsigned bit = 64; bit != 0; --bit) {
        uint64_t selected = (factor >> (bit - 1)) & 1;
        uint64_t combined = rest * 2 + selected * fraction;
        if (result > UINT64_MAX / 2) { return false; }
        result *= 2;
        if (selected && whole > UINT64_MAX - result) { return false; }
        result += selected * whole;
        uint64_t carry = combined / divisor;
        if (carry > UINT64_MAX - result) { return false; }
        result += carry;
        rest = combined % divisor;
    }
    *quotient = result;
    if (remainder != NULL) { *remainder = rest; }
    return true;
}

static bool config_valid(const djlink_audio_config_t *config)
{
    return config != NULL && config->output_rate_hz != 0 && config->source_rate_hz != 0 &&
        config->native_bpm_milli != 0 && config->frames_per_beat != 0 && config->track_frames != 0 &&
        config->frames_per_beat == config->track_frames &&
        (uint64_t)config->frames_per_beat * config->native_bpm_milli ==
            (uint64_t)config->source_rate_hz * 60000ULL;
}

static bool snapshot_valid(const djlink_audio_snapshot_t *snapshot)
{
    return snapshot != NULL && snapshot->session != 0 && snapshot->generation != 0 &&
        snapshot->revision != 0 && snapshot->epoch != 0 && snapshot->bpm_milli >= 40000 &&
        snapshot->bpm_milli <= 230000 &&
        snapshot->sample_clock_correction_ppb >= -DJLINK_AUDIO_MAX_CLOCK_CORRECTION_PPB &&
        snapshot->sample_clock_correction_ppb <= DJLINK_AUDIO_MAX_CLOCK_CORRECTION_PPB;
}

bool djlink_audio_timeline_init(djlink_audio_timeline_t *timeline,
                                const djlink_audio_config_t *config)
{
    if (timeline == NULL || !config_valid(config)) { return false; }
    *timeline = (djlink_audio_timeline_t){.config = *config};
    return true;
}

bool djlink_audio_timeline_apply(djlink_audio_timeline_t *timeline,
                                 const djlink_audio_snapshot_t *snapshot)
{
    if (timeline == NULL || !config_valid(&timeline->config) || !snapshot_valid(snapshot)) { return false; }
    if (timeline->initialized && snapshot->session == timeline->snapshot.session &&
        snapshot->generation == timeline->snapshot.generation &&
        (snapshot->revision < timeline->snapshot.revision ||
         (snapshot->revision > timeline->snapshot.revision &&
          snapshot->effective_output_frame < timeline->snapshot.effective_output_frame))) { return false; }
    timeline->snapshot = *snapshot;
    timeline->initialized = true;
    return true;
}

bool djlink_audio_source_frame(const djlink_audio_config_t *config, uint64_t position_q32,
                               uint64_t *source_frame_q32)
{
    if (!config_valid(config) || source_frame_q32 == NULL) { return false; }
    uint64_t beat_fraction = position_q32 % DJLINK_AUDIO_Q32;
    uint64_t frame = beat_fraction * config->frames_per_beat;
    uint64_t loop_q32 = (uint64_t)config->track_frames * DJLINK_AUDIO_Q32;
    *source_frame_q32 = frame % loop_q32;
    return true;
}

bool djlink_audio_timeline_position(const djlink_audio_timeline_t *timeline,
                                    uint64_t output_frame, uint64_t *position_q32,
                                    uint64_t *source_frame_q32)
{
    if (timeline == NULL || !timeline->initialized || position_q32 == NULL || source_frame_q32 == NULL ||
        output_frame < timeline->snapshot.effective_output_frame) { return false; }
    uint64_t position = timeline->snapshot.position_q32;
    if (timeline->snapshot.playing) {
        uint64_t rate = AUDIO_CORRECTION_SCALE + timeline->snapshot.sample_clock_correction_ppb;
        uint64_t divisor = (uint64_t)timeline->config.output_rate_hz * 60000ULL;
        if (divisor > UINT64_MAX / rate) { return false; }
        divisor *= rate;
        uint64_t factor = (uint64_t)timeline->snapshot.bpm_milli * AUDIO_CORRECTION_SCALE;
        uint64_t beats, remainder, fraction;
        if (!mul_div(output_frame - timeline->snapshot.effective_output_frame, factor, divisor,
                     &beats, &remainder) ||
            beats > UINT32_MAX || !mul_div(remainder, DJLINK_AUDIO_Q32, divisor, &fraction, NULL) ||
            beats > UINT64_MAX / DJLINK_AUDIO_Q32) { return false; }
        uint64_t delta = beats * DJLINK_AUDIO_Q32;
        if (!add_u64(delta, fraction, &delta) || !add_u64(position, delta, &position)) { return false; }
    }
    if (!djlink_audio_source_frame(&timeline->config, position, source_frame_q32)) { return false; }
    *position_q32 = position;
    return true;
}

bool djlink_audio_frame_at_local_time(uint64_t anchor_local_us, uint64_t anchor_output_frame,
                                      uint64_t target_local_us, uint32_t output_rate_hz,
                                      uint64_t *output_frame)
{
    if (output_frame == NULL || output_rate_hz == 0 || target_local_us < anchor_local_us) { return false; }
    uint64_t frames, remainder;
    if (!mul_div(target_local_us - anchor_local_us, output_rate_hz, 1000000, &frames, &remainder)) {
        return false;
    }
    if (remainder != 0 && frames == UINT64_MAX) { return false; }
    if (remainder != 0) { ++frames; }
    return add_u64(anchor_output_frame, frames, output_frame);
}

bool djlink_audio_transition_offset(uint64_t block_first_frame, size_t block_frames,
                                    uint64_t transition_frame, size_t *offset)
{
    if (offset == NULL || block_frames > UINT64_MAX - block_first_frame) { return false; }
    uint64_t block_end = block_first_frame + block_frames;
    if (transition_frame <= block_first_frame) { *offset = 0; }
    else if (transition_frame >= block_end) { *offset = block_frames; }
    else { *offset = (size_t)(transition_frame - block_first_frame); }
    return true;
}

int16_t djlink_audio_linear_sample(int16_t first, int16_t second, uint32_t fraction_q32)
{
    int64_t difference = (int32_t)second - first;
    int64_t scaled = difference * fraction_q32;
    int64_t adjustment = scaled >= 0 ? (int64_t)1 << 31 : -((int64_t)1 << 31);
    int64_t value = first + (scaled + adjustment) / (int64_t)DJLINK_AUDIO_Q32;
    if (value > INT16_MAX) { return INT16_MAX; }
    if (value < INT16_MIN) { return INT16_MIN; }
    return (int16_t)value;
}
