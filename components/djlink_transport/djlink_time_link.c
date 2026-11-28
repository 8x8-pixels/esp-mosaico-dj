#include <inttypes.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "djlink_time_link.h"
#include "djlink_time.h"
#include "djlink_clock.h"
#include "djlink_beat_link.h"
#include "djlink_deck_link.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"

typedef struct {
    uint32_t attempts, valid, timeouts, tx_errors, rejected, queue_drop, cancelled;
    uint32_t malformed, mismatch, late, invalid_clock, negative_rtt;
} time_counters_t;

typedef struct {
    bool sample;
    bool deck_wake;
    bool final;
    bool outstanding;
    uint32_t generation, session, sequence;
    djlink_time_frame_t frame;
    uint64_t t4, interval_us;
    time_counters_t counters;
} time_event_t;

static bool master;
static bool active;
static uint16_t connection;
static uint16_t request_handle;
static uint16_t response_handle;
static uint32_t generation;
static uint32_t sequence;
static uint32_t last_received_sequence;
static unsigned consecutive_failures;
static uint64_t previous_t1;
static uint64_t pending_interval_us;
static int64_t last_report_us;
static djlink_time_pending_t pending;
static time_counters_t counters;
static QueueHandle_t log_queue;
static atomic_uint published_generation;
static struct ble_npl_callout tick_callout;
static void (*link_failure)(const char *, int);

static bool decode_buffer(struct os_mbuf *buffer, djlink_time_frame_t *frame)
{
    uint8_t bytes[DJLINK_TIME_RESP_SIZE];
    uint16_t length = OS_MBUF_PKTLEN(buffer);
    return length <= sizeof(bytes) && os_mbuf_copydata(buffer, 0, length, bytes) == 0 &&
        djlink_time_decode(bytes, length, frame);
}

static void enqueue(time_event_t *event)
{
    event->generation = generation;
    event->session = pending.session;
    event->outstanding = pending.pending;
    if (xQueueSend(log_queue, event, 0) != pdTRUE) { ++counters.queue_drop; }
}

static void failed_attempt(void)
{
    pending.pending = false;
    if (++consecutive_failures >= 3) {
        active = false;
        link_failure("clock consecutive failures=3", BLE_HS_ETIMEOUT);
    }
}

static void send_request(void)
{
    if (sequence == UINT32_MAX) {
        active = false;
        link_failure("clock sequence exhausted", BLE_HS_EINVAL);
        return;
    }
    ++sequence;
    ++counters.attempts;
    djlink_time_frame_t frame = {.kind = DJLINK_TIME_REQ, .session = pending.session, .sequence = sequence};
    uint8_t bytes[DJLINK_TIME_REQ_SIZE];
    djlink_time_encode(bytes, &frame);
    struct os_mbuf *buffer = ble_hs_mbuf_from_flat(bytes, sizeof(bytes));
    if (buffer == NULL) { ++counters.tx_errors; failed_attempt(); return; }
    uint8_t timestamp[8];
    uint64_t t1 = (uint64_t)esp_timer_get_time();
    djlink_put_u64(timestamp, t1);
    int status = os_mbuf_copyinto(buffer, 16, timestamp, sizeof(timestamp));
    if (status == 0) { status = ble_gattc_write_no_rsp(connection, request_handle, buffer); }
    else { os_mbuf_free_chain(buffer); }
    pending_interval_us = previous_t1 ? t1 - previous_t1 : 0;
    previous_t1 = t1;
    if (status != 0) { ++counters.tx_errors; failed_attempt(); return; }
    pending.pending = true;
    pending.sequence = sequence;
    pending.t1 = t1;
}

static void tick(struct ble_npl_event *event)
{
    (void)event;
    if (!active) { return; }
    uint64_t now = (uint64_t)esp_timer_get_time();
    bool timed_out = master && pending.pending && now - pending.t1 >= DJLINK_TIME_TIMEOUT_US;
    if (timed_out) { ++counters.timeouts; failed_attempt(); }
    if (active && master && !pending.pending && !timed_out) { send_request(); }
    if (!active) { return; }
    djlink_beat_link_tick();
    if (!active) { return; }
    if ((int64_t)now - last_report_us >= 5000000) {
        time_event_t report = {.counters = counters};
        enqueue(&report);
        last_report_us = (int64_t)now;
    }
    if (active) { ble_npl_callout_reset(&tick_callout, ble_npl_time_ms_to_ticks32(250)); }
}

int djlink_time_link_request(uint16_t conn_handle, struct os_mbuf *buffer, int64_t t2)
{
    djlink_time_frame_t frame;
    if (master || !active || conn_handle != connection) {
        ++counters.rejected; ++counters.mismatch;
        return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    if (!decode_buffer(buffer, &frame)) {
        ++counters.rejected; ++counters.malformed;
        return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    if (!djlink_time_request_valid(&frame, pending.session, last_received_sequence)) {
        ++counters.rejected;
        ++counters.mismatch;
        return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    last_received_sequence = frame.sequence;
    ++counters.attempts;
    frame.kind = DJLINK_TIME_RESP;
    frame.t2 = (uint64_t)t2;
    uint8_t bytes[DJLINK_TIME_RESP_SIZE];
    djlink_time_encode(bytes, &frame);
    struct os_mbuf *response = ble_hs_mbuf_from_flat(bytes, sizeof(bytes));
    if (response == NULL) { ++counters.tx_errors; return BLE_ATT_ERR_INSUFFICIENT_RES; }
    uint8_t timestamp[8];
    djlink_put_u64(timestamp, (uint64_t)esp_timer_get_time());
    int status = os_mbuf_copyinto(response, 32, timestamp, sizeof(timestamp));
    if (status == 0) { status = ble_gatts_notify_custom(connection, response_handle, response); }
    else { os_mbuf_free_chain(response); }
    if (status == 0) { ++counters.valid; } else { ++counters.tx_errors; }
    return status == 0 ? 0 : BLE_ATT_ERR_UNLIKELY;
}

void djlink_time_link_response(uint16_t conn_handle, uint16_t handle, struct os_mbuf *buffer, int64_t t4)
{
    djlink_time_frame_t frame;
    if (!master || !active || conn_handle != connection || handle != response_handle) {
        ++counters.rejected; ++counters.mismatch;
        return;
    }
    if (!decode_buffer(buffer, &frame)) {
        ++counters.rejected; ++counters.malformed;
        return;
    }
    djlink_time_result_t result = djlink_time_observation_result(&pending, &frame, (uint64_t)t4);
    if (result != DJLINK_TIME_VALID) {
        ++counters.rejected;
        if (result == DJLINK_TIME_MISMATCH) { ++counters.mismatch; }
        else if (result == DJLINK_TIME_LATE) { ++counters.late; }
        else if (result == DJLINK_TIME_NEGATIVE_RTT) { ++counters.negative_rtt; }
        else { ++counters.invalid_clock; }
        return;
    }
    pending.pending = false;
    consecutive_failures = 0;
    ++counters.valid;
    time_event_t observation = {
        .sample = true, .sequence = frame.sequence, .frame = frame, .t4 = (uint64_t)t4,
        .interval_us = pending_interval_us,
    };
    enqueue(&observation);
}

static int compare_rtt(const void *left, const void *right)
{
    uint32_t left_value = *(const uint32_t *)left;
    uint32_t right_value = *(const uint32_t *)right;
    return (left_value > right_value) - (left_value < right_value);
}

static void logger(void *argument)
{
    (void)argument;
    uint32_t window[64];
    size_t count = 0, cursor = 0;
    uint32_t logger_generation = 0;
    static djlink_clock_t clock_model;
    djlink_clock_quality_t reported_quality = DJLINK_CLOCK_EMPTY;
    while (true) {
        if (master && logger_generation != 0 && logger_generation != atomic_load(&published_generation)) {
            ESP_LOGI("djlink_clock", "reset generation=%" PRIu32 " reason=generation_changed", logger_generation);
            djlink_clock_reset(&clock_model, 0);
            logger_generation = 0;
            count = cursor = 0;
            reported_quality = DJLINK_CLOCK_EMPTY;
        }
        if (master) { djlink_deck_link_clock_service(&clock_model, logger_generation); }
        if (master && logger_generation != 0) {
            djlink_beat_link_publish(&clock_model, logger_generation);
            djlink_clock_estimate_t current = djlink_clock_snapshot(&clock_model, (uint64_t)esp_timer_get_time());
            if (current.quality != reported_quality) {
                ESP_LOGI("djlink_clock", "transition model=v1 generation=%" PRIu32 " session=%08" PRIx32
                         " from=%s to=%s age_us=%" PRIu64 " used=%u span_us=%" PRIu64 " drift_ppm=%.3f rms_us=%.3f",
                         logger_generation, current.session, djlink_clock_quality_name(reported_quality),
                         djlink_clock_quality_name(current.quality), current.age_us, (unsigned)current.used,
                         current.span_us, current.drift_ppm, current.residual_rms_us);
                reported_quality = current.quality;
            }
        }
        time_event_t event;
        if (xQueueReceive(log_queue, &event, pdMS_TO_TICKS(250)) != pdTRUE) { continue; }
        if (event.deck_wake) { continue; }
        if (!event.final && event.generation != atomic_load(&published_generation)) { continue; }
        if (!event.final && event.generation != logger_generation) {
            logger_generation = event.generation;
            count = cursor = 0;
            djlink_clock_reset(&clock_model, event.session);
            reported_quality = DJLINK_CLOCK_EMPTY;
        }
        if (event.sample) {
            const djlink_clock_sample_t clock_sample = {
                .session = event.session, .sequence = event.sequence,
                .t1 = event.frame.t1, .t2 = event.frame.t2, .t3 = event.frame.t3, .t4 = event.t4,
            };
            djlink_clock_add(&clock_model, &clock_sample);
            djlink_time_metrics_t metrics = djlink_time_metrics(&event.frame, event.t4);
            window[cursor++ % 64] = metrics.rtt_us;
            if (count < 64) { ++count; }
            ESP_LOGI("djlink_time", "sample,v2,%" PRIu32 ",%08" PRIx32 ",%" PRIu32 ",%" PRIu64
                     ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu32 ",%" PRId64 ",%u,%" PRIu64,
                     event.generation, event.session, event.sequence, event.frame.t1, event.frame.t2,
                     event.frame.t3, event.t4, metrics.rtt_us, metrics.offset_floor_us, metrics.offset_half_us, event.interval_us);
        } else {
            uint32_t sorted[64];
            size_t stats_count = event.generation == logger_generation ? count : 0;
            for (size_t index = 0; index < stats_count; ++index) { sorted[index] = window[index]; }
            qsort(sorted, stats_count, sizeof(sorted[0]), compare_rtt);
            uint32_t p50 = stats_count ? sorted[(stats_count * 50 + 99) / 100 - 1] : 0;
            uint32_t p95 = stats_count ? sorted[(stats_count * 95 + 99) / 100 - 1] : 0;
            uint32_t p99 = stats_count ? sorted[(stats_count * 99 + 99) / 100 - 1] : 0;
            ESP_LOGI("djlink_time", "stats role=%s generation=%" PRIu32 " session=%08" PRIx32
                     " attempts=%" PRIu32 " valid=%" PRIu32 " timeouts=%" PRIu32 " tx_errors=%" PRIu32
                     " rejected=%" PRIu32 " queue_drop=%" PRIu32 " cancelled=%" PRIu32
                     " malformed=%" PRIu32 " mismatch=%" PRIu32 " late=%" PRIu32 " invalid_clock=%" PRIu32 " negative_rtt=%" PRIu32
                     " pending=%d final=%d window_n=%u rtt_p50_us=%" PRIu32 " rtt_p95_us=%" PRIu32 " rtt_p99_us=%" PRIu32 " rtt_max_us=%" PRIu32,
                     master ? "master" : "slave", event.generation, event.session, event.counters.attempts,
                     event.counters.valid, event.counters.timeouts, event.counters.tx_errors, event.counters.rejected,
                     event.counters.queue_drop, event.counters.cancelled, event.counters.malformed, event.counters.mismatch,
                     event.counters.late, event.counters.invalid_clock, event.counters.negative_rtt,
                     event.outstanding, event.final, (unsigned)stats_count, p50, p95, p99,
                     stats_count ? sorted[stats_count - 1] : 0);
            if (master && event.final && event.generation == logger_generation) {
                djlink_clock_reset(&clock_model, 0);
                logger_generation = 0;
                count = cursor = 0;
                reported_quality = DJLINK_CLOCK_EMPTY;
                ESP_LOGI("djlink_clock", "reset generation=%" PRIu32 " reason=link_closed", event.generation);
            } else if (master && !event.final) {
                djlink_clock_estimate_t estimate = djlink_clock_snapshot(&clock_model, (uint64_t)esp_timer_get_time());
                ESP_LOGI("djlink_clock", "estimate model=v1 generation=%" PRIu32 " session=%08" PRIx32
                         " state=%s fit=%d observations=%" PRIu32 " invalid=%" PRIu32
                         " buckets=%u candidates=%u used=%u residual_rejected=%u span_us=%" PRIu64 " age_us=%" PRIu64
                         " min_rtt_us=%" PRIu32 " a=%.12f drift_ppm=%.3f rms_us=%.3f"
                         " master_ref_us=%" PRIu64 " slave_ref_us=%" PRIu64 " correction_us=%.3f b_approx_us=%.3f offset_approx_us=%.3f stack_free=%u",
                         event.generation, event.session, djlink_clock_quality_name(estimate.quality), estimate.fit_available,
                         estimate.observations, estimate.invalid, (unsigned)estimate.buckets, (unsigned)estimate.candidates,
                         (unsigned)estimate.used, (unsigned)estimate.residual_rejected, estimate.span_us, estimate.age_us,
                         estimate.min_rtt_us, estimate.a, estimate.drift_ppm, estimate.residual_rms_us,
                         estimate.master_ref_us, estimate.slave_ref_us, estimate.correction_us,
                         estimate.b_approx_us, estimate.offset_approx_us, (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
        }
    }
}

void djlink_time_link_reset(void)
{
    active = false;
    djlink_deck_link_reset();
    djlink_beat_link_reset();
    ble_npl_callout_stop(&tick_callout);
    if (pending.pending) { ++counters.cancelled; }
    pending.pending = false;
    if (generation != 0) {
        time_event_t final_report = {.final = true, .counters = counters};
        enqueue(&final_report);
    }
    atomic_store(&published_generation, 0);
    pending = (djlink_time_pending_t){0};
    generation = 0;
}

void djlink_time_link_ready(uint16_t conn_handle, uint32_t session, uint32_t connection_generation,
                            uint16_t request_value_handle, uint16_t response_value_handle)
{
    connection = conn_handle; generation = connection_generation;
    request_handle = request_value_handle; response_handle = response_value_handle;
    pending = (djlink_time_pending_t){.session = session};
    counters = (time_counters_t){0};
    sequence = last_received_sequence = consecutive_failures = 0;
    previous_t1 = 0;
    last_report_us = esp_timer_get_time();
    atomic_store(&published_generation, generation);
    active = true;
    ble_npl_callout_reset(&tick_callout, ble_npl_time_ms_to_ticks32(250));
    ESP_LOGI("djlink_time", "clock_link_ready role=%s protocol=4 generation=%" PRIu32
             " session=%08" PRIx32 " mtu=%u period_us=250000 timeout_us=1000000 nimble_log=WARN",
             master ? "master" : "slave", generation, session, ble_att_mtu(connection));
}

void djlink_time_link_wake(void)
{
    time_event_t event = {.deck_wake = true};
    if (log_queue != NULL) { xQueueSend(log_queue, &event, 0); }
}

esp_err_t djlink_time_link_init(bool central, void (*failure_handler)(const char *, int))
{
    master = central;
    link_failure = failure_handler;
    log_queue = xQueueCreate(64, sizeof(time_event_t));
    if (log_queue == NULL) { return ESP_ERR_NO_MEM; }
    ble_npl_callout_init(&tick_callout, nimble_port_get_dflt_eventq(), tick, NULL);
    if (xTaskCreate(logger, "time_logger", 4096, NULL, 4, NULL) != pdPASS) { return ESP_ERR_NO_MEM; }
    return ESP_OK;
}
