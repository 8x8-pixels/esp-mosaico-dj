#include <inttypes.h>
#include <stdatomic.h>
#include "djlink_beat_link.h"
#include "djlink_probe.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "nimble/nimble_port.h"

typedef struct {
    bool valid, exhausted;
    uint32_t generation, session, reason;
    uint64_t generated_us, expires_us;
    djlink_beat_frame_t frame;
} projection_t;

static QueueHandle_t projections;
static bool master, active;
static uint16_t connection, beat_handle;
static uint32_t generation, session, sequence, sent_model;
static uint32_t publish_generation, model_sequence;
static uint64_t last_publish_us, last_report_us;
static uint32_t tx_errors, tx_states, tx_invalidates, rx_valid, rx_rejected;
static atomic_uint overwritten;
static projection_t host_projection;
static struct ble_npl_event projection_event;
static uint64_t last_invalidate_us;
static void (*failure_handler)(const char *, int);

static void projection_available(struct ble_npl_event *event)
{
    (void)event;
    djlink_beat_link_tick();
}

esp_err_t djlink_beat_link_init(bool central, void (*failure)(const char *, int))
{
    master = central; failure_handler = failure;
    projections = xQueueCreate(1, sizeof(projection_t));
    ble_npl_event_init(&projection_event, projection_available, NULL);
    return projections != NULL ? ESP_OK : ESP_ERR_NO_MEM;
}

void djlink_beat_link_reset(void)
{
    active = false;
    djlink_probe_link(0, 0);
}

void djlink_beat_link_ready(uint16_t conn_handle, uint16_t handle, uint32_t session_id, uint32_t connection_generation)
{
    connection = conn_handle; beat_handle = handle; session = session_id; generation = connection_generation;
    sequence = sent_model = 0;
    last_invalidate_us = 0;
    host_projection = (projection_t){0};
    tx_errors = tx_states = tx_invalidates = rx_valid = rx_rejected = 0;
    last_report_us = (uint64_t)esp_timer_get_time();
    active = true;
    djlink_probe_link(session, generation);
}

void djlink_beat_link_publish(const djlink_clock_t *clock, uint32_t connection_generation)
{
    uint64_t now = (uint64_t)esp_timer_get_time();
    if (publish_generation != connection_generation) {
        publish_generation = connection_generation; model_sequence = 0; last_publish_us = 0;
    }
    if (last_publish_us && now - last_publish_us < 250000) { return; }
    last_publish_us = now;
    projection_t item = {.generation = connection_generation, .session = clock->session, .generated_us = now};
    if (model_sequence == UINT32_MAX) { item.exhausted = true; }
    else {
        ++model_sequence;
        djlink_deck_snapshot_t grid, pending;
        bool has_pending;
        djlink_probe_master_grid(&grid, &pending, &has_pending);
        uint64_t index, target;
        if (has_pending && now <= INT64_MAX - 100000 && djlink_deck_grid_next(&grid, now + 100000, &index, &target) &&
            target >= pending.effective_master_us) { grid = pending; }
        item.valid = djlink_beat_project_grid(clock, &grid, now, 1, model_sequence, &item.frame);
        djlink_clock_estimate_t estimate = djlink_clock_snapshot(clock, now);
        item.reason = estimate.quality == DJLINK_CLOCK_VALID ? 2 : 1;
        uint64_t oldest = clock->last_t4 < estimate.newest_master_rx_us ? clock->last_t4 : estimate.newest_master_rx_us;
        if (oldest <= INT64_MAX - DJLINK_CLOCK_STALE_US) { item.expires_us = oldest + DJLINK_CLOCK_STALE_US; }
        else { item.valid = false; }
    }
    if (uxQueueMessagesWaiting(projections)) { atomic_fetch_add(&overwritten, 1); }
    xQueueOverwrite(projections, &item);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &projection_event);
}

void djlink_beat_link_tick(void)
{
    if (!active) { return; }
    uint64_t now = (uint64_t)esp_timer_get_time();
    if (master) {
        projection_t update;
        if (xQueueReceive(projections, &update, 0) == pdTRUE) { host_projection = update; }
        projection_t item = host_projection;
        bool present = item.generation == generation && item.session == session;
        if (sequence == UINT32_MAX || (present && item.exhausted)) {
            failure_handler("beat sequence exhausted", BLE_HS_EINVAL); return;
        }
        bool valid = present && item.valid && now >= item.generated_us && now - item.generated_us < 1000000 && now < item.expires_us;
        bool send = valid ? item.frame.model_sequence != sent_model : last_invalidate_us == 0 || now - last_invalidate_us >= 250000;
        if (send) {
            djlink_deck_snapshot_t grid, pending;
            bool has_pending;
            djlink_probe_master_grid(&grid, &pending, &has_pending);
            djlink_beat_frame_t frame = valid ? item.frame : (djlink_beat_frame_t){
                .kind = DJLINK_BEAT_INVALIDATE, .session = session, .epoch = grid.epoch, .reason = present && !item.valid ? item.reason : 1,
            };
            frame.sequence = ++sequence;
            uint8_t bytes[DJLINK_BEAT_STATE_SIZE];
            size_t length = valid ? DJLINK_BEAT_STATE_SIZE : DJLINK_BEAT_INVALIDATE_SIZE;
            int status = BLE_HS_EINVAL;
            if (djlink_beat_encode(bytes, sizeof(bytes), &frame)) {
                struct os_mbuf *buffer = ble_hs_mbuf_from_flat(bytes, length);
                status = buffer ? ble_gattc_write_no_rsp(connection, beat_handle, buffer) : BLE_HS_ENOMEM;
            }
            if (valid) { sent_model = frame.model_sequence; }
            else { last_invalidate_us = now; }
            if (status != 0) { ++tx_errors; }
            else if (valid) { ++tx_states; }
            else { ++tx_invalidates; }
        }
    }
    if (now - last_report_us >= 5000000) {
        last_report_us = now;
        ESP_LOGI("djlink_sync", "link generation=%" PRIu32 " session=%08" PRIx32
                 " tx_state=%" PRIu32 " tx_invalidate=%" PRIu32 " tx_errors=%" PRIu32
                 " rx_valid=%" PRIu32 " rejected=%" PRIu32 " mailbox_overwrite=%u",
                 generation, session, tx_states, tx_invalidates, tx_errors, rx_valid, rx_rejected, atomic_load(&overwritten));
    }
}

int djlink_beat_link_receive(uint16_t conn_handle, struct os_mbuf *buffer, uint64_t received_us)
{
    uint8_t bytes[DJLINK_BEAT_STATE_SIZE];
    djlink_beat_frame_t frame;
    uint16_t length = OS_MBUF_PKTLEN(buffer);
    if (master || !active || conn_handle != connection || length > sizeof(bytes) ||
        os_mbuf_copydata(buffer, 0, length, bytes) != 0 || !djlink_beat_decode(bytes, length, &frame) || frame.session != session) {
        ++rx_rejected; return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    ++rx_valid;
    djlink_probe_beat(&frame, generation, received_us);
    return 0;
}
