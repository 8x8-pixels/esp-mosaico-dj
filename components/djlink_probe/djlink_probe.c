#include <inttypes.h>
#include "djlink_probe.h"
#include "djlink_probe_schedule.h"
#include "djlink_probe_grid.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

typedef struct {
    bool output;
    uint32_t sequence;
    int64_t timestamp_us;
    uint64_t alarm_tick;
    uint64_t late_us;
    bool mapped, grid_changed, grid_failed;
    uint32_t session, generation, epoch, bpm_milli, revision;
    uint64_t beat_index, target_us, period_q16;
} probe_event_t;

typedef struct {
    uint32_t out_count;
    uint32_t in_count;
    uint32_t out_drop;
    uint32_t in_drop;
    uint32_t skipped;
    uint32_t driver_errors;
    uint32_t reservation_rejected, duplicate_prevented, mailbox_overwrite, sync_missed, phase_applied, control_rejected, commit_rejected;
} probe_counters_t;

static const char *tag = "djlink_probe";
static djlink_probe_config_t board;
static QueueHandle_t event_queue;
static portMUX_TYPE counter_lock = portMUX_INITIALIZER_UNLOCKED;
static probe_counters_t counters;
static uint32_t boot_id;
static bool pulse_high;
static uint64_t next_rise;
static uint64_t scheduled_rise_tick = DJLINK_PROBE_PERIOD_US;
static uint64_t timer_origin_us;
static uint64_t last_alarm_tick;
static uint64_t active_period_q16 = DJLINK_PROBE_PERIOD_US * DJLINK_BEAT_Q16;
static uint16_t period_fraction;
static uint32_t link_session, link_generation;
static probe_event_t last_rise;
static probe_event_t armed_beat;
static probe_event_t future_rise;
static uint16_t future_fraction;
static bool timer_high;
typedef struct {
    bool valid, acquire, phase_control;
    uint32_t generation, session, epoch, bpm_milli;
    uint64_t target_us, beat_index, period_q16, expires_us;
} reservation_t;
typedef struct {
    uint32_t generation;
    uint64_t received_us;
    djlink_beat_frame_t frame;
} beat_message_t;
static reservation_t reservation;
static QueueHandle_t beat_queue;
static djlink_beat_frame_t deck_projection;
static uint32_t deck_projection_generation;
static djlink_probe_grid_slot_t grid_slot;
static djlink_deck_snapshot_t physical_grid, staged_grid;

bool djlink_probe_grid_ready(const djlink_deck_snapshot_t *snapshot, uint32_t session, uint32_t generation, uint64_t now_us)
{
    if (snapshot == NULL || !session || !generation) { return false; }
    portENTER_CRITICAL(&counter_lock);
    bool ready = session == link_session && generation == link_generation &&
        ((physical_grid.epoch == snapshot->epoch && physical_grid.bpm_milli == snapshot->bpm_milli) ||
         (grid_slot.valid && grid_slot.armed && grid_slot.plan.revision == snapshot->revision &&
          grid_slot.plan.session == session && grid_slot.plan.generation == generation && now_us < grid_slot.plan.until_us &&
          grid_slot.plan.target_us > grid_slot.plan.effective_us));
    portEXIT_CRITICAL(&counter_lock);
    return ready;
}

void djlink_probe_master_grid(djlink_deck_snapshot_t *active, djlink_deck_snapshot_t *pending, bool *has_pending)
{
    portENTER_CRITICAL(&counter_lock);
    *active = physical_grid; *pending = staged_grid; *has_pending = grid_slot.valid;
    portEXIT_CRITICAL(&counter_lock);
}

void djlink_probe_cancel_grid(uint32_t session, uint32_t generation, uint32_t revision)
{
    portENTER_CRITICAL(&counter_lock);
    if (grid_slot.plan.revision == revision) { djlink_probe_grid_invalidate(&grid_slot, session, generation); }
    portEXIT_CRITICAL(&counter_lock);
}

bool djlink_probe_stage_grid(const djlink_deck_snapshot_t *snapshot, const djlink_deck_context_t *context)
{
    if (snapshot == NULL || context == NULL || !context->connected || !context->clock_valid ||
        !context->session || !context->generation) { return false; }
    portENTER_CRITICAL(&counter_lock);
    bool required = snapshot->epoch != physical_grid.epoch || snapshot->bpm_milli != physical_grid.bpm_milli;
    bool same_link = context->session == link_session && context->generation == link_generation;
    portEXIT_CRITICAL(&counter_lock);
    if (!required || !same_link) { return same_link; }
    uint64_t index, boundary, nominal, period;
    if (!djlink_deck_grid_next(snapshot, snapshot->effective_master_us, &index, &boundary) ||
        !djlink_deck_period(snapshot->bpm_milli, 0, 0, &nominal)) { return false; }
    period = nominal;
    if (!board.master) {
        djlink_beat_frame_t projection;
        if (!djlink_probe_clock(context->session, context->generation, &projection) ||
            projection.bpm_milli == 0 ||
            projection.period_q16 > UINT64_MAX / projection.bpm_milli) { return false; }
        period = (projection.period_q16 * projection.bpm_milli + snapshot->bpm_milli / 2) / snapshot->bpm_milli;
    }
    uint64_t delta = boundary - snapshot->effective_master_us;
    if (delta > 2000000 || period > UINT64_MAX / (delta ? delta : 1)) { return false; }
    uint64_t local_delta = board.master ? delta : (delta * period + nominal / 2) / nominal;
    uint64_t effective = board.master ? snapshot->effective_master_us : snapshot->effective_slave_us;
    if (effective > (uint64_t)INT64_MAX - local_delta) { return false; }
    djlink_probe_grid_plan_t plan = {.session = context->session, .generation = context->generation,
        .revision = snapshot->revision, .epoch = snapshot->epoch, .bpm_milli = snapshot->bpm_milli,
        .beat_index = index, .target_us = effective + local_delta, .effective_us = effective, .period_q16 = period,
        .until_us = board.master ? INT64_MAX : context->slave_valid_until_us,
        .rebase = snapshot->kind != DJLINK_DECK_SCHEDULED};
    if (!djlink_probe_grid_plan_valid(&plan)) { return false; }
    uint64_t now = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&counter_lock);
    bool needed = snapshot->epoch != physical_grid.epoch || snapshot->bpm_milli != physical_grid.bpm_milli;
    uint64_t armed = timer_origin_us + scheduled_rise_tick;
    bool current = context->session == link_session && context->generation == link_generation;
    bool prepared = current && (!needed || djlink_probe_grid_reserve_validated(&grid_slot, &plan, now, armed));
    if (prepared && needed) { staged_grid = *snapshot; }
    portEXIT_CRITICAL(&counter_lock);
    return prepared;
}

uint64_t djlink_probe_grid_origin(void)
{
    portENTER_CRITICAL(&counter_lock);
    uint64_t origin = timer_origin_us;
    portEXIT_CRITICAL(&counter_lock);
    return origin;
}

void djlink_probe_link(uint32_t session, uint32_t generation)
{
    portENTER_CRITICAL(&counter_lock);
    link_session = session; link_generation = generation;
    grid_slot.valid = false;
    reservation.valid = false;
    deck_projection_generation = 0;
    portEXIT_CRITICAL(&counter_lock);
}

bool djlink_probe_clock(uint32_t session, uint32_t generation, djlink_beat_frame_t *projection)
{
    portENTER_CRITICAL(&counter_lock);
    bool valid = generation != 0 && generation == deck_projection_generation && session == link_session &&
        generation == link_generation && deck_projection.session == session;
    if (valid) { *projection = deck_projection; }
    portEXIT_CRITICAL(&counter_lock);
    return valid;
}

void djlink_probe_beat(const djlink_beat_frame_t *frame, uint32_t generation, uint64_t received_us)
{
    beat_message_t message = {.generation = generation, .received_us = received_us, .frame = *frame};
    if (frame->kind == DJLINK_BEAT_INVALIDATE) {
        portENTER_CRITICAL(&counter_lock);
        if (generation == deck_projection_generation && frame->session == link_session && frame->sequence > deck_projection.sequence) {
            deck_projection_generation = 0;
            djlink_probe_grid_invalidate(&grid_slot, frame->session, generation);
        }
        portEXIT_CRITICAL(&counter_lock);
    }
    if (uxQueueMessagesWaiting(beat_queue)) {
        portENTER_CRITICAL(&counter_lock);
        ++counters.mailbox_overwrite;
        portEXIT_CRITICAL(&counter_lock);
    }
    xQueueOverwrite(beat_queue, &message);
}

static void driver_error(void)
{
    portENTER_CRITICAL_ISR(&counter_lock);
    ++counters.driver_errors;
    portEXIT_CRITICAL_ISR(&counter_lock);
}

static void enqueue_edge(probe_event_t *event, BaseType_t *awoken)
{
    portENTER_CRITICAL_ISR(&counter_lock);
    event->sequence = event->output ? ++counters.out_count : ++counters.in_count;
    portEXIT_CRITICAL_ISR(&counter_lock);
    if (xQueueSendFromISR(event_queue, event, awoken) != pdTRUE) {
        portENTER_CRITICAL_ISR(&counter_lock);
        if (event->output) { ++counters.out_drop; } else { ++counters.in_drop; }
        portEXIT_CRITICAL_ISR(&counter_lock);
    }
}

static void input_rise(void *argument)
{
    (void)argument;
    probe_event_t event = {.timestamp_us = esp_timer_get_time()};
    BaseType_t awoken = pdFALSE;
    enqueue_edge(&event, &awoken);
    if (awoken) { portYIELD_FROM_ISR(); }
}

static bool timer_alarm(gptimer_handle_t timer, const gptimer_alarm_event_data_t *data, void *argument)
{
    (void)argument;
    BaseType_t awoken = pdFALSE;
    pulse_high = !pulse_high;
    esp_err_t status = board.disable_gpio ? ESP_OK : gpio_set_level(board.out_gpio, pulse_high);
    int64_t actual_us = esp_timer_get_time();
    if (status != ESP_OK) { driver_error(); pulse_high = false; return false; }
    uint64_t now_tick;
    if (gptimer_get_raw_count(timer, &now_tick) != ESP_OK) {
        if (!board.disable_gpio) gpio_set_level(board.out_gpio, 0);
        pulse_high = false;
        driver_error();
        return false;
    }
    gptimer_alarm_config_t alarm = {0};
    if (pulse_high) {
        probe_event_t event = {
            .output = true, .timestamp_us = actual_us, .alarm_tick = data->alarm_value,
            .late_us = data->count_value >= data->alarm_value ? data->count_value - data->alarm_value : 0,
        };
        portENTER_CRITICAL_ISR(&counter_lock);
        bool grid_failed = false;
        if (grid_slot.armed) {
            djlink_probe_grid_plan_t applied;
            event.revision = grid_slot.plan.revision;
            event.session = grid_slot.plan.session; event.generation = grid_slot.plan.generation;
            if (djlink_probe_grid_commit(&grid_slot, link_session, link_generation,
                timer_origin_us + data->alarm_value, (uint64_t)actual_us, &applied)) {
                physical_grid = staged_grid; active_period_q16 = applied.period_q16; period_fraction = 0;
                event.grid_changed = true; event.revision = applied.revision;
            } else { armed_beat.mapped = false; grid_failed = true; ++counters.reservation_rejected; }
        }
        if (board.master && !grid_failed) {
            event.mapped = link_session != 0; event.session = link_session; event.generation = link_generation;
            event.beat_index = armed_beat.beat_index ? armed_beat.beat_index : 1;
            event.target_us = timer_origin_us + data->alarm_value;
        } else if (armed_beat.mapped && armed_beat.generation == link_generation && armed_beat.session == link_session) {
            event.mapped = true; event.session = armed_beat.session; event.generation = armed_beat.generation;
            event.beat_index = armed_beat.beat_index; event.target_us = timer_origin_us + data->alarm_value;
        }
        event.period_q16 = active_period_q16;
        event.epoch = physical_grid.epoch; event.bpm_milli = physical_grid.bpm_milli;
        event.grid_failed = grid_failed;
        last_alarm_tick = data->alarm_value;
        next_rise = data->alarm_value + active_period_q16 / DJLINK_BEAT_Q16;
        scheduled_rise_tick = data->alarm_value;
        timer_high = true;
        portEXIT_CRITICAL_ISR(&counter_lock);
        enqueue_edge(&event, &awoken);
        portENTER_CRITICAL_ISR(&counter_lock);
        last_rise = event;
        portEXIT_CRITICAL_ISR(&counter_lock);
        alarm.alarm_count = now_tick + DJLINK_PROBE_WIDTH_US;
    } else {
        portENTER_CRITICAL_ISR(&counter_lock);
        reservation_t candidate = reservation;
        uint64_t origin = timer_origin_us;
        reservation.valid = false;
        if (armed_beat.generation != link_generation || armed_beat.session != link_session) { armed_beat.mapped = false; }
        bool adopted = false;
        bool current = candidate.generation == link_generation && candidate.session == link_session && link_session != 0;
        if (candidate.valid && current && (uint64_t)actual_us < candidate.expires_us) {
            uint64_t tick;
            bool duplicate = candidate.acquire && armed_beat.mapped && candidate.beat_index <= armed_beat.beat_index;
            if (!djlink_probe_period_valid(candidate.period_q16)) { ++counters.reservation_rejected; }
            else if (candidate.acquire && !duplicate && candidate.target_us >= (uint64_t)last_rise.timestamp_us + 250100 &&
                djlink_probe_target_tick(candidate.target_us, origin, now_tick,
                                                             (uint64_t)last_rise.timestamp_us, &tick)) {
                next_rise = tick; active_period_q16 = candidate.period_q16; period_fraction = 0;
                armed_beat = (probe_event_t){.mapped = true, .session = candidate.session, .generation = candidate.generation,
                                           .beat_index = candidate.beat_index, .epoch = candidate.epoch, .bpm_milli = candidate.bpm_milli};
                adopted = true;
            } else if (!candidate.acquire && armed_beat.mapped && candidate.epoch == physical_grid.epoch &&
                       candidate.bpm_milli == physical_grid.bpm_milli &&
                       djlink_probe_control_matches(candidate.generation, link_generation, candidate.beat_index,
                                                     armed_beat.beat_index, candidate.period_q16)) {
                active_period_q16 = candidate.period_q16;
                if (candidate.phase_control) { ++counters.phase_applied; }
            }
            else {
                ++counters.reservation_rejected;
                if (duplicate) { ++counters.duplicate_prevented; }
                if (!candidate.acquire) { ++counters.control_rejected; }
            }
        }
        portEXIT_CRITICAL_ISR(&counter_lock);
        if (!adopted) {
            if (!djlink_beat_advance(last_alarm_tick, active_period_q16, period_fraction, &next_rise, &period_fraction)) {
                driver_error(); return awoken == pdTRUE;
            }
            if (armed_beat.mapped && armed_beat.beat_index < UINT64_MAX - 1) { ++armed_beat.beat_index; }
            else { armed_beat.mapped = false; }
        }
        uint32_t skipped = 0;
        uint64_t earliest;
        uint64_t actual_tick = (uint64_t)last_rise.timestamp_us >= origin ? (uint64_t)last_rise.timestamp_us - origin : now_tick;
        if (!djlink_probe_earliest_tick(now_tick, actual_tick, &earliest)) { driver_error(); return awoken == pdTRUE; }
        if (board.master) {
            uint64_t index, target;
            if (!djlink_deck_grid_next(&physical_grid, origin + earliest, &index, &target)) { driver_error(); return awoken == pdTRUE; }
            next_rise = target - origin;
            if (index > last_rise.beat_index + 1) { skipped = (uint32_t)(index - last_rise.beat_index - 1); }
            armed_beat = (probe_event_t){.mapped = link_session != 0, .session = link_session,
                .generation = link_generation, .beat_index = index, .epoch = physical_grid.epoch, .bpm_milli = physical_grid.bpm_milli};
        }
        while (!board.master && next_rise < earliest && skipped < 8) {
            if (!djlink_beat_advance(next_rise, active_period_q16, period_fraction, &next_rise, &period_fraction)) {
                driver_error(); return awoken == pdTRUE;
            }
            if (armed_beat.mapped && armed_beat.beat_index < UINT64_MAX - 1) { ++armed_beat.beat_index; }
            else { armed_beat.mapped = false; }
            ++skipped;
        }
        if (next_rise < earliest) {
            next_rise = now_tick + active_period_q16 / DJLINK_BEAT_Q16; armed_beat.mapped = false; ++skipped;
        }
        alarm.alarm_count = next_rise;
        portENTER_CRITICAL_ISR(&counter_lock);
        djlink_probe_grid_result_t grid_result = djlink_probe_grid_arm(&grid_slot, link_session, link_generation,
            armed_beat.beat_index, origin + next_rise, (uint64_t)actual_us, (uint64_t)last_rise.timestamp_us);
        if (grid_result == DJLINK_GRID_ARMED) {
            next_rise = grid_slot.plan.target_us - origin; alarm.alarm_count = next_rise;
            armed_beat = (probe_event_t){.mapped = true, .session = link_session, .generation = link_generation,
                .beat_index = grid_slot.plan.beat_index, .epoch = grid_slot.plan.epoch, .bpm_milli = grid_slot.plan.bpm_milli};
        } else if (grid_result == DJLINK_GRID_REJECTED) { ++counters.reservation_rejected; }
        counters.skipped += skipped;
        scheduled_rise_tick = next_rise;
        timer_high = false;
        future_rise = armed_beat;
        future_rise.target_us = origin + next_rise;
        future_rise.period_q16 = active_period_q16;
        future_fraction = period_fraction;
        portEXIT_CRITICAL_ISR(&counter_lock);
    }
    if (gptimer_set_alarm_action(timer, &alarm) != ESP_OK) {
        if (!board.disable_gpio) gpio_set_level(board.out_gpio, 0);
        pulse_high = false;
        driver_error();
    }
    return awoken == pdTRUE;
}

static const char *sync_state_name(djlink_sync_state_t state)
{
    static const char *names[] = {"free_run", "acquiring", "following", "locked", "holdover"};
    return (unsigned)state < sizeof(names) / sizeof(names[0]) ? names[state] : "unknown";
}

static void sync_task(void *argument)
{
    (void)argument;
    djlink_sync_t sync;
    djlink_sync_reset(&sync, 0);
    uint32_t current_generation = 0, seen_rise = 0;
    uint32_t clock_sequence = 0, clock_model_sequence = 0, clock_epoch = 0, clock_bpm = 0;
    uint32_t rx_valid = 0, rx_rejected = 0, generation_drop = 0;
    uint32_t rejection[DJLINK_SYNC_REVERSED_TIME + 1] = {0};
    djlink_sync_state_t reported = DJLINK_SYNC_FREE_RUN;
    uint64_t last_report_us = 0;
    while (true) {
        beat_message_t message;
        bool received = xQueueReceive(beat_queue, &message, pdMS_TO_TICKS(10)) == pdTRUE;
        uint64_t now = (uint64_t)esp_timer_get_time();
        portENTER_CRITICAL(&counter_lock);
        uint32_t session = link_session, generation = link_generation;
        probe_event_t physical = last_rise;
        uint64_t scheduled = scheduled_rise_tick;
        uint64_t origin = timer_origin_us;
        probe_event_t future = future_rise;
        uint16_t fraction = future_fraction;
        bool high = timer_high;
        djlink_deck_snapshot_t active_grid = physical_grid;
        portEXIT_CRITICAL(&counter_lock);
        if (generation != current_generation || session != sync.session) {
            djlink_sync_bind_session(&sync, session);
            current_generation = generation;
            clock_sequence = clock_model_sequence = 0;
            clock_epoch = clock_bpm = 0;
        }
        if (physical.mapped && physical.session == session && physical.generation == generation &&
            (physical.epoch != sync.grid.epoch || physical.bpm_milli != sync.grid.bpm_milli)) {
            sync.grid = active_grid; sync.grid_known = true; sync.has_projection = false;
            sync.grid_pending = false;
            sync.has_index = false; sync.seen_follow = false; sync.locked_count = 0;
            sync.state = DJLINK_SYNC_ACQUIRING;
        }
        djlink_sync_tick(&sync, now);
        bool log_physical = false;
        if (physical.sequence != 0 && physical.sequence != seen_rise) {
            if (seen_rise && physical.sequence - seen_rise > 1) {
                portENTER_CRITICAL(&counter_lock);
                counters.sync_missed += physical.sequence - seen_rise - 1;
                portEXIT_CRITICAL(&counter_lock);
            }
            seen_rise = physical.sequence;
            bool mapped = physical.mapped && physical.generation == generation && physical.session == session;
            if (mapped && djlink_sync_commit(&sync, physical.beat_index, (uint64_t)physical.timestamp_us, physical.period_q16)) {
                if (sync.has_projection && sync.state == DJLINK_SYNC_ACQUIRING) { sync.state = DJLINK_SYNC_FOLLOWING; }
            } else {
                sync.last_rise_us = (uint64_t)physical.timestamp_us; sync.has_rise = true;
                sync.period_q16 = physical.period_q16;
                sync.has_index = false; sync.seen_follow = false; sync.locked_count = 0;
                if (sync.has_projection) { sync.state = DJLINK_SYNC_ACQUIRING; }
                if (mapped) {
                    portENTER_CRITICAL(&counter_lock);
                    ++counters.commit_rejected;
                    portEXIT_CRITICAL(&counter_lock);
                }
            }
            log_physical = mapped;
        }
        if (received && message.generation == generation && message.frame.session == session) {
            djlink_sync_result_t result;
            bool fresh_clock = message.frame.kind == DJLINK_BEAT_STATE && djlink_beat_fields_valid(&message.frame) &&
                message.frame.sequence > clock_sequence && message.frame.model_sequence > clock_model_sequence &&
                message.received_us <= now && now - message.received_us < 1000000 &&
                message.frame.projected_at_us <= now && now - message.frame.projected_at_us < 1000000 &&
                now < message.frame.valid_until_us && message.frame.slave_beat_us >= now + DJLINK_BEAT_GUARD_US &&
                message.frame.slave_beat_us - now <= DJLINK_BEAT_HORIZON_US;
            if (fresh_clock) {
                clock_sequence = message.frame.sequence; clock_model_sequence = message.frame.model_sequence;
                clock_epoch = message.frame.epoch; clock_bpm = message.frame.bpm_milli;
                portENTER_CRITICAL(&counter_lock);
                if (link_generation == generation && link_session == session) {
                    deck_projection = message.frame; deck_projection_generation = generation;
                }
                portEXIT_CRITICAL(&counter_lock);
            }
            if (message.frame.kind == DJLINK_BEAT_INVALIDATE && message.frame.sequence <= clock_sequence) { result = DJLINK_SYNC_OLD_SEQUENCE; }
            else if (message.received_us > now || now - message.received_us >= 1000000) { result = DJLINK_SYNC_OLD_PROJECTION; }
            else { result = djlink_sync_receive(&sync, &message.frame, now); }
            if (result == DJLINK_SYNC_ACCEPTED) {
                ++rx_valid;
                portENTER_CRITICAL(&counter_lock);
                if (message.frame.kind == DJLINK_BEAT_INVALIDATE) {
                    deck_projection_generation = 0; clock_sequence = message.frame.sequence;
                    djlink_probe_grid_invalidate(&grid_slot, session, generation);
                }
                portEXIT_CRITICAL(&counter_lock);
            }
            else { ++rx_rejected; ++rejection[result]; }
        } else if (received) { ++generation_drop; }
        reservation_t candidate = {0};
        djlink_sync_correction_t correction = {0};
        bool phase_valid = false;
        bool new_control = false;
        uint64_t control_index = 0;
        djlink_beat_frame_t source;
        bool source_valid = djlink_probe_clock(session, generation, &source) && now < source.valid_until_us;
        if (sync.has_projection && sync.projection.epoch == active_grid.epoch &&
            sync.projection.bpm_milli == active_grid.bpm_milli && source_valid &&
            clock_epoch == active_grid.epoch && clock_bpm == active_grid.bpm_milli) {
            candidate = (reservation_t){.valid = true, .acquire = !sync.has_index,
                .generation = generation, .session = session, .period_q16 = sync.projection.period_q16,
                .expires_us = sync.projection.valid_until_us, .epoch = sync.projection.epoch,
                .bpm_milli = sync.projection.bpm_milli};
            if (candidate.acquire) {
                uint64_t earliest = origin + scheduled + 250100;
                uint64_t selection_now = earliest > now + DJLINK_BEAT_GUARD_US ? earliest - DJLINK_BEAT_GUARD_US : now;
                candidate.valid = djlink_sync_acquire(&sync, selection_now, &candidate.beat_index, &candidate.target_us) &&
                    candidate.target_us >= now && candidate.target_us - now <= DJLINK_BEAT_HORIZON_US;
            } else if (!high && future.mapped && future.generation == generation && future.session == session &&
                       future.beat_index < UINT64_MAX - 1) {
                candidate.beat_index = future.beat_index;
                control_index = future.beat_index + 1;
                uint64_t predicted;
                uint16_t predicted_fraction;
                phase_valid = djlink_beat_advance(future.target_us, sync.projection.period_q16, fraction, &predicted, &predicted_fraction) &&
                    djlink_sync_correction(&sync, control_index, predicted, now, &correction);
                if (phase_valid) {
                    candidate.period_q16 = correction.period_q16;
                    candidate.phase_control = true;
                    if (!sync.seen_follow || control_index > sync.follow_index) {
                        uint64_t proposed;
                        if (!djlink_sync_follow(&sync, control_index, predicted, now, &proposed)) { candidate.valid = false; }
                        else { new_control = true; }
                    }
                } else {
                    candidate.valid = false;
                    sync.locked_count = 0;
                    if (sync.state == DJLINK_SYNC_LOCKED) { sync.state = DJLINK_SYNC_FOLLOWING; }
                }
            } else { candidate.valid = false; }
        }
        if (new_control || (log_physical && !sync.has_projection)) {
            if (phase_valid && new_control) {
                ESP_LOGI("djlink_sync", "state,v2,%s,%08" PRIx32 ",%08" PRIx32 ",%" PRIu32 ",%s,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRId64,
                         board.board_name, boot_id, session, sync.grid.epoch, sync_state_name(sync.state), control_index,
                         correction.target_us, correction.period_q16, correction.phase_us);
            } else {
                ESP_LOGI("djlink_sync", "state,v2,%s,%08" PRIx32 ",%08" PRIx32 ",%" PRIu32 ",%s,na,na,%" PRIu64 ",na",
                         board.board_name, boot_id, session, sync.grid.epoch, sync_state_name(sync.state), sync.period_q16);
            }
        }
        portENTER_CRITICAL(&counter_lock);
        if (link_generation == generation && link_session == session && (!high || !sync.has_projection || !sync.has_index)) { reservation = candidate; }
        portEXIT_CRITICAL(&counter_lock);
        if (sync.state != reported) {
            ESP_LOGI("djlink_sync", "transition board=%s generation=%" PRIu32 " session=%08" PRIx32
                     " from=%s to=%s reason=%s phase_slew_enabled=1",
                     board.board_name, generation, session, sync_state_name(reported), sync_state_name(sync.state),
                     session == 0 ? "disconnected" : sync.has_projection ? "valid" : "expired_or_invalidated");
            reported = sync.state;
        }
        if (now - last_report_us >= 5000000) {
            last_report_us = now;
            ESP_LOGI("djlink_sync", "stats board=%s state=%s rx_valid=%" PRIu32 " rejected=%" PRIu32
                     " bad_frame=%" PRIu32 " wrong_session=%" PRIu32 " old_seq=%" PRIu32 " old_model=%" PRIu32
                     " expired=%" PRIu32 " old_projection=%" PRIu32 " bad_target=%" PRIu32 " reversed_time=%" PRIu32
                     " generation_drop=%" PRIu32 " stack_free=%u phase_slew_enabled=1",
                     board.board_name, sync_state_name(sync.state), rx_valid, rx_rejected,
                     rejection[1], rejection[2], rejection[3], rejection[4], rejection[5], rejection[6], rejection[7], rejection[8],
                     generation_drop, (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
    }
}

static void logger_task(void *argument)
{
    (void)argument;
    int64_t last_out_us = 0;
    int64_t last_in_us = 0;
    TickType_t last_report = xTaskGetTickCount();
    while (true) {
        probe_event_t event;
        if (xQueueReceive(event_queue, &event, pdMS_TO_TICKS(100)) == pdTRUE) {
            int64_t *previous_us = event.output ? &last_out_us : &last_in_us;
            int64_t interval_us = *previous_us ? event.timestamp_us - *previous_us : 0;
            *previous_us = event.timestamp_us;
            ESP_LOGI(tag, "edge,v1,%s,%08" PRIx32 ",%s,%" PRIu32 ",%" PRId64 ",%" PRId64 ",%" PRIu64 ",%" PRIu64,
                     board.board_name, boot_id, event.output ? "out" : "in", event.sequence,
                     event.timestamp_us, interval_us, event.alarm_tick, event.late_us);
            if (event.output && event.mapped) {
                ESP_LOGI("djlink_sync", "beat,v2,%s,%08" PRIx32 ",%08" PRIx32 ",%" PRIu32 ",%" PRIu64 ",%" PRIu64 ",%" PRId64 ",%" PRIu32,
                         board.board_name, boot_id, event.session, event.epoch, event.beat_index,
                         event.target_us, event.timestamp_us, event.bpm_milli);
            }
            if (event.grid_changed || event.grid_failed) {
                ESP_LOGI("djlink_sync", "grid_%s board=%s session=%08" PRIx32 " generation=%" PRIu32
                         " revision=%" PRIu32 " epoch=%" PRIu32 " bpm_milli=%" PRIu32
                         " target_local_us=%" PRIu64 " actual_local_us=%" PRId64,
                         event.grid_changed ? "applied" : "rejected", board.board_name, event.session,
                         event.generation, event.revision, event.epoch, event.bpm_milli,
                         timer_origin_us + event.alarm_tick, event.timestamp_us);
            }
        }
        TickType_t now = xTaskGetTickCount();
        if ((TickType_t)(now - last_report) >= pdMS_TO_TICKS(5000)) {
            last_report = now;
            portENTER_CRITICAL(&counter_lock);
            probe_counters_t snapshot = counters;
            portEXIT_CRITICAL(&counter_lock);
            int64_t in_age_us = last_in_us ? esp_timer_get_time() - last_in_us : -1;
            ESP_LOGI(tag, "stats board=%s boot=%08" PRIx32 " out=%" PRIu32 " in=%" PRIu32
                     " out_drop=%" PRIu32 " in_drop=%" PRIu32 " skipped=%" PRIu32
                     " driver_errors=%" PRIu32 " in_age_us=%" PRId64
                     " reservation_rejected=%" PRIu32 " duplicate_prevented=%" PRIu32
                     " mailbox_overwrite=%" PRIu32 " sync_missed=%" PRIu32
                     " phase_applied=%" PRIu32 " control_rejected=%" PRIu32 " commit_rejected=%" PRIu32,
                     board.board_name, boot_id, snapshot.out_count, snapshot.in_count,
                     snapshot.out_drop, snapshot.in_drop, snapshot.skipped, snapshot.driver_errors, in_age_us,
                     snapshot.reservation_rejected, snapshot.duplicate_prevented, snapshot.mailbox_overwrite, snapshot.sync_missed,
                     snapshot.phase_applied, snapshot.control_rejected, snapshot.commit_rejected);
        }
    }
}

esp_err_t djlink_probe_start(const djlink_probe_config_t *config)
{
    if (event_queue != NULL) { return ESP_ERR_INVALID_STATE; }
    if (config == NULL || config->board_name == NULL || config->out_gpio == config->in_gpio ||
        !GPIO_IS_VALID_OUTPUT_GPIO(config->out_gpio) || !GPIO_IS_VALID_GPIO(config->in_gpio)) {
        return ESP_ERR_INVALID_ARG;
    }
    board = *config;
    boot_id = esp_random();
    event_queue = xQueueCreate(64, sizeof(probe_event_t));
    if (event_queue == NULL) { return ESP_ERR_NO_MEM; }
    beat_queue = xQueueCreate(1, sizeof(beat_message_t));
    if (beat_queue == NULL) { return ESP_ERR_NO_MEM; }
    if (!board.disable_gpio) {
        ESP_RETURN_ON_ERROR(gpio_set_level(board.out_gpio, 0), tag, "output latch");
        const gpio_config_t output_config = {
            .pin_bit_mask = 1ULL << board.out_gpio, .mode = GPIO_MODE_OUTPUT, .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_RETURN_ON_ERROR(gpio_config(&output_config), tag, "output config");
        const gpio_config_t input_config = {
            .pin_bit_mask = 1ULL << board.in_gpio, .mode = GPIO_MODE_INPUT,
            .pull_down_en = GPIO_PULLDOWN_ENABLE, .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_RETURN_ON_ERROR(gpio_config(&input_config), tag, "input config");
        ESP_RETURN_ON_ERROR(gpio_install_isr_service(0), tag, "GPIO ISR service ownership");
        ESP_RETURN_ON_ERROR(gpio_isr_handler_add(board.in_gpio, input_rise, NULL), tag, "input ISR");
    }
    gptimer_handle_t timer;
    const gptimer_config_t timer_config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP, .resolution_hz = 1000000,
    };
    ESP_RETURN_ON_ERROR(gptimer_new_timer(&timer_config, &timer), tag, "timer allocation");
    const gptimer_event_callbacks_t callbacks = {.on_alarm = timer_alarm};
    ESP_RETURN_ON_ERROR(gptimer_register_event_callbacks(timer, &callbacks, NULL), tag, "timer callback");
    ESP_RETURN_ON_ERROR(gptimer_enable(timer), tag, "timer enable");
    ESP_RETURN_ON_ERROR(gptimer_set_raw_count(timer, 0), tag, "timer count");
    const gptimer_alarm_config_t first_alarm = {.alarm_count = DJLINK_PROBE_PERIOD_US};
    ESP_RETURN_ON_ERROR(gptimer_set_alarm_action(timer, &first_alarm), tag, "first alarm");
    if (xTaskCreate(logger_task, "probe_logger", 4096, NULL, 5, NULL) != pdPASS) { return ESP_ERR_NO_MEM; }
    if (!board.disable_gpio) {
        ESP_RETURN_ON_ERROR(gpio_set_intr_type(board.in_gpio, GPIO_INTR_POSEDGE), tag, "input edge");
        ESP_RETURN_ON_ERROR(gpio_intr_enable(board.in_gpio), tag, "input enable");
    }
    ESP_LOGI(tag, "start board=%s boot=%08" PRIx32 " out_gpio=%d in_gpio=%d bpm=120 period_us=500000 width_us=3000 initial_state=free_run phase_slew_enabled=%d",
             board.board_name, boot_id, board.out_gpio, board.in_gpio, !board.master);
    ESP_RETURN_ON_ERROR(gptimer_start(timer), tag, "timer start");
    uint64_t before = (uint64_t)esp_timer_get_time(), count;
    ESP_RETURN_ON_ERROR(gptimer_get_raw_count(timer, &count), tag, "timer origin");
    uint64_t after = (uint64_t)esp_timer_get_time();
    uint64_t midpoint = before + (after - before) / 2;
    if (midpoint < count) { return ESP_ERR_INVALID_STATE; }
    portENTER_CRITICAL(&counter_lock);
    timer_origin_us = midpoint - count;
    physical_grid = (djlink_deck_snapshot_t){.revision = 1, .epoch = 1, .bpm_milli = 120000,
        .grid_master_us = timer_origin_us};
    portEXIT_CRITICAL(&counter_lock);
    ESP_LOGI("djlink_sync", "timer_origin board=%s origin_us=%" PRIu64 " capture_width_us=%" PRIu64 " master=%d",
             board.board_name, timer_origin_us, after - before, board.master);
    if (!board.master && xTaskCreate(sync_task, "beat_sync", 4096, NULL, 6, NULL) != pdPASS) { return ESP_ERR_NO_MEM; }
    return ESP_OK;
}
