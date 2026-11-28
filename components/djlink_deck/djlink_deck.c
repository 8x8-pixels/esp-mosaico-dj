#include <limits.h>
#include <string.h>
#include "djlink_deck.h"
#include "djlink_protocol.h"

#define DECK_MINUTE_US 60000000000ULL
#define DECK_Q32 4294967296ULL

static bool add_limit(uint64_t base, uint64_t delta, uint64_t limit, uint64_t *output)
{
    if (base > limit || delta > limit - base) { return false; }
    *output = base + delta;
    return true;
}

static bool mul_div(uint64_t value, uint64_t factor, uint64_t divisor,
                    uint64_t *quotient, uint64_t *remainder)
{
    if (divisor == 0 || divisor > UINT64_MAX / 3) { return false; }
    uint64_t whole = value / divisor, fraction = value % divisor, result = 0, rest = 0;
    for (unsigned bit = 64; bit != 0; --bit) {
        uint64_t selected = (factor >> (bit - 1)) & 1;
        uint64_t combined = rest * 2 + selected * fraction;
        uint64_t carry = combined / divisor;
        if (result > UINT64_MAX / 2) { return false; }
        result *= 2;
        if (!add_limit(result, selected * whole, UINT64_MAX, &result) ||
            !add_limit(result, carry, UINT64_MAX, &result)) { return false; }
        rest = combined % divisor;
    }
    *quotient = result;
    if (remainder != NULL) { *remainder = rest; }
    return true;
}

static void put64(uint8_t *bytes, uint64_t value)
{
    for (unsigned index = 0; index < 8; ++index) { bytes[index] = (uint8_t)(value >> (index * 8)); }
}

static uint64_t get64(const uint8_t *bytes)
{
    uint64_t value = 0;
    for (unsigned index = 0; index < 8; ++index) { value |= (uint64_t)bytes[index] << (index * 8); }
    return value;
}

static bool valid_bpm(uint32_t bpm)
{
    return bpm >= DJLINK_DECK_MIN_BPM && bpm <= DJLINK_DECK_MAX_BPM;
}

static bool request_valid(const djlink_deck_request_t *request)
{
    if (request->request_seq == 0 || request->expected_revision == 0 ||
        request->opcode < DJLINK_DECK_PLAY || request->opcode > DJLINK_DECK_MASTER) { return false; }
    if (request->opcode == DJLINK_DECK_TEMPO) {
        return request->target == 0 && request->argument <= UINT32_MAX && valid_bpm((uint32_t)request->argument);
    }
    if (request->opcode == DJLINK_DECK_MASTER) {
        return request->target == 0 && (request->argument == 1 || request->argument == 2);
    }
    return (request->target == 1 || request->target == 2) &&
        (request->opcode == DJLINK_DECK_QUANTIZE ? request->argument <= 1 : request->argument == 0);
}

static bool snapshot_valid(const djlink_deck_snapshot_t *state)
{
    if (state->revision == 0 || state->epoch == 0 || (state->leader != 1 && state->leader != 2) ||
        !valid_bpm(state->bpm_milli) || state->effective_master_us > INT64_MAX ||
        state->effective_slave_us > INT64_MAX || state->grid_master_us > state->effective_master_us ||
        state->grid_index == UINT64_MAX || state->kind < DJLINK_DECK_SCHEDULED ||
        state->kind > DJLINK_DECK_SESSION_RESET) { return false; }
    for (unsigned index = 0; index < 2; ++index) {
        if (state->decks[index].bits & ~3U) { return false; }
    }
    if (state->kind == DJLINK_DECK_SESSION_RESET) {
        return state->revision == 1 && state->epoch == 1 && state->leader == 1 && state->bpm_milli == 120000 &&
            state->origin == 0 && state->request_seq == 0 && state->decks[0].bits == 2 &&
            state->decks[1].bits == 2 && state->decks[0].position_q32 == 0 &&
            state->decks[1].position_q32 == 0 && state->decks[0].cue_q32 == 0 && state->decks[1].cue_q32 == 0;
    }
    return (state->origin == 1 || state->origin == 2) && state->request_seq != 0;
}

size_t djlink_deck_frame_size(uint32_t type)
{
    switch (type) {
    case DJLINK_DECK_BEAT: return 80;
    case DJLINK_DECK_INVALIDATE: return 24;
    case DJLINK_DECK_REQUEST: return 64;
    case DJLINK_DECK_SNAPSHOT: return 120;
    case DJLINK_DECK_RESULT: case DJLINK_DECK_ACK: return 40;
    default: return 0;
    }
}

bool djlink_deck_mtu_supported(uint16_t mtu)
{
    return mtu >= DJLINK_DECK_MIN_MTU;
}

static bool frame_valid(const djlink_deck_frame_t *frame)
{
    if (frame == NULL || frame->session == 0 || frame->sequence == 0 ||
        (frame->sender != 1 && frame->sender != 2)) { return false; }
    switch (frame->type) {
    case DJLINK_DECK_BEAT: {
        const djlink_deck_beat_t *beat = &frame->body.beat;
        uint64_t minimum, maximum;
        return frame->sender == 1 && beat->epoch != 0 && beat->model_sequence != 0 &&
            beat->beat_index != UINT64_MAX && beat->master_us <= INT64_MAX && beat->valid_until_us <= INT64_MAX &&
            beat->projected_at_us < beat->slave_us && beat->slave_us < beat->valid_until_us &&
            djlink_deck_period(beat->bpm_milli, 500000, 0, &minimum) &&
            djlink_deck_period(beat->bpm_milli, -500000, 0, &maximum) &&
            beat->period_q16 >= minimum && beat->period_q16 <= maximum;
    }
    case DJLINK_DECK_INVALIDATE:
        return frame->sender == 1 && frame->body.beat.epoch != 0 &&
            (frame->body.beat.reason == 1 || frame->body.beat.reason == 2);
    case DJLINK_DECK_REQUEST: return request_valid(&frame->body.request);
    case DJLINK_DECK_SNAPSHOT: return frame->sender == 1 && snapshot_valid(&frame->body.snapshot);
    case DJLINK_DECK_RESULT:
        return frame->sender == 1 && frame->body.result.request_seq != 0 && frame->body.result.revision != 0 &&
            frame->body.result.code <= DJLINK_DECK_TOO_LATE && frame->body.result.effective_master_us <= INT64_MAX &&
            (frame->body.result.code == DJLINK_DECK_ACCEPTED ? frame->body.result.effective_master_us != 0 :
             frame->body.result.effective_master_us == 0);
    case DJLINK_DECK_ACK:
        return frame->sender == 2 && frame->body.ack.revision != 0 &&
            frame->body.ack.status >= DJLINK_DECK_STAGED && frame->body.ack.status <= DJLINK_DECK_RESYNC_REQUIRED &&
            frame->body.ack.local_applied_us <= INT64_MAX &&
            (frame->body.ack.status == DJLINK_DECK_APPLIED ? frame->body.ack.local_applied_us != 0 :
             frame->body.ack.local_applied_us == 0);
    default: return false;
    }
}

bool djlink_deck_encode(uint8_t *bytes, size_t capacity, const djlink_deck_frame_t *frame)
{
    if (bytes == NULL || !frame_valid(frame)) { return false; }
    size_t length = djlink_deck_frame_size(frame->type);
    if (capacity < length) { return false; }
    memset(bytes, 0, length);
    bytes[0] = 'D'; bytes[1] = 'J'; bytes[2] = DJLINK_DECK_VERSION; bytes[3] = (uint8_t)frame->type;
    djlink_put_u32(bytes + 4, frame->sender); djlink_put_u32(bytes + 8, frame->session);
    djlink_put_u32(bytes + 12, frame->sequence);
    if (frame->type == DJLINK_DECK_BEAT || frame->type == DJLINK_DECK_INVALIDATE) {
        const djlink_deck_beat_t *beat = &frame->body.beat;
        djlink_put_u32(bytes + 16, beat->epoch);
        if (frame->type == DJLINK_DECK_INVALIDATE) { djlink_put_u32(bytes + 20, beat->reason); }
        else {
            djlink_put_u32(bytes + 20, beat->bpm_milli); put64(bytes + 24, beat->beat_index);
            put64(bytes + 32, beat->master_us); put64(bytes + 40, beat->slave_us);
            put64(bytes + 48, beat->period_q16); put64(bytes + 56, beat->valid_until_us);
            put64(bytes + 64, beat->projected_at_us); djlink_put_u32(bytes + 72, beat->model_sequence);
        }
    } else if (frame->type == DJLINK_DECK_REQUEST) {
        const djlink_deck_request_t *request = &frame->body.request;
        djlink_put_u32(bytes + 16, request->request_seq); djlink_put_u32(bytes + 20, request->expected_revision);
        djlink_put_u32(bytes + 24, request->opcode); djlink_put_u32(bytes + 28, request->target);
        put64(bytes + 32, request->argument);
    } else if (frame->type == DJLINK_DECK_SNAPSHOT) {
        const djlink_deck_snapshot_t *state = &frame->body.snapshot;
        djlink_put_u32(bytes + 16, state->revision); djlink_put_u32(bytes + 20, state->epoch);
        djlink_put_u32(bytes + 24, state->leader); djlink_put_u32(bytes + 28, state->bpm_milli);
        put64(bytes + 32, state->effective_master_us); put64(bytes + 40, state->effective_slave_us);
        put64(bytes + 48, state->grid_index); put64(bytes + 56, state->grid_master_us);
        djlink_put_u32(bytes + 64, state->origin); djlink_put_u32(bytes + 68, state->request_seq);
        for (unsigned index = 0; index < 2; ++index) {
            size_t offset = 72 + index * 20;
            djlink_put_u32(bytes + offset, state->decks[index].bits);
            put64(bytes + offset + 4, state->decks[index].position_q32);
            put64(bytes + offset + 12, state->decks[index].cue_q32);
        }
        djlink_put_u32(bytes + 112, state->kind);
    } else if (frame->type == DJLINK_DECK_RESULT) {
        djlink_put_u32(bytes + 16, frame->body.result.request_seq);
        djlink_put_u32(bytes + 20, frame->body.result.revision);
        djlink_put_u32(bytes + 24, frame->body.result.code);
        put64(bytes + 32, frame->body.result.effective_master_us);
    } else {
        djlink_put_u32(bytes + 16, frame->body.ack.revision);
        djlink_put_u32(bytes + 20, frame->body.ack.status);
        put64(bytes + 24, frame->body.ack.local_applied_us);
    }
    return true;
}

bool djlink_deck_decode(const uint8_t *bytes, size_t length, djlink_deck_frame_t *frame)
{
    if (bytes == NULL || frame == NULL || length < 16 || bytes[0] != 'D' || bytes[1] != 'J' ||
        bytes[2] != DJLINK_DECK_VERSION || djlink_deck_frame_size(bytes[3]) != length) { return false; }
    djlink_deck_frame_t decoded = {.type = bytes[3], .sender = djlink_get_u32(bytes + 4),
        .session = djlink_get_u32(bytes + 8), .sequence = djlink_get_u32(bytes + 12)};
    if (decoded.type == DJLINK_DECK_BEAT || decoded.type == DJLINK_DECK_INVALIDATE) {
        djlink_deck_beat_t *beat = &decoded.body.beat;
        beat->epoch = djlink_get_u32(bytes + 16);
        if (decoded.type == DJLINK_DECK_INVALIDATE) { beat->reason = djlink_get_u32(bytes + 20); }
        else {
            beat->bpm_milli = djlink_get_u32(bytes + 20); beat->beat_index = get64(bytes + 24);
            beat->master_us = get64(bytes + 32); beat->slave_us = get64(bytes + 40);
            beat->period_q16 = get64(bytes + 48); beat->valid_until_us = get64(bytes + 56);
            beat->projected_at_us = get64(bytes + 64); beat->model_sequence = djlink_get_u32(bytes + 72);
        }
    } else if (decoded.type == DJLINK_DECK_REQUEST) {
        decoded.body.request = (djlink_deck_request_t){.request_seq = djlink_get_u32(bytes + 16),
            .expected_revision = djlink_get_u32(bytes + 20), .opcode = djlink_get_u32(bytes + 24),
            .target = djlink_get_u32(bytes + 28), .argument = get64(bytes + 32)};
    } else if (decoded.type == DJLINK_DECK_SNAPSHOT) {
        djlink_deck_snapshot_t *state = &decoded.body.snapshot;
        state->revision = djlink_get_u32(bytes + 16); state->epoch = djlink_get_u32(bytes + 20);
        state->leader = djlink_get_u32(bytes + 24); state->bpm_milli = djlink_get_u32(bytes + 28);
        state->effective_master_us = get64(bytes + 32); state->effective_slave_us = get64(bytes + 40);
        state->grid_index = get64(bytes + 48); state->grid_master_us = get64(bytes + 56);
        state->origin = djlink_get_u32(bytes + 64); state->request_seq = djlink_get_u32(bytes + 68);
        for (unsigned index = 0; index < 2; ++index) {
            size_t offset = 72 + index * 20;
            state->decks[index] = (djlink_deck_record_t){.bits = djlink_get_u32(bytes + offset),
                .position_q32 = get64(bytes + offset + 4), .cue_q32 = get64(bytes + offset + 12)};
        }
        state->kind = djlink_get_u32(bytes + 112);
    } else if (decoded.type == DJLINK_DECK_RESULT) {
        decoded.body.result = (djlink_deck_result_t){.request_seq = djlink_get_u32(bytes + 16),
            .revision = djlink_get_u32(bytes + 20), .code = djlink_get_u32(bytes + 24),
            .effective_master_us = get64(bytes + 32)};
    } else {
        decoded.body.ack = (djlink_deck_ack_t){.revision = djlink_get_u32(bytes + 16),
            .status = djlink_get_u32(bytes + 20), .local_applied_us = get64(bytes + 24)};
    }
    uint8_t canonical[120];
    if (!djlink_deck_encode(canonical, sizeof(canonical), &decoded) || memcmp(bytes, canonical, length) != 0) {
        return false;
    }
    *frame = decoded;
    return true;
}

bool djlink_deck_period(uint32_t bpm_milli, int32_t drift_ppb, int32_t slew_us, uint64_t *period_q16)
{
    if (period_q16 == NULL || !valid_bpm(bpm_milli) || drift_ppb < -500000 || drift_ppb > 500000 ||
        slew_us < -1000 || slew_us > 1000) { return false; }
    uint64_t period, remainder, divisor = (uint64_t)bpm_milli * (uint64_t)(1000000000 + drift_ppb);
    if (!mul_div(DECK_MINUTE_US * 65536, 1000000000, divisor, &period, &remainder)) { return false; }
    if (remainder >= (divisor + 1) / 2) { period++; }
    if (slew_us < 0) { period -= (uint64_t)(-slew_us) * 65536; }
    else { period += (uint64_t)slew_us * 65536; }
    if (period < 250100ULL * 65536) { return false; }
    *period_q16 = period;
    return true;
}

bool djlink_deck_grid_at(const djlink_deck_snapshot_t *state, uint64_t index, uint64_t *master_us)
{
    if (state == NULL || master_us == NULL || !valid_bpm(state->bpm_milli) || index < state->grid_index ||
        index == UINT64_MAX) { return false; }
    uint64_t delta, remainder;
    if (!mul_div(index - state->grid_index, DECK_MINUTE_US, state->bpm_milli, &delta, &remainder) ||
        (remainder >= (state->bpm_milli + 1) / 2 && !add_limit(delta, 1, INT64_MAX, &delta))) { return false; }
    return add_limit(state->grid_master_us, delta, INT64_MAX, master_us);
}

bool djlink_deck_grid_next(const djlink_deck_snapshot_t *state, uint64_t earliest_us,
                           uint64_t *index, uint64_t *master_us)
{
    if (state == NULL || index == NULL || master_us == NULL || earliest_us > INT64_MAX ||
        !valid_bpm(state->bpm_milli)) { return false; }
    uint64_t steps = 0, candidate, target;
    if (earliest_us > state->grid_master_us &&
        !mul_div(earliest_us - state->grid_master_us, state->bpm_milli, DECK_MINUTE_US, &steps, NULL)) { return false; }
    if (!add_limit(state->grid_index, steps, UINT64_MAX - 1, &candidate) ||
        !djlink_deck_grid_at(state, candidate, &target)) { return false; }
    if (target < earliest_us) {
        if (!add_limit(candidate, 1, UINT64_MAX - 1, &candidate) ||
            !djlink_deck_grid_at(state, candidate, &target)) { return false; }
    }
    *index = candidate; *master_us = target;
    return true;
}

bool djlink_deck_position(const djlink_deck_snapshot_t *state, unsigned deck, uint64_t master_us,
                          uint64_t *position_q32)
{
    if (state == NULL || position_q32 == NULL || deck >= 2 || !valid_bpm(state->bpm_milli) ||
        (state->decks[deck].bits & ~3U) != 0 ||
        master_us > INT64_MAX || master_us < state->effective_master_us) { return false; }
    uint64_t delta = 0;
    if (state->decks[deck].bits & 1) {
        uint64_t beats, remainder, fraction;
        if (!mul_div(master_us - state->effective_master_us, state->bpm_milli, DECK_MINUTE_US, &beats, &remainder) ||
            beats > UINT32_MAX || !mul_div(remainder, DECK_Q32, DECK_MINUTE_US, &fraction, NULL)) { return false; }
        delta = beats * DECK_Q32 + fraction;
    }
    return add_limit(state->decks[deck].position_q32, delta, UINT64_MAX, position_q32);
}

bool djlink_deck_projection_target(const djlink_deck_snapshot_t *state, uint64_t now_us,
                                   uint64_t valid_until_us, uint64_t *index, uint64_t *master_us)
{
    uint64_t earliest, next_index, target;
    if (index == NULL || master_us == NULL || valid_until_us > INT64_MAX ||
        !add_limit(now_us, 100000, INT64_MAX, &earliest) ||
        !djlink_deck_grid_next(state, earliest, &next_index, &target) ||
        target >= valid_until_us || target - now_us > 2000000) { return false; }
    *index = next_index; *master_us = target;
    return true;
}

bool djlink_deck_transition_at(const djlink_deck_snapshot_t *previous, const djlink_deck_snapshot_t *next,
                               uint64_t index, uint64_t *master_us)
{
    uint64_t boundary;
    if (previous == NULL || next == NULL || master_us == NULL || previous->epoch == UINT32_MAX ||
        !valid_bpm(previous->bpm_milli) || !valid_bpm(next->bpm_milli) || previous->epoch == 0 ||
        next->epoch != previous->epoch + 1 || previous->revision == UINT32_MAX ||
        next->revision != previous->revision + 1 || next->grid_master_us != next->effective_master_us ||
        !djlink_deck_grid_at(previous, next->grid_index, &boundary) || boundary != next->grid_master_us) { return false; }
    return djlink_deck_grid_at(index < next->grid_index ? previous : next, index, master_us);
}

bool djlink_deck_effective(const djlink_deck_snapshot_t *state, const djlink_deck_request_t *request,
                           uint64_t now_us, uint64_t *master_us)
{
    if (state == NULL || request == NULL || master_us == NULL || !request_valid(request)) { return false; }
    uint64_t earliest;
    if (!add_limit(now_us, DJLINK_DECK_LEAD_US, INT64_MAX, &earliest)) { return false; }
    if (request->opcode == DJLINK_DECK_TEMPO || request->opcode == DJLINK_DECK_MASTER ||
        (request->opcode != DJLINK_DECK_QUANTIZE && (state->decks[request->target - 1].bits & 2))) {
        uint64_t index;
        return djlink_deck_grid_next(state, earliest, &index, master_us);
    }
    *master_us = earliest;
    return true;
}

bool djlink_deck_rise_safe(uint64_t now_us, uint64_t last_rise_us, uint64_t candidate_us,
                           uint64_t valid_until_us)
{
    return now_us <= INT64_MAX && last_rise_us <= now_us && candidate_us <= INT64_MAX && valid_until_us <= INT64_MAX &&
        candidate_us > now_us && candidate_us - now_us > 100 && candidate_us > last_rise_us &&
        candidate_us - last_rise_us >= 250100 && candidate_us < valid_until_us;
}

static bool context_valid(uint32_t session, uint32_t generation, const djlink_deck_context_t *context,
                           uint64_t target)
{
    return context != NULL && session != 0 && generation != 0 && context->session == session &&
        context->generation == generation && context->connected && context->clock_valid &&
        context->master_now_us <= INT64_MAX && context->slave_now_us <= INT64_MAX &&
        context->mapped_master_us == target && target > context->master_now_us &&
        target < context->master_valid_until_us && context->master_valid_until_us <= INT64_MAX &&
        context->mapped_slave_us > context->slave_now_us && context->mapped_slave_us < context->slave_valid_until_us &&
        context->slave_valid_until_us <= INT64_MAX &&
        context->mapped_slave_us - context->slave_now_us >= DJLINK_DECK_STAGE_US &&
        context->armed_master_us <= target && context->armed_slave_us <= context->mapped_slave_us;
}

void djlink_deck_coordinator_init(djlink_deck_coordinator_t *coordinator, uint32_t session,
                                 uint32_t generation, uint64_t grid_master_us, uint64_t grid_index)
{
    *coordinator = (djlink_deck_coordinator_t){.session = session, .generation = generation,
        .connected = session != 0 && generation != 0,
        .active = {.revision = 1, .epoch = 1, .leader = 1, .bpm_milli = 120000,
            .effective_master_us = grid_master_us, .grid_master_us = grid_master_us, .grid_index = grid_index,
            .decks = {{.bits = 2}, {.bits = 2}}, .kind = DJLINK_DECK_SESSION_RESET}};
}

void djlink_deck_coordinator_disconnect(djlink_deck_coordinator_t *coordinator)
{
    coordinator->connected = false; coordinator->pending = false; coordinator->synchronized = false;
    coordinator->awaiting_peer = false; coordinator->peer_applied = false;
}

void djlink_deck_coordinator_bind(djlink_deck_coordinator_t *coordinator, uint32_t session, uint32_t generation)
{
    djlink_deck_snapshot_t active = coordinator->active;
    *coordinator = (djlink_deck_coordinator_t){.session = session, .generation = generation,
        .connected = session != 0 && generation != 0, .active = active};
}

bool djlink_deck_reset_plan(djlink_deck_coordinator_t *coordinator, const djlink_deck_context_t *context)
{
    if (coordinator == NULL || context == NULL || !coordinator->connected || coordinator->synchronized ||
        coordinator->pending) { return false; }
    uint64_t earliest, index, target;
    if (!add_limit(context->master_now_us, DJLINK_DECK_LEAD_US, INT64_MAX, &earliest) ||
        !djlink_deck_grid_next(&coordinator->active, earliest, &index, &target) ||
        !context_valid(coordinator->session, coordinator->generation, context, target)) { return false; }
    coordinator->staged = (djlink_deck_snapshot_t){.revision = 1, .epoch = 1, .leader = 1, .bpm_milli = 120000,
        .effective_master_us = target, .effective_slave_us = context->mapped_slave_us,
        .grid_master_us = target, .grid_index = index, .kind = DJLINK_DECK_SESSION_RESET,
        .decks = {{.bits = 2}, {.bits = 2}}};
    coordinator->pending = true; coordinator->awaiting_peer = true; coordinator->peer_applied = false;
    return true;
}

static bool same_request(const djlink_deck_request_t *left, const djlink_deck_request_t *right)
{
    return left->request_seq == right->request_seq && left->expected_revision == right->expected_revision &&
        left->opcode == right->opcode && left->target == right->target && left->argument == right->argument;
}

static bool reanchor(const djlink_deck_snapshot_t *source, uint64_t target, djlink_deck_snapshot_t *output)
{
    djlink_deck_snapshot_t next = *source;
    for (unsigned index = 0; index < 2; ++index) {
        if (!djlink_deck_position(source, index, target, &next.decks[index].position_q32)) { return false; }
    }
    next.effective_master_us = target;
    *output = next;
    return true;
}

static djlink_deck_result_code_t propose(djlink_deck_coordinator_t *coordinator, uint32_t sender,
                                        const djlink_deck_request_t *request,
                                        const djlink_deck_context_t *context)
{
    if (!request_valid(request)) { return DJLINK_DECK_BAD_VALUE; }
    if (coordinator->pending || coordinator->awaiting_peer) { return DJLINK_DECK_BUSY; }
    if (!coordinator->synchronized || !context->clock_valid) { return DJLINK_DECK_NOT_READY; }
    if (request->expected_revision != coordinator->active.revision) { return DJLINK_DECK_STALE_REVISION; }
    bool global = request->opcode == DJLINK_DECK_TEMPO || request->opcode == DJLINK_DECK_MASTER;
    if (global ? sender != coordinator->active.leader : request->target != sender) { return DJLINK_DECK_UNAUTHORIZED; }
    const djlink_deck_record_t *deck = &coordinator->active.decks[sender - 1];
    if ((request->opcode == DJLINK_DECK_PLAY && (deck->bits & 1)) ||
        (request->opcode == DJLINK_DECK_PAUSE && !(deck->bits & 1)) ||
        (request->opcode == DJLINK_DECK_QUANTIZE && ((deck->bits >> 1) & 1) == request->argument) ||
        (request->opcode == DJLINK_DECK_TEMPO && request->argument == coordinator->active.bpm_milli) ||
        (request->opcode == DJLINK_DECK_MASTER && request->argument == coordinator->active.leader)) { return DJLINK_DECK_NO_CHANGE; }
    if (coordinator->active.revision == UINT32_MAX ||
        (request->opcode == DJLINK_DECK_TEMPO && coordinator->active.epoch == UINT32_MAX)) { return DJLINK_DECK_NOT_READY; }
    uint64_t target;
    if (!djlink_deck_effective(&coordinator->active, request, context->master_now_us, &target)) { return DJLINK_DECK_BAD_VALUE; }
    if (context->armed_master_us > target) { return DJLINK_DECK_TOO_LATE; }
    if (!context_valid(coordinator->session, coordinator->generation, context, target)) { return DJLINK_DECK_NOT_READY; }
    djlink_deck_snapshot_t next;
    if (!reanchor(&coordinator->active, target, &next)) { return DJLINK_DECK_BAD_VALUE; }
    next.effective_slave_us = context->mapped_slave_us; next.revision++;
    next.origin = sender; next.request_seq = request->request_seq; next.kind = DJLINK_DECK_SCHEDULED;
    djlink_deck_record_t *updated = &next.decks[sender - 1];
    switch (request->opcode) {
    case DJLINK_DECK_PLAY: updated->bits |= 1; break;
    case DJLINK_DECK_PAUSE: updated->bits &= ~1U; break;
    case DJLINK_DECK_CUE_SET: updated->cue_q32 = updated->position_q32; break;
    case DJLINK_DECK_CUE_GOTO: updated->position_q32 = updated->cue_q32; updated->bits &= ~1U; break;
    case DJLINK_DECK_QUANTIZE: updated->bits = (updated->bits & ~2U) | (uint32_t)(request->argument << 1); break;
    case DJLINK_DECK_TEMPO:
        if (!djlink_deck_grid_next(&coordinator->active, target, &next.grid_index, &next.grid_master_us)) { return DJLINK_DECK_BAD_VALUE; }
        next.bpm_milli = (uint32_t)request->argument; next.epoch++; break;
    case DJLINK_DECK_MASTER: next.leader = (uint32_t)request->argument; break;
    default: return DJLINK_DECK_BAD_VALUE;
    }
    coordinator->staged = next; coordinator->pending = true;
    coordinator->awaiting_peer = true; coordinator->peer_applied = false;
    return DJLINK_DECK_ACCEPTED;
}

djlink_deck_result_t djlink_deck_request(djlink_deck_coordinator_t *coordinator, uint32_t sender,
                                        const djlink_deck_request_t *request,
                                        const djlink_deck_context_t *context, bool *duplicate)
{
    if (duplicate != NULL) { *duplicate = false; }
    djlink_deck_result_t result = {.request_seq = request != NULL ? request->request_seq : 0,
        .revision = coordinator != NULL ? coordinator->active.revision : 0, .code = DJLINK_DECK_NOT_READY};
    if (coordinator == NULL || request == NULL || context == NULL || sender < 1 || sender > 2 || request->request_seq == 0 ||
        !coordinator->connected || !context->connected || context->session != coordinator->session ||
        context->generation != coordinator->generation) { return result; }
    for (unsigned index = 0; index < DJLINK_DECK_HISTORY; ++index) {
        const djlink_deck_history_t *entry = &coordinator->history[index];
        if (entry->used && entry->sender == sender && entry->request.request_seq == request->request_seq) {
            if (!same_request(&entry->request, request)) { result.code = DJLINK_DECK_CONFLICT; return result; }
            if (duplicate != NULL) { *duplicate = true; }
            return entry->result;
        }
    }
    if (request->request_seq <= coordinator->highest_request[sender - 1]) { result.code = DJLINK_DECK_OLD_REQUEST; return result; }
    coordinator->highest_request[sender - 1] = request->request_seq;
    result.code = propose(coordinator, sender, request, context);
    if (result.code == DJLINK_DECK_ACCEPTED) {
        result.revision = coordinator->staged.revision; result.effective_master_us = coordinator->staged.effective_master_us;
    }
    coordinator->history[coordinator->history_next] = (djlink_deck_history_t){
        .used = true, .sender = sender, .request = *request, .result = result};
    coordinator->history_next = (coordinator->history_next + 1) % DJLINK_DECK_HISTORY;
    return result;
}

bool djlink_deck_reject_staged(djlink_deck_coordinator_t *coordinator, djlink_deck_result_t *result)
{
    if (coordinator == NULL || result == NULL || !coordinator->pending || result->code != DJLINK_DECK_ACCEPTED ||
        result->revision != coordinator->staged.revision || result->request_seq != coordinator->staged.request_seq ||
        coordinator->staged.kind != DJLINK_DECK_SCHEDULED) { return false; }
    for (unsigned index = 0; index < DJLINK_DECK_HISTORY; ++index) {
        djlink_deck_history_t *entry = &coordinator->history[index];
        if (entry->used && entry->sender == coordinator->staged.origin &&
            entry->request.request_seq == result->request_seq && entry->result.code == DJLINK_DECK_ACCEPTED) {
            *result = (djlink_deck_result_t){.request_seq = result->request_seq,
                .revision = coordinator->active.revision, .code = DJLINK_DECK_TOO_LATE};
            entry->result = *result; coordinator->pending = false;
            coordinator->awaiting_peer = false; coordinator->peer_applied = false;
            return true;
        }
    }
    return false;
}

bool djlink_deck_coordinator_apply(djlink_deck_coordinator_t *coordinator, uint64_t master_now_us)
{
    if (coordinator == NULL || !coordinator->connected || !coordinator->pending || master_now_us > INT64_MAX ||
        master_now_us < coordinator->staged.effective_master_us) { return false; }
    coordinator->active = coordinator->staged; coordinator->pending = false; coordinator->synchronized = true;
    coordinator->awaiting_peer = !coordinator->peer_applied;
    return true;
}

bool djlink_deck_coordinator_ack(djlink_deck_coordinator_t *coordinator, const djlink_deck_frame_t *frame,
                                 uint32_t generation)
{
    if (coordinator == NULL || !coordinator->connected || frame == NULL || frame->type != DJLINK_DECK_ACK ||
        !frame_valid(frame) || frame->session != coordinator->session || generation != coordinator->generation ||
        frame->sequence <= coordinator->receive_sequence) { return false; }
    if (!coordinator->awaiting_peer) {
        if (coordinator->pending || frame->body.ack.status != DJLINK_DECK_RESYNC_REQUIRED ||
            frame->body.ack.revision != coordinator->active.revision) { return false; }
        coordinator->staged = coordinator->active;
        coordinator->awaiting_peer = true; coordinator->peer_applied = false;
    }
    const djlink_deck_snapshot_t *expected = &coordinator->staged;
    if (frame->body.ack.revision != expected->revision ||
        (frame->body.ack.status == DJLINK_DECK_APPLIED && frame->body.ack.local_applied_us < expected->effective_slave_us)) { return false; }
    coordinator->receive_sequence = frame->sequence;
    if (frame->body.ack.status == DJLINK_DECK_APPLIED) {
        coordinator->peer_applied = true;
        if (!coordinator->pending) { coordinator->awaiting_peer = false; }
    } else if (frame->body.ack.status == DJLINK_DECK_RESYNC_REQUIRED) { coordinator->peer_applied = false; }
    return true;
}

bool djlink_deck_current(djlink_deck_coordinator_t *coordinator, const djlink_deck_context_t *context,
                         djlink_deck_snapshot_t *snapshot)
{
    if (coordinator == NULL || context == NULL || snapshot == NULL || !coordinator->connected ||
        !coordinator->synchronized || coordinator->pending) { return false; }
    uint64_t target;
    if (!add_limit(context->master_now_us, DJLINK_DECK_LEAD_US, INT64_MAX, &target) ||
        !context_valid(coordinator->session, coordinator->generation, context, target) ||
        !reanchor(&coordinator->active, target, snapshot)) { return false; }
    snapshot->effective_slave_us = context->mapped_slave_us;
    snapshot->kind = coordinator->active.kind == DJLINK_DECK_SESSION_RESET ? DJLINK_DECK_SESSION_RESET : DJLINK_DECK_CURRENT;
    coordinator->staged = *snapshot; coordinator->awaiting_peer = true; coordinator->peer_applied = false;
    return true;
}

void djlink_deck_follower_init(djlink_deck_follower_t *follower, uint32_t session, uint32_t generation)
{
    *follower = (djlink_deck_follower_t){.session = session, .generation = generation,
        .connected = session != 0 && generation != 0};
}

void djlink_deck_follower_disconnect(djlink_deck_follower_t *follower)
{
    follower->connected = false; follower->pending = false; follower->synchronized = false;
}

void djlink_deck_follower_bind(djlink_deck_follower_t *follower, uint32_t session, uint32_t generation)
{
    djlink_deck_snapshot_t active = follower->active;
    djlink_deck_follower_init(follower, session, generation);
    follower->active = active;
}

static bool same_snapshot(const djlink_deck_snapshot_t *left, const djlink_deck_snapshot_t *right)
{
    djlink_deck_frame_t first = {.type = DJLINK_DECK_SNAPSHOT, .sender = 1, .session = 1, .sequence = 1};
    djlink_deck_frame_t second = first;
    first.body.snapshot = *left; second.body.snapshot = *right;
    uint8_t first_bytes[120], second_bytes[120];
    return djlink_deck_encode(first_bytes, sizeof(first_bytes), &first) &&
        djlink_deck_encode(second_bytes, sizeof(second_bytes), &second) &&
        memcmp(first_bytes, second_bytes, sizeof(first_bytes)) == 0;
}

djlink_deck_ack_status_t djlink_deck_follower_stage(djlink_deck_follower_t *follower,
                                                  const djlink_deck_frame_t *frame,
                                                  const djlink_deck_context_t *context)
{
    if (follower == NULL || frame == NULL || context == NULL || !follower->connected ||
        frame->type != DJLINK_DECK_SNAPSHOT || !frame_valid(frame) || frame->session != follower->session ||
        context->session != follower->session || context->generation != follower->generation ||
        frame->sequence <= follower->receive_sequence) { return DJLINK_DECK_RESYNC_REQUIRED; }
    const djlink_deck_snapshot_t *next = &frame->body.snapshot;
    if (follower->synchronized && same_snapshot(next, &follower->active)) {
        follower->receive_sequence = frame->sequence;
        return DJLINK_DECK_APPLIED;
    }
    if (follower->pending && next->kind == DJLINK_DECK_SCHEDULED && next->revision == follower->staged.revision &&
        !same_snapshot(next, &follower->staged)) { return DJLINK_DECK_RESYNC_REQUIRED; }
    if (!context_valid(follower->session, follower->generation, context, next->effective_master_us) ||
        context->mapped_slave_us != next->effective_slave_us) { return DJLINK_DECK_RESYNC_REQUIRED; }
    if (follower->synchronized && next->revision < follower->active.revision) { return DJLINK_DECK_RESYNC_REQUIRED; }
    if (follower->synchronized && next->revision == follower->active.revision) {
        djlink_deck_snapshot_t expected;
        if (next->kind == DJLINK_DECK_SCHEDULED ||
            !reanchor(&follower->active, next->effective_master_us, &expected)) { return DJLINK_DECK_RESYNC_REQUIRED; }
        expected.effective_slave_us = next->effective_slave_us; expected.kind = next->kind;
        for (unsigned index = 0; index < 2; ++index) {
            uint64_t predicted = expected.decks[index].position_q32, received = next->decks[index].position_q32;
            uint64_t difference = predicted >= received ? predicted - received : received - predicted;
            if (difference > ((expected.decks[index].bits & 1) ? 1U : 0U)) { return DJLINK_DECK_RESYNC_REQUIRED; }
            expected.decks[index].position_q32 = received;
        }
        if (!same_snapshot(&expected, next)) { return DJLINK_DECK_RESYNC_REQUIRED; }
    }
    if (next->kind == DJLINK_DECK_SCHEDULED &&
        (!follower->synchronized || follower->active.revision == UINT32_MAX ||
         next->revision != follower->active.revision + 1)) { return DJLINK_DECK_RESYNC_REQUIRED; }
    if (next->kind == DJLINK_DECK_SCHEDULED) {
        if (next->epoch == follower->active.epoch) {
            if (next->bpm_milli != follower->active.bpm_milli || next->grid_index != follower->active.grid_index ||
                next->grid_master_us != follower->active.grid_master_us) { return DJLINK_DECK_RESYNC_REQUIRED; }
        } else {
            uint64_t boundary;
            if (!djlink_deck_transition_at(&follower->active, next, next->grid_index, &boundary)) { return DJLINK_DECK_RESYNC_REQUIRED; }
        }
    }
    if (follower->synchronized && next->kind == DJLINK_DECK_SESSION_RESET &&
        follower->active.kind != DJLINK_DECK_SESSION_RESET) { return DJLINK_DECK_RESYNC_REQUIRED; }
    if (follower->pending && (next->revision < follower->staged.revision ||
        (next->revision == follower->staged.revision && next->effective_master_us < follower->staged.effective_master_us))) {
        return DJLINK_DECK_RESYNC_REQUIRED;
    }
    uint64_t deadline = context->slave_valid_until_us;
    if (follower->pending && same_snapshot(next, &follower->staged) && follower->staged_valid_until_us < deadline) {
        deadline = follower->staged_valid_until_us;
    }
    follower->staged = *next; follower->pending = true; follower->receive_sequence = frame->sequence;
    follower->staged_valid_until_us = deadline;
    return DJLINK_DECK_STAGED;
}

djlink_deck_ack_status_t djlink_deck_follower_apply(djlink_deck_follower_t *follower,
                                                  const djlink_deck_context_t *context)
{
    if (follower == NULL || context == NULL || !follower->connected || !follower->pending) { return DJLINK_DECK_RESYNC_REQUIRED; }
    uint64_t target = follower->staged.effective_slave_us;
    if (!context->connected || !context->clock_valid || context->session != follower->session ||
        context->generation != follower->generation || context->slave_now_us >= context->slave_valid_until_us ||
        context->slave_now_us >= follower->staged_valid_until_us ||
        target >= context->slave_valid_until_us || context->slave_now_us > INT64_MAX ||
        (context->slave_now_us > target && context->slave_now_us - target > DJLINK_DECK_APPLY_LATE_US)) {
        follower->pending = false; follower->synchronized = false; return DJLINK_DECK_RESYNC_REQUIRED;
    }
    if (context->slave_now_us < target) { return DJLINK_DECK_STAGED; }
    follower->active = follower->staged; follower->pending = false; follower->synchronized = true;
    return DJLINK_DECK_APPLIED;
}
