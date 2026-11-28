#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include "djlink_deck_link.h"
#include "djlink_deck.h"
#include "djlink_deck_clock.h"
#include "djlink_deck_app.h"
#include "djlink_probe.h"
#include "djlink_time_link.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"

typedef struct {
    uint32_t session, generation;
} link_t;

typedef struct {
    uint32_t generation;
    bool console, status;
    djlink_deck_frame_t frame;
} message_t;

typedef struct {
    uint32_t id, session, generation;
    uint64_t planned_us, target_us;
} query_t;

typedef struct {
    uint32_t id;
    djlink_deck_context_t context;
} reply_t;

typedef struct {
    unsigned kind;
    query_t query;
    uint32_t sender;
    uint32_t app_token;
    djlink_deck_request_t request;
} work_t;

typedef struct {
    uint32_t token;
    djlink_deck_app_request_t request;
} app_request_t;

static const char *tag = "djlink_deck";
static bool master, host_active;
static uint16_t connection, value_handle;
static uint32_t host_session, host_generation, tx_sequence, rx_sequence;
static portMUX_TYPE link_lock = portMUX_INITIALIZER_UNLOCKED;
static link_t published_link;
static QueueHandle_t incoming, outgoing, queries, replies, app_requests, app_results;
static TaskHandle_t deck_task_handle;
static esp_timer_handle_t deadline_timer;
static struct ble_npl_callout host_callout;
static struct ble_npl_event send_event;
static void (*failure_handler)(const char *, int);
static atomic_uint queue_drop, tx_errors, rejected;
static atomic_uint app_token_sequence, app_request_drop, app_result_drop;
static atomic_uint app_late, app_resync;
static atomic_bool grid_failure;
static djlink_deck_app_view_t published_app_view;
static djlink_deck_coordinator_t coordinator;
static djlink_deck_coordinator_t proposed_coordinator;
static djlink_deck_follower_t follower;
static djlink_deck_follower_t proposed_follower;

static link_t read_link(void)
{
    portENTER_CRITICAL(&link_lock);
    link_t link = published_link;
    portEXIT_CRITICAL(&link_lock);
    return link;
}

static void wake_deck(void)
{
    if (deck_task_handle != NULL) { xTaskNotifyGive(deck_task_handle); }
}

static void publish_app_result(uint32_t token, uint32_t status, const djlink_deck_result_t *result)
{
    if (token == 0 || result == NULL) { return; }
    djlink_deck_app_result_t item = {.token = token, .status = status, .result = *result};
    if (xQueueSend(app_results, &item, 0) != pdTRUE) { atomic_fetch_add(&app_result_drop, 1); }
}

static void publish_app_view(link_t link, uint64_t now)
{
    djlink_deck_app_view_t view = {.session = link.session, .generation = link.generation,
        .published_local_us = now, .connected = link.session != 0,
        .request_queue_drop = atomic_load(&app_request_drop),
        .result_queue_drop = atomic_load(&app_result_drop), .late_count = atomic_load(&app_late),
        .resync_count = atomic_load(&app_resync)};
    if (master) {
        view.synchronized = coordinator.synchronized;
        view.active = coordinator.active;
        view.has_staged = coordinator.pending;
        if (view.has_staged) { view.staged = coordinator.staged; view.staged_local_effective_us = coordinator.staged.effective_master_us; }
    } else {
        view.synchronized = follower.synchronized;
        view.active = follower.active;
        view.has_staged = follower.pending;
        if (view.has_staged) { view.staged = follower.staged; view.staged_local_effective_us = follower.staged.effective_slave_us; }
    }
    portENTER_CRITICAL(&link_lock);
    view.publish_sequence = published_app_view.publish_sequence == UINT32_MAX ? 1 : published_app_view.publish_sequence + 1;
    published_app_view = view;
    portEXIT_CRITICAL(&link_lock);
}

static void deadline(void *argument)
{
    (void)argument;
    wake_deck();
}

static void arm_deadline(uint64_t target)
{
    esp_timer_stop(deadline_timer);
    uint64_t now = (uint64_t)esp_timer_get_time();
    if (target > now && esp_timer_start_once(deadline_timer, target - now) != ESP_OK) {
        atomic_fetch_add(&rejected, 1);
    }
}

static void host_send(struct ble_npl_event *event)
{
    (void)event;
    if (!host_active) { return; }
    if (atomic_exchange(&grid_failure, false)) { failure_handler("physical grid apply failed", BLE_HS_EINVAL); return; }
    message_t item;
    for (unsigned count = 0; count < 4 && xQueueReceive(outgoing, &item, 0) == pdTRUE; ++count) {
        if (item.generation != host_generation || item.frame.session != host_session) { continue; }
        if (tx_sequence == UINT32_MAX) { failure_handler("deck sequence exhausted", BLE_HS_EINVAL); return; }
        item.frame.sequence = ++tx_sequence;
        uint8_t bytes[120];
        size_t length = djlink_deck_frame_size(item.frame.type);
        if (!djlink_deck_encode(bytes, sizeof(bytes), &item.frame)) { atomic_fetch_add(&rejected, 1); continue; }
        struct os_mbuf *buffer = ble_hs_mbuf_from_flat(bytes, length);
        int result = buffer == NULL ? BLE_HS_ENOMEM : master ?
            ble_gattc_write_no_rsp(connection, value_handle, buffer) :
            ble_gatts_notify_custom(connection, value_handle, buffer);
        if (result != 0) { atomic_fetch_add(&tx_errors, 1); }
    }
    ble_npl_callout_reset(&host_callout, ble_npl_time_ms_to_ticks32(20));
}

static void send_frame(link_t link, djlink_deck_frame_t *frame)
{
    frame->sender = master ? 1 : 2; frame->session = link.session; frame->sequence = 1;
    message_t item = {.generation = link.generation, .frame = *frame};
    if (xQueueSend(outgoing, &item, 0) != pdTRUE) { atomic_fetch_add(&queue_drop, 1); }
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &send_event);
}

static void send_snapshot(link_t link, const djlink_deck_snapshot_t *snapshot)
{
    djlink_deck_frame_t frame = {.type = DJLINK_DECK_SNAPSHOT, .body.snapshot = *snapshot};
    send_frame(link, &frame);
}

static void send_ack(link_t link, uint32_t revision, uint32_t status, uint64_t applied_us)
{
    djlink_deck_frame_t frame = {.type = DJLINK_DECK_ACK, .body.ack = {
        .revision = revision, .status = status, .local_applied_us = status == DJLINK_DECK_APPLIED ? applied_us : 0}};
    send_frame(link, &frame);
}

static void report_state(link_t link, const char *event, const djlink_deck_snapshot_t *state, uint64_t actual)
{
    ESP_LOGI(tag, "%s session=%08" PRIx32 " generation=%" PRIu32 " revision=%" PRIu32
             " epoch=%" PRIu32 " leader=%" PRIu32 " origin=%" PRIu32 " request_seq=%" PRIu32
             " target_master_us=%" PRIu64 " target_local_us=%" PRIu64 " actual_local_us=%" PRIu64
             " playing_a=%u playing_b=%u position_anchor_a=%" PRIu64 " position_anchor_b=%" PRIu64
             " bpm_milli=%" PRIu32 " quantize_a=%u quantize_b=%u cue_a=%" PRIu64 " cue_b=%" PRIu64,
             event, link.session, link.generation, state->revision, state->epoch, state->leader,
             state->origin, state->request_seq, state->effective_master_us,
             master ? state->effective_master_us : state->effective_slave_us, actual,
             (unsigned)(state->decks[0].bits & 1), (unsigned)(state->decks[1].bits & 1),
             state->decks[0].position_q32, state->decks[1].position_q32, state->bpm_milli,
             (unsigned)((state->decks[0].bits >> 1) & 1), (unsigned)((state->decks[1].bits >> 1) & 1),
             state->decks[0].cue_q32, state->decks[1].cue_q32);
}

static bool operation_available(uint32_t opcode)
{
    return opcode >= DJLINK_DECK_PLAY && opcode <= DJLINK_DECK_MASTER;
}

static void report_result(link_t link, uint32_t sender, const djlink_deck_result_t *result, bool duplicate)
{
    ESP_LOGI(tag, "result session=%08" PRIx32 " origin=%" PRIu32 " request_seq=%" PRIu32
             " revision=%" PRIu32 " code=%" PRIu32 " duplicate=%d target_master_us=%" PRIu64,
             link.session, sender, result->request_seq, result->revision, result->code, duplicate, result->effective_master_us);
    if (master && sender == 2) {
        djlink_deck_frame_t frame = {.type = DJLINK_DECK_RESULT, .body.result = *result};
        send_frame(link, &frame);
    }
}

static bool follower_context(link_t link, const djlink_deck_snapshot_t *snapshot, uint64_t now,
                              djlink_deck_context_t *context)
{
    djlink_beat_frame_t projection;
    bool valid = djlink_probe_clock(link.session, link.generation, &projection);
    djlink_deck_beat_t beat = {0};
    if (valid) {
        beat = (djlink_deck_beat_t){.epoch = projection.epoch, .bpm_milli = projection.bpm_milli,
            .model_sequence = projection.model_sequence, .master_us = projection.master_beat_us,
            .slave_us = projection.slave_beat_us, .period_q16 = projection.period_q16,
            .valid_until_us = projection.valid_until_us, .projected_at_us = projection.projected_at_us};
    }
    return djlink_deck_slave_context(valid ? &beat : NULL, snapshot, link.session, link.generation, now, context);
}

static bool start_work(work_t *work, unsigned kind, link_t link, uint32_t id, uint64_t now,
                        uint32_t sender, uint32_t app_token, const djlink_deck_request_t *request)
{
    uint64_t target = 0, index;
    if (now > INT64_MAX - DJLINK_DECK_LEAD_US) { return false; }
    if (kind == 1) {
        if (!djlink_deck_grid_next(&coordinator.active, now + DJLINK_DECK_LEAD_US, &index, &target)) { return false; }
    } else if (kind == 2) {
        if (!djlink_deck_effective(&coordinator.active, request, now, &target)) { return false; }
    } else { target = now + DJLINK_DECK_LEAD_US; }
    *work = (work_t){.kind = kind, .sender = sender, .app_token = app_token,
        .query = {.id = id, .session = link.session, .generation = link.generation, .planned_us = now, .target_us = target}};
    if (request != NULL) { work->request = *request; }
    xQueueOverwrite(queries, &work->query);
    djlink_time_link_wake();
    if (kind == 2) {
        ESP_LOGI(tag, "request_plan origin=%" PRIu32 " request_seq=%" PRIu32
                 " opcode=%" PRIu32 " planned_master_us=%" PRIu64 " target_master_us=%" PRIu64,
                 sender, request->request_seq, request->opcode, now, target);
    }
    return true;
}

static void deck_task(void *argument)
{
    (void)argument;
    link_t current = {0};
    bool initialized = false, waiting_result = false, follower_has_applied = false;
    uint32_t query_id = 0, local_request = 0, transmitted = 0;
    uint64_t last_snapshot = 0, last_query = 0, last_report = 0, first_request = 0, follower_applied_us = 0;
    uint64_t last_clock_report = 0;
    uint64_t last_resync = 0;
    djlink_deck_frame_t request_frame = {0};
    djlink_deck_snapshot_t advertised = {0};
    work_t work = {0};
    while (true) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
        uint64_t now = (uint64_t)esp_timer_get_time();
        link_t link = read_link();
        if (link.session != current.session || link.generation != current.generation) {
            esp_timer_stop(deadline_timer); work.kind = 0; waiting_result = false; advertised.revision = 0;
            current = link; local_request = 0; last_query = 0; follower_applied_us = 0;
            follower_has_applied = false; last_resync = 0;
            if (master) {
                if (!initialized) { djlink_deck_coordinator_init(&coordinator, link.session, link.generation, djlink_probe_grid_origin(), 0); }
                else if (link.session) { djlink_deck_coordinator_bind(&coordinator, link.session, link.generation); }
                else { djlink_deck_coordinator_disconnect(&coordinator); }
            } else {
                if (!initialized) { djlink_deck_follower_init(&follower, link.session, link.generation); }
                else if (link.session) { djlink_deck_follower_bind(&follower, link.session, link.generation); }
                else { djlink_deck_follower_disconnect(&follower); }
            }
            initialized = true;
            ESP_LOGI(tag, "link session=%08" PRIx32 " generation=%" PRIu32, link.session, link.generation);
        }
        if (link.session && master && coordinator.pending && now >= coordinator.staged.effective_master_us) {
            if (!djlink_probe_grid_ready(&coordinator.staged, link.session, link.generation, now)) {
                if (now - coordinator.staged.effective_master_us < 4000) { arm_deadline(now + 500); continue; }
                ESP_LOGE(tag, "physical grid apply failed revision=%" PRIu32 "; reconnect without replay", coordinator.staged.revision);
                coordinator.pending = false;
                atomic_store(&grid_failure, true);
                ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &send_event);
                continue;
            }
            portENTER_CRITICAL(&link_lock);
            bool current_link = published_link.session == link.session && published_link.generation == link.generation;
            uint64_t actual = (uint64_t)esp_timer_get_time();
            bool applied = current_link && djlink_deck_coordinator_apply(&coordinator, actual);
            portEXIT_CRITICAL(&link_lock);
            if (applied) {
                if (actual > coordinator.active.effective_master_us + DJLINK_DECK_APPLY_LATE_US) {
                    atomic_fetch_add(&app_late, 1);
                }
                report_state(link, "applied", &coordinator.active, actual);
            }
        }
        if (link.session && !master && follower.pending && now >= follower.staged.effective_slave_us) {
            bool physical_ready = djlink_probe_grid_ready(&follower.staged, link.session, link.generation, now);
            if (!physical_ready && now - follower.staged.effective_slave_us < 4000) { arm_deadline(now + 500); continue; }
            djlink_deck_context_t context;
            follower_context(link, &follower.staged, now, &context);
            if (!physical_ready) { context.clock_valid = false; }
            portENTER_CRITICAL(&link_lock);
            bool current_link = published_link.session == link.session && published_link.generation == link.generation;
            uint64_t actual = (uint64_t)esp_timer_get_time();
            djlink_beat_frame_t current_projection;
            if (!djlink_probe_clock(link.session, link.generation, &current_projection)) { context.clock_valid = false; }
            else if (current_projection.valid_until_us < context.slave_valid_until_us) {
                context.slave_valid_until_us = current_projection.valid_until_us;
            }
            context.slave_now_us = actual;
            uint32_t status = current_link ? djlink_deck_follower_apply(&follower, &context) : DJLINK_DECK_RESYNC_REQUIRED;
            portEXIT_CRITICAL(&link_lock);
            if (!current_link) { continue; }
            if (status == DJLINK_DECK_APPLIED) { follower_applied_us = actual; follower_has_applied = true; }
            else {
                atomic_fetch_add(&app_resync, 1);
                djlink_probe_cancel_grid(link.session, link.generation, follower.staged.revision);
            }
            send_ack(link, follower.staged.revision, status, actual);
            report_state(link, status == DJLINK_DECK_APPLIED ? "applied" : "resync_required", &follower.staged, actual);
        }
        if (link.session && !master && follower_has_applied && !follower.pending) {
            if (follower.synchronized && !djlink_probe_grid_ready(&follower.active, link.session, link.generation, now)) {
                follower.synchronized = false;
                report_state(link, "physical_resync_required", &follower.active, now);
            }
            if (!follower.synchronized && now - last_resync >= 250000) {
                atomic_fetch_add(&app_resync, 1);
                send_ack(link, follower.active.revision, DJLINK_DECK_RESYNC_REQUIRED, 0); last_resync = now;
            }
        }
        reply_t reply;
        if (master && work.kind && xQueueReceive(replies, &reply, 0) == pdTRUE && reply.id == work.query.id) {
            bool timely = now >= work.query.planned_us && now - work.query.planned_us < 500000 &&
                reply.context.session == link.session && reply.context.generation == link.generation;
            if (!timely) { reply.context.clock_valid = false; }
            if (!reply.context.clock_valid && (work.kind == 2 || now - last_clock_report >= 5000000)) {
                last_clock_report = now;
                ESP_LOGW(tag, "clock_query_not_ready kind=%u timely=%d session=%08" PRIx32
                         " generation=%" PRIu32 " planned_us=%" PRIu64 " received_us=%" PRIu64
                         " target_us=%" PRIu64 " master_until_us=%" PRIu64 " slave_until_us=%" PRIu64,
                         work.kind, timely, link.session, link.generation, work.query.planned_us, now,
                         work.query.target_us, reply.context.master_valid_until_us, reply.context.slave_valid_until_us);
            }
            bool changed = false;
            proposed_coordinator = coordinator;
            if (work.kind == 1) {
                changed = djlink_deck_reset_plan(&proposed_coordinator, &reply.context) &&
                    djlink_probe_stage_grid(&proposed_coordinator.staged, &reply.context);
                if (changed) { coordinator = proposed_coordinator; }
            }
            else if (work.kind == 2) {
                bool duplicate = false;
                djlink_deck_result_t result = djlink_deck_request(&proposed_coordinator, work.sender, &work.request, &reply.context, &duplicate);
                changed = result.code == DJLINK_DECK_ACCEPTED && !duplicate;
                if (changed && !djlink_probe_stage_grid(&proposed_coordinator.staged, &reply.context)) {
                    if (!djlink_deck_reject_staged(&proposed_coordinator, &result)) {
                        ESP_LOGE(tag, "proposal rollback failed");
                        work.kind = 0; continue;
                    }
                    changed = false;
                }
                coordinator = proposed_coordinator;
                report_result(link, work.sender, &result, duplicate);
                publish_app_result(work.app_token, DJLINK_DECK_APP_RESULT_KNOWN, &result);
            } else {
                changed = djlink_deck_current(&proposed_coordinator, &reply.context, &proposed_coordinator.staged) &&
                    djlink_probe_stage_grid(&proposed_coordinator.staged, &reply.context);
                if (changed) { coordinator = proposed_coordinator; advertised = coordinator.staged; }
            }
            if (changed) {
                if (work.kind != 3) { advertised = coordinator.staged; arm_deadline(advertised.effective_master_us); }
                send_snapshot(link, &advertised); last_snapshot = now;
                report_state(link, "scheduled", &advertised, 0);
            }
            work.kind = 0;
        }
        if (work.kind && now - work.query.planned_us >= 1000000) {
            if (work.kind == 2) {
                djlink_deck_result_t result = {.request_seq = work.request.request_seq,
                    .revision = coordinator.active.revision, .code = DJLINK_DECK_NOT_READY};
                report_result(link, work.sender, &result, false);
                publish_app_result(work.app_token, DJLINK_DECK_APP_RESULT_KNOWN, &result);
            }
            work.kind = 0;
        }
        app_request_t app_request;
        if (!work.kind && xQueueReceive(app_requests, &app_request, 0) == pdTRUE) {
            const djlink_deck_snapshot_t *state = master ? &coordinator.active : &follower.active;
            djlink_deck_request_t request;
            if (!link.session || !master || local_request == UINT32_MAX ||
                !djlink_deck_app_prepare(&app_request.request, local_request + 1, state, &request)) {
                djlink_deck_result_t result = {.request_seq = local_request == UINT32_MAX ? UINT32_MAX : local_request + 1,
                    .revision = state->revision, .code = DJLINK_DECK_NOT_READY};
                publish_app_result(app_request.token, DJLINK_DECK_APP_RESULT_KNOWN, &result);
            } else {
                ++local_request;
                if (!start_work(&work, 2, link, ++query_id, now, 1, app_request.token, &request)) {
                    djlink_deck_result_t result = {.request_seq = request.request_seq,
                        .revision = state->revision, .code = DJLINK_DECK_NOT_READY};
                    publish_app_result(app_request.token, DJLINK_DECK_APP_RESULT_KNOWN, &result);
                }
            }
        }
        message_t event;
        if (!work.kind && xQueueReceive(incoming, &event, 0) == pdTRUE) {
            const djlink_deck_snapshot_t *state = master ? &coordinator.active : &follower.active;
            if (event.console && event.status) {
                report_state(link, "status", state, now);
                ESP_LOGI(tag, "status synchronized=%d pending=%d awaiting_peer=%d",
                         master ? coordinator.synchronized : follower.synchronized,
                         master ? coordinator.pending : follower.pending, master && coordinator.awaiting_peer);
            } else if (event.generation != link.generation || !link.session || event.frame.session != link.session) {
                atomic_fetch_add(&rejected, 1);
            } else if (event.console) {
                if (!operation_available(event.frame.body.request.opcode)) {
                    ESP_LOGW(tag, "operation unavailable opcode=%" PRIu32,
                             event.frame.body.request.opcode);
                } else if (local_request == UINT32_MAX || waiting_result) { ESP_LOGW(tag, "local request busy/exhausted"); }
                else {
                    djlink_deck_request_t request = event.frame.body.request;
                    request.request_seq = ++local_request; request.expected_revision = state->revision;
                    if (master) {
                        if (!start_work(&work, 2, link, ++query_id, now, 1, 0, &request)) { ESP_LOGW(tag, "local request not_ready"); }
                    } else if (!follower.synchronized) { ESP_LOGW(tag, "local request not_ready"); }
                    else {
                        request_frame = (djlink_deck_frame_t){.type = DJLINK_DECK_REQUEST, .body.request = request};
                        send_frame(link, &request_frame); transmitted = 1; first_request = now; waiting_result = true;
                    }
                }
            } else if (master && event.frame.type == DJLINK_DECK_ACK) {
                bool completed = !coordinator.awaiting_peer && event.frame.body.ack.revision == coordinator.active.revision &&
                    event.frame.body.ack.status == DJLINK_DECK_APPLIED;
                if (!completed && !djlink_deck_coordinator_ack(&coordinator, &event.frame, link.generation)) { atomic_fetch_add(&rejected, 1); }
            } else if (master && event.frame.type == DJLINK_DECK_REQUEST) {
                if (!operation_available(event.frame.body.request.opcode)) {
                    djlink_deck_result_t result = {.request_seq = event.frame.body.request.request_seq,
                        .revision = coordinator.active.revision, .code = DJLINK_DECK_BAD_VALUE};
                    report_result(link, 2, &result, false);
                } else if (!start_work(&work, 2, link, ++query_id, now, 2, 0, &event.frame.body.request)) {
                    djlink_deck_result_t result = {.request_seq = event.frame.body.request.request_seq,
                        .revision = coordinator.active.revision, .code = DJLINK_DECK_BAD_VALUE};
                    report_result(link, 2, &result, false);
                }
            } else if (!master && event.frame.type == DJLINK_DECK_RESULT) {
                if (waiting_result && event.frame.body.result.request_seq == request_frame.body.request.request_seq) {
                    report_result(link, 2, &event.frame.body.result, false); waiting_result = false;
                }
            } else if (!master && event.frame.type == DJLINK_DECK_SNAPSHOT) {
                djlink_deck_context_t context;
                follower_context(link, &event.frame.body.snapshot, now, &context);
                proposed_follower = follower;
                uint32_t status = djlink_deck_follower_stage(&proposed_follower, &event.frame, &context);
                if (status == DJLINK_DECK_STAGED && !djlink_probe_stage_grid(&proposed_follower.staged, &context)) {
                    status = DJLINK_DECK_RESYNC_REQUIRED;
                } else { follower = proposed_follower; }
                uint64_t applied = status == DJLINK_DECK_APPLIED ? follower_applied_us : 0;
                send_ack(link, event.frame.body.snapshot.revision, status, applied);
                if (status == DJLINK_DECK_STAGED) {
                    arm_deadline(follower.staged.effective_slave_us);
                    report_state(link, "staged", &follower.staged, 0);
                }
                else if (status == DJLINK_DECK_RESYNC_REQUIRED) {
                    atomic_fetch_add(&app_resync, 1);
                    atomic_fetch_add(&rejected, 1);
                    ESP_LOGW(tag, "stage_rejected session=%08" PRIx32 " revision=%" PRIu32
                             " active_revision=%" PRIu32 " pending=%d synchronized=%d clock_valid=%d"
                             " now_us=%" PRIu64 " target_us=%" PRIu64 " until_us=%" PRIu64,
                             link.session, event.frame.body.snapshot.revision, follower.active.revision,
                             follower.pending, follower.synchronized, context.clock_valid, now,
                             event.frame.body.snapshot.effective_slave_us, context.slave_valid_until_us);
                }
            }
        }
        if (!master && waiting_result && now - first_request >= transmitted * 250000ULL && transmitted < 4) {
            send_frame(link, &request_frame); ++transmitted;
        }
        if (waiting_result && now - first_request >= 1000000) {
            ESP_LOGW(tag, "request outcome unknown request_seq=%" PRIu32, request_frame.body.request.request_seq);
            waiting_result = false;
        }
        if (link.session && master) {
            if (advertised.revision && coordinator.awaiting_peer && now - last_snapshot >= 250000) {
                send_snapshot(link, &advertised); last_snapshot = now;
            }
            if (!work.kind && now - last_query >= 250000) {
                if (!coordinator.synchronized && !coordinator.pending) {
                    start_work(&work, 1, link, ++query_id, now, 0, 0, NULL); last_query = now;
                } else if (coordinator.synchronized && !coordinator.pending && coordinator.awaiting_peer &&
                           advertised.revision && now > advertised.effective_master_us && now - advertised.effective_master_us >= 1000000) {
                    start_work(&work, 3, link, ++query_id, now, 0, 0, NULL); last_query = now;
                }
            }
        }
        if (now - last_report >= 5000000) {
            last_report = now;
            ESP_LOGI(tag, "stats session=%08" PRIx32 " revision=%" PRIu32
                     " synchronized=%d pending=%d awaiting_peer=%d queue_drop=%u tx_errors=%u rejected=%u stack_free=%u tempo_enabled=1",
                     link.session, master ? coordinator.active.revision : follower.active.revision,
                     master ? coordinator.synchronized : follower.synchronized,
                     master ? coordinator.pending : follower.pending, master && coordinator.awaiting_peer,
                     atomic_load(&queue_drop), atomic_load(&tx_errors), atomic_load(&rejected),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
        publish_app_view(link, now);
    }
}

static bool (*app_console_handler)(const char *line, size_t length);

void djlink_transport_set_console_handler(bool (*handler)(const char *line, size_t length))
{
    app_console_handler = handler;
}

static void console_task(void *argument)
{
    (void)argument;
    char line[80]; size_t length = 0; bool overflow = false;
    while (true) {
        int character = getchar();
        if (character == EOF) { clearerr(stdin); vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        if (character == '\n') {
            if (!overflow && app_console_handler != NULL && app_console_handler(line, length)) {
                length = 0; overflow = false;
                continue;
            }
            message_t event = {.console = true};
            link_t link = read_link(); event.generation = link.generation; event.frame.session = link.session;
            if (!overflow && djlink_deck_parse_line(line, length, master ? 1 : 2, &event.frame.body.request, &event.status)) {
                if (xQueueSend(incoming, &event, 0) != pdTRUE) { atomic_fetch_add(&queue_drop, 1); }
                wake_deck();
            } else { ESP_LOGW(tag, "console invalid/oversize line (max 80 bytes)"); }
            length = 0; overflow = false;
        } else if (length < sizeof(line) && !overflow) { line[length++] = (char)character; }
        else { overflow = true; }
    }
}

void djlink_deck_link_clock_service(const djlink_clock_t *clock, uint32_t generation)
{
    query_t query;
    if (queries == NULL || xQueueReceive(queries, &query, 0) != pdTRUE) { return; }
    reply_t reply = {.id = query.id};
    uint64_t now = (uint64_t)esp_timer_get_time();
    link_t link = read_link();
    djlink_deck_master_context(clock, query.session, query.generation, query.planned_us, now, query.target_us, &reply.context);
    if (generation != query.generation || link.generation != generation || link.session != query.session) { reply.context.clock_valid = false; }
    xQueueOverwrite(replies, &reply); wake_deck();
}

void djlink_deck_link_reset(void)
{
    host_active = false;
    atomic_store(&grid_failure, false);
    ble_npl_callout_stop(&host_callout);
    portENTER_CRITICAL(&link_lock); published_link = (link_t){0}; portEXIT_CRITICAL(&link_lock);
    wake_deck();
}

bool djlink_deck_link_app_view(djlink_deck_app_view_t *view)
{
    if (view == NULL) { return false; }
    portENTER_CRITICAL(&link_lock);
    *view = published_app_view;
    portEXIT_CRITICAL(&link_lock);
    return view->publish_sequence != 0;
}

bool djlink_deck_link_app_request(const djlink_deck_app_request_t *request, uint32_t *token)
{
    if (app_requests == NULL || token == NULL || !djlink_deck_app_request_valid(request)) { return false; }
    uint32_t next = atomic_fetch_add(&app_token_sequence, 1) + 1;
    if (next == 0) { return false; }
    app_request_t item = {.token = next, .request = *request};
    if (xQueueSend(app_requests, &item, 0) != pdTRUE) {
        atomic_fetch_add(&app_request_drop, 1);
        return false;
    }
    *token = next;
    wake_deck();
    return true;
}

bool djlink_deck_link_app_result(djlink_deck_app_result_t *result)
{
    return result != NULL && app_results != NULL && xQueueReceive(app_results, result, 0) == pdTRUE;
}

void djlink_deck_link_ready(uint16_t conn_handle, uint16_t handle, uint32_t session, uint32_t generation)
{
    connection = conn_handle; value_handle = handle; host_session = session; host_generation = generation;
    tx_sequence = rx_sequence = 0; host_active = true;
    portENTER_CRITICAL(&link_lock); published_link = (link_t){session, generation}; portEXIT_CRITICAL(&link_lock);
    ble_npl_callout_reset(&host_callout, ble_npl_time_ms_to_ticks32(20)); wake_deck();
}

int djlink_deck_link_receive(uint16_t conn_handle, struct os_mbuf *buffer)
{
    uint16_t length = OS_MBUF_PKTLEN(buffer);
    uint8_t bytes[120]; message_t event = {.generation = host_generation};
    if (!host_active || conn_handle != connection || length > sizeof(bytes) ||
        os_mbuf_copydata(buffer, 0, length, bytes) != 0 || !djlink_deck_decode(bytes, length, &event.frame) ||
        event.frame.session != host_session || event.frame.sender != (master ? 2U : 1U) || event.frame.sequence <= rx_sequence ||
        (master ? event.frame.type != DJLINK_DECK_REQUEST && event.frame.type != DJLINK_DECK_ACK :
         event.frame.type != DJLINK_DECK_SNAPSHOT && event.frame.type != DJLINK_DECK_RESULT)) {
        atomic_fetch_add(&rejected, 1); return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    if (xQueueSend(incoming, &event, 0) != pdTRUE) { atomic_fetch_add(&queue_drop, 1); return BLE_ATT_ERR_INSUFFICIENT_RES; }
    rx_sequence = event.frame.sequence; wake_deck();
    return 0;
}

esp_err_t djlink_deck_link_init(bool central, void (*failure)(const char *, int))
{
    master = central; failure_handler = failure;
    incoming = xQueueCreate(16, sizeof(message_t)); outgoing = xQueueCreate(16, sizeof(message_t));
    queries = xQueueCreate(1, sizeof(query_t)); replies = xQueueCreate(1, sizeof(reply_t));
    app_requests = xQueueCreate(DJLINK_DECK_APP_QUEUE_LENGTH, sizeof(app_request_t));
    app_results = xQueueCreate(DJLINK_DECK_APP_QUEUE_LENGTH, sizeof(djlink_deck_app_result_t));
    if (!incoming || !outgoing || !queries || !replies || !app_requests || !app_results) { return ESP_ERR_NO_MEM; }
    const esp_timer_create_args_t timer_args = {.callback = deadline, .name = "deck_apply"};
    esp_err_t result = esp_timer_create(&timer_args, &deadline_timer);
    if (result != ESP_OK) { return result; }
    ble_npl_event_init(&send_event, host_send, NULL);
    ble_npl_callout_init(&host_callout, nimble_port_get_dflt_eventq(), host_send, NULL);
    if (xTaskCreate(deck_task, "deck_state", 4096, NULL, 6, &deck_task_handle) != pdPASS ||
        xTaskCreate(console_task, "deck_console", 3072, NULL, 3, NULL) != pdPASS) { return ESP_ERR_NO_MEM; }
    ESP_LOGI(tag, "console ready: deck status | play | pause | cue set/goto | quantize on/off | tempo 40..230 | master 1/2 (prefix each with deck)");
    return ESP_OK;
}
