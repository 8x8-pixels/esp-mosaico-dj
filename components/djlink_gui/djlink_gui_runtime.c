#include "djlink_audio_phase_control.h"
#ifndef DJLINK_SYNC_FIXED_RATE
#define DJLINK_SYNC_FIXED_RATE 0
#endif
#include <inttypes.h>
#include "djlink_rate.h"
#include "djlink_gui_runtime.h"
#include "djlink_settings.h"
#include "djlink_gui_link.h"
#include "djlink_gui.h"
#include "djlink_ui_sync_trace.h"

#include <string.h>
#include "djlink_gui_loader.h"
#include "djlink_gui_model.h"
#include "djlink_audio_output.h"
#ifdef ESP_PLATFORM
#include "djlink_load_diag.h"
#endif
#include "djlink_storage_probe.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

typedef struct { djlink_ui_model_t model; uint32_t epoch, mock_scene, repeat_epoch_floor, repeat_slot_plus_one; } input_frame_t;
typedef struct {
    djlink_ui_model_t model;
    djlink_audio_output_status_t audio;
    djlink_ui_load_t pending;
    djlink_ui_jog_owner_t jog;
    uint32_t epoch, sequence, mock_scene;
    bool busy;
    bool library_start,library_usb,library_media;
    unsigned library_phase;
    djlink_gui_link_view_t link;
    uint32_t decided_attempt;
    bool sync_requested;
    bool sync_operating;
    uint32_t operating_session,operating_source,operating_epoch;
#if DJLINK_SYNC_FIXED_RATE
    bool fixed_active, fixed_post_seen;
    uint32_t fixed_base, fixed_source, fixed_post_epoch, fixed_session, fixed_capture;
#endif
    djlink_ui_sync_trace_t sync_trace;
    uint32_t sync_token, sync_generation;
    unsigned sync_base_rate_ppm;
    djlink_sync_v3_t phase_result;
    djlink_phase_detail_t phase_detail;
    uint32_t last_applied_capture;
    bool phase_result_valid,phase_blocked;
    uint64_t phase_on_us,phase_applied_us,phase_published_us;
    uint32_t phase_control_token,phase_control_generation,phase_control_session;
    uint32_t hotcue_baseline, hotcue_metadata_misses, hotcue_rejected, hotcue_repeat_requests;
    bool hotcue_seen;
    uint32_t repeat_epoch_floor, repeat_slot_plus_one;
    unsigned cue_position;
    uint32_t cue_contact, cue_retry_ms;
    bool cue_retry;
    unsigned native_bpm_x100;
    bool quantize_available;
    djlink_audio_grid_t beatgrid;
    uint32_t grid_start, grid_end, grid_duration;
    bool preview_valid;
    unsigned preview_count;
    unsigned char preview[DJLINK_UI_WAVE_CUE_WIDTH];
    int error;
} control_state_t;

static QueueHandle_t inputs, views, frames, link_views, link_decisions, deck_views;
typedef struct {
    uint64_t at_us;
    uint32_t token;
    unsigned link, sync, valid;
    djlink_ui_sync_change_t change;
    djlink_ui_sync_command_diag_t diagnostic;
    unsigned generation, epoch, conditions;
    uint32_t locked_token,locked_session;
    uint64_t locked_expires_us;
} sync_trace_record_t;
_Static_assert(sizeof(sync_trace_record_t)<=144,"Bounded GUI trace record");
static QueueHandle_t sync_trace_events;
static atomic_uint sync_trace_drops;
static unsigned sync_trace_reported_drops;
static QueueHandle_t sync_context_events;
static atomic_uint sync_context_drops;
static unsigned sync_context_reported_drops;
_Static_assert(sizeof(djlink_gui_sync_context_t)<=112,"Bounded sync context record");


static atomic_bool link_api_ready;
bool djlink_gui_deck_view(djlink_gui_deck_view_t *view)
{
    return view && atomic_load(&link_api_ready) && xQueuePeek(deck_views,view,0)==pdTRUE;
}

bool djlink_gui_sync_context_publish(const djlink_gui_sync_context_t *context)
{
    if(!context || !atomic_load(&link_api_ready) || !sync_context_events) return false;
    if(xQueueSend(sync_context_events,context,0)==pdTRUE) return true;
    atomic_fetch_add_explicit(&sync_context_drops,1,memory_order_relaxed);
    return false;
}

bool djlink_gui_link_publish(const djlink_gui_link_view_t *view)
{
    return view && atomic_load(&link_api_ready) && xQueueOverwrite(link_views, view) == pdTRUE;
}

bool djlink_gui_link_decision(djlink_gui_link_decision_t *decision)
{
    return decision && atomic_load(&link_api_ready) && xQueueReceive(link_decisions, decision, 0) == pdTRUE;
}
static djlink_gui_loader_t *loader;
static atomic_uint drops, desired_jog, jog_updated_ms, requested_mock;
static atomic_bool requested_usb_exit;
static atomic_bool library_visible;
static atomic_int jog_speed;
static atomic_uint desired_cue, cue_updated_ms, cue_play_contact;
static atomic_uint seek_point, seek_generation, seek_epoch;
static atomic_uint seek_freeze; // 0 follow, 1 finger held, 2 commit pending/running
static uint32_t seek_start_epoch;
typedef enum { TOUCH_IDLE, TOUCH_PENDING, TOUCH_SINGLE, TOUCH_MULTI, TOUCH_DRAIN } touch_phase_t;
#define TOUCH_ARBITRATION_MS 40u
static touch_phase_t touch_phase;
static bool pinch_valid, single_replaying;
static bool replay_released;
static uint32_t replay_now;
static bool pinch_committed;
static input_frame_t single_frame;
static uint32_t single_started;
static unsigned single_origin_x, single_origin_y;
static unsigned pinch_distance, pinch_id_a, pinch_id_b, pinch_screen, pinch_generation;
static unsigned single_id, point_last_x, point_last_y;
static input_frame_t touch_frame;
static djlink_ui_contact_t contact;
static djlink_gui_jog_t jog;
static bool touch_has_frame, touch_blocked;
static uint32_t contact_serial, touch_contact;
typedef struct { uint32_t position, generation, revision, epoch, touch_ms; unsigned divisor, snap_divisor; bool valid; } pad_capture_t;
static pad_capture_t pad_capture, single_pad_capture;

static pad_capture_t capture_pad(uint32_t time_ms)
{
    pad_capture_t capture = {.generation = touch_frame.model.generation, .revision = touch_frame.model.revision, .epoch = touch_frame.epoch};
    capture.touch_ms = time_ms;
    capture.valid = djlink_audio_output_capture_position(&capture.position);
    djlink_settings_t settings = djlink_settings_get();
    capture.divisor = settings.quantize ? settings.quantize_divisor : 0;
    capture.snap_divisor = settings.snap ? settings.snap_divisor : 0;
    return capture;
}

static bool pending_frame_current(void)
{
    if (single_frame.model.screen != touch_frame.model.screen || single_frame.model.revision != touch_frame.model.revision ||
        single_frame.model.generation != touch_frame.model.generation) return false;
    if (single_frame.epoch == touch_frame.epoch) return true;
    if (touch_frame.model.screen != DJLINK_UI_CUES || touch_frame.model.cue_edit ||
        !single_pad_capture.valid || single_pad_capture.divisor || djlink_settings_get().quantize ||
        (uint32_t)((uint32_t)(esp_timer_get_time() / 1000) - single_started) > 80 ||
        (uint32_t)(single_frame.epoch - touch_frame.repeat_epoch_floor) >
        (uint32_t)(touch_frame.epoch - touch_frame.repeat_epoch_floor)) return false;
    djlink_ui_contact_t probe = {0};
    djlink_ui_event_t ignored;
    djlink_ui_touch(&probe, &single_frame.model, true, single_origin_x, single_origin_y, single_started, &ignored);
    return probe.owner.action == DJLINK_UI_PAD &&
        (unsigned)probe.owner.value + 1 == touch_frame.repeat_slot_plus_one;
}

esp_err_t djlink_gui_runtime_init(unsigned mock_scene)
{
    if (inputs) return ESP_ERR_INVALID_STATE;
    inputs = xQueueCreate(16, sizeof(djlink_ui_input_t));
    views = xQueueCreate(1, sizeof(djlink_ui_snapshot_t));
    frames = xQueueCreate(1, sizeof(input_frame_t));
    link_views = xQueueCreate(1, sizeof(djlink_gui_link_view_t));
    link_decisions = xQueueCreate(1, sizeof(djlink_gui_link_decision_t));
    deck_views = xQueueCreate(1, sizeof(djlink_gui_deck_view_t));
    sync_trace_events = xQueueCreate(32, sizeof(sync_trace_record_t));
    sync_context_events = xQueueCreate(16, sizeof(djlink_gui_sync_context_t));
    if (!inputs || !views || !frames || !link_views || !link_decisions || !deck_views || !sync_trace_events || !sync_context_events) { djlink_gui_runtime_destroy(); return ESP_ERR_NO_MEM; }
    esp_err_t error = djlink_gui_loader_create(&loader);
    if (error != ESP_OK) { djlink_gui_runtime_destroy(); return error; }
    atomic_store(&drops, 0);
    atomic_store(&sync_trace_drops,0);
    sync_trace_reported_drops=UINT32_MAX;
    atomic_store(&sync_context_drops,0);
    sync_context_reported_drops=UINT32_MAX;
    atomic_store(&desired_cue, 0);
    atomic_store(&cue_updated_ms, 0);
    atomic_store(&cue_play_contact, 0);
    atomic_store(&desired_jog, 0);
    atomic_store(&jog_updated_ms, 0);
    atomic_store(&jog_speed, 0);
    atomic_store(&seek_point, 0);
    pad_capture.valid = single_pad_capture.valid = false;
    atomic_store(&seek_freeze, 0);
    touch_phase = TOUCH_IDLE;
    pinch_valid = single_replaying = false;
    pinch_committed = false;
    atomic_store(&requested_mock, mock_scene);
    atomic_store(&requested_usb_exit, false);
    atomic_store(&library_visible,false);
    contact = (djlink_ui_contact_t){0};
    jog = (djlink_gui_jog_t){0};
    touch_frame = (input_frame_t){0};
    touch_has_frame = touch_blocked = false;
    contact_serial = touch_contact = 0;
    atomic_store(&link_api_ready, true);
    return ESP_OK;
}

void djlink_gui_runtime_destroy(void)
{
    atomic_store(&link_api_ready, false);
    djlink_gui_loader_destroy(loader);
    loader = NULL;
    if (inputs) vQueueDelete(inputs);
    if (views) vQueueDelete(views);
    if (frames) vQueueDelete(frames);
    if (link_views) vQueueDelete(link_views);
    if (link_decisions) vQueueDelete(link_decisions);
    if (deck_views) vQueueDelete(deck_views);
    if (sync_trace_events) vQueueDelete(sync_trace_events);
    sync_trace_events=NULL;
    if(sync_context_events) vQueueDelete(sync_context_events);
    sync_context_events=NULL;
    inputs = views = frames = NULL;
    link_views = link_decisions = NULL;
    deck_views = NULL;
}

static void sync_context_poll(void);
/* Main task only, after runtime init; GUI/audio never format this record. */
void djlink_gui_diagnostics_poll(void)
{
    if(!atomic_load(&link_api_ready) || !sync_trace_events) return;
    sync_trace_record_t record;
    for(unsigned n=0;n<32 && xQueueReceive(sync_trace_events,&record,0)==pdTRUE;n++) {
        ESP_LOGI("djlink_pair_sync","sync_transition at_us=%" PRIu64 " token=%" PRIu32
            " from_token=%" PRIu32 " from_link=%u link=%u from=%u to=%u held_us=%" PRIu64 " cmd_valid=%u"
            " ctx=%u session=%" PRIu32 " active_session=%" PRIu32 " kind=%" PRIu32
            " cmd_token=%" PRIu32 " cmd_gen=%" PRIu32 " gen=%u master_epoch=%" PRIu32
            " cmd_epoch=%" PRIu32 " epoch=%u expires_us=%" PRIu64
            " prev_locked_token=%" PRIu32 " prev_locked_session=%" PRIu32 " prev_locked_expires_us=%" PRIu64
            " packet_gen=%" PRIu32 " packet_epoch=%" PRIu32 " packet_flags=%" PRIu32,
            record.at_us,record.token,record.change.from_token,record.change.from_link,record.link,
            record.change.from,record.sync,record.change.held_us,record.valid,record.conditions,
            record.diagnostic.session,record.diagnostic.active_session,record.diagnostic.kind,
            record.diagnostic.token,record.diagnostic.generation,record.generation,record.diagnostic.master_epoch,
            record.diagnostic.follower_epoch,record.epoch,record.diagnostic.expires_us,
            record.locked_token,record.locked_session,record.locked_expires_us,
            record.diagnostic.packet_generation,record.diagnostic.packet_epoch,record.diagnostic.packet_flags);
    }
    unsigned dropped=atomic_load_explicit(&sync_trace_drops,memory_order_relaxed);
    if(dropped!=sync_trace_reported_drops) {
        ESP_LOGI("djlink_pair_sync","sync_transition_drops total=%u",dropped);
        sync_trace_reported_drops=dropped;
    }
    sync_context_poll();
}

static void sync_context_poll(void)
{
    djlink_gui_sync_context_t c;
    for(unsigned n=0;n<16 && xQueueReceive(sync_context_events,&c,0)==pdTRUE;n++) {
        ESP_LOGI("djlink_pair_sync","sync_context at_us=%" PRIu64 " session=%" PRIu32 " token=%" PRIu32
            " ctx=%u kind=%u state=%u controller_operating=%u error_valid=%u error_us=%" PRId32
            " clock_ready=%u peer_fresh=%u master_flags=%u follower_flags=%u master_age_us=%" PRId32
            " follower_age_us=%" PRId32 " master_gen=%" PRIu32 " master_epoch=%" PRIu32
            " follower_gen=%" PRIu32 " follower_epoch=%" PRIu32 " follower_local=%u",
            c.at_us,c.session,c.token,c.conditions,c.kind,c.state,c.controller_operating,c.error_valid,c.error_us,
            c.clock_ready,c.peer_fresh,c.master_flags,c.follower_flags,c.master_age_us,c.follower_age_us,
            c.master_generation,c.master_epoch,c.follower_generation,c.follower_epoch,c.follower_local);
    }
    unsigned dropped=atomic_load_explicit(&sync_context_drops,memory_order_relaxed);
    if(dropped!=sync_context_reported_drops) {
        ESP_LOGI("djlink_pair_sync","sync_context_drops total=%u",dropped);
        sync_context_reported_drops=dropped;
    }
}

void djlink_gui_runtime_mock(unsigned scene) { atomic_store(&requested_mock, scene); }
void djlink_gui_runtime_leave_msc(void) { atomic_store(&requested_usb_exit, true); }

void djlink_gui_runtime_cancel_touch(void)
{
    pad_capture.valid = single_pad_capture.valid = false;
    unsigned held = 1;
    atomic_compare_exchange_strong(&seek_freeze, &held, 0);
    if (touch_phase != TOUCH_IDLE) touch_phase = TOUCH_DRAIN;
    pinch_valid = false;
    atomic_store(&seek_point, 0);
    djlink_ui_event_t ignored;
    djlink_ui_cancel_contact(&contact, &ignored);
    touch_blocked = true;
    touch_contact = 0;
    jog = (djlink_gui_jog_t){0};
    atomic_store_explicit(&desired_jog, 0, memory_order_release);
    djlink_gui_loader_cue_contact(loader, 0);
    atomic_store_explicit(&desired_cue, 0, memory_order_release);
    atomic_store(&jog_speed, 0);
}

bool djlink_gui_runtime_touch(bool down, unsigned point_x, unsigned point_y, uint32_t time_ms)
{
    if (xQueueReceive(frames, &touch_frame, 0) == pdTRUE) touch_has_frame = true;
    if (single_replaying && !pending_frame_current()) {
        djlink_gui_runtime_cancel_touch();
        return down;
    }
    if (!touch_has_frame || touch_frame.mock_scene || touch_blocked) {
        djlink_gui_runtime_cancel_touch();
        touch_blocked = down;
        return down;
    }
    djlink_ui_event_t event;
    if (contact.held && contact.owner.action == DJLINK_UI_SEEK_PREVIEW && seek_start_epoch != touch_frame.epoch) {
        djlink_gui_runtime_cancel_touch();
        touch_blocked = down;
        return down;
    }
    bool starting_contact = down && !contact.held;
    bool was_seek = contact.held && contact.owner.action == DJLINK_UI_SEEK_PREVIEW;
    bool emitted = djlink_ui_touch(&contact, &touch_frame.model, down, point_x, point_y, time_ms, &event);
    if (starting_contact && contact.held && contact.owner.action == DJLINK_UI_PAD)
        pad_capture = single_replaying ? single_pad_capture : capture_pad(time_ms);
    if (emitted && event.action == DJLINK_UI_SEEK_PREVIEW) {
        unsigned idle = 0;
        atomic_compare_exchange_strong(&seek_freeze, &idle, 1);
    } else if (emitted && event.action == DJLINK_UI_SEEK) atomic_store(&seek_freeze, 2);
    else if (!contact.held || contact.owner.action != DJLINK_UI_SEEK_PREVIEW) {
        unsigned held = 1;
        atomic_compare_exchange_strong(&seek_freeze, &held, 0);
    }
    if (!was_seek && contact.held && contact.owner.action == DJLINK_UI_SEEK_PREVIEW) seek_start_epoch = touch_frame.epoch;
    if (emitted && (event.action == DJLINK_UI_SEEK_PREVIEW || event.action == DJLINK_UI_SEEK))
        event.value = (int)(touch_frame.model.wave_start + (uint64_t)(unsigned)event.value *
            (touch_frame.model.wave_end - touch_frame.model.wave_start) / 10000);
    if (emitted && event.action == DJLINK_UI_SEEK_PREVIEW) {
        atomic_store(&seek_point, 0);
        atomic_store(&seek_generation, touch_frame.model.generation);
        atomic_store(&seek_epoch, seek_start_epoch);
        atomic_store(&seek_point, (unsigned)event.value + 1);
    } else if (!contact.held || contact.owner.action != DJLINK_UI_SEEK_PREVIEW) atomic_store(&seek_point, 0);
    if (emitted && (event.action == DJLINK_UI_JOG_BEGIN || event.action == DJLINK_UI_CUE)) {
        if (!++contact_serial) ++contact_serial;
        touch_contact = contact_serial;
    }
    bool held_cue = down && contact.held && contact.owner.action == DJLINK_UI_CUE && !(single_replaying && replay_released);
    uint32_t freshness = single_replaying ? replay_now : time_ms;
    atomic_store(&cue_updated_ms, freshness);
    djlink_gui_loader_cue_contact(loader, held_cue ? touch_contact : 0);
    atomic_store_explicit(&desired_cue, held_cue ? touch_contact : 0, memory_order_release);
    bool held_jog = contact.held && contact.owner.action == DJLINK_UI_JOG_BEGIN;
    atomic_store(&jog_speed, djlink_gui_jog_speed_at(&jog, held_jog, point_x, point_y, time_ms, 188, 292, 162));
    atomic_store(&jog_updated_ms, freshness);
    atomic_store_explicit(&desired_jog, held_jog ? touch_contact : 0, memory_order_release);
    if (emitted && event.action != DJLINK_UI_JOG_END && event.action != DJLINK_UI_SEEK_PREVIEW) {
        djlink_ui_input_t input = {.event = event, .generation = touch_frame.model.generation,
            .revision = touch_frame.model.revision, .epoch = touch_frame.epoch, .contact = touch_contact};
        if (event.action == DJLINK_UI_CUE && single_replaying && replay_released) input.contact = 0;
        if (event.action == DJLINK_UI_PAD) {
            input.touch_ms = pad_capture.touch_ms;
            input.position = pad_capture.position; input.position_valid = pad_capture.valid;
            input.quantize_divisor = pad_capture.divisor;
            input.snap_divisor = pad_capture.snap_divisor;
            input.generation = pad_capture.generation; input.revision = pad_capture.revision; input.epoch = pad_capture.epoch;
        }
        if (xQueueSend(inputs, &input, 0) != pdTRUE) {
            atomic_fetch_add(&drops, 1);
            if (event.action == DJLINK_UI_SEEK) atomic_store(&seek_freeze, 0);
            if (event.action == DJLINK_UI_JOG_BEGIN || event.action == DJLINK_UI_CUE) djlink_gui_runtime_cancel_touch();
        }
    }
    return contact.held || touch_blocked;
}

static void activate_single(uint32_t time_ms, bool tap)
{
    if (!pending_frame_current()) {
        djlink_gui_runtime_cancel_touch(); return;
    }
    djlink_ui_contact_t probe = {0};
    djlink_ui_event_t ignored;
    djlink_ui_touch(&probe, &single_frame.model, true, single_origin_x, single_origin_y, single_started, &ignored);
    if (tap && probe.owner.action == DJLINK_UI_JOG_BEGIN) return;
    replay_now = time_ms;
    replay_released = tap;
    single_replaying = true;
    if (probe.owner.action == DJLINK_UI_RATE) {
        probe.rate_tap = contact.rate_tap;
        contact = probe;
        contact.emitted = false;
    } else djlink_gui_runtime_touch(true, single_origin_x, single_origin_y, single_started);
    if (!touch_blocked) djlink_gui_runtime_touch(true, point_last_x, point_last_y, time_ms);
    single_replaying = false;
}

bool djlink_gui_runtime_points(const djlink_ui_point_t *points, unsigned count, uint32_t time_ms)
{
    if (xQueueReceive(frames, &touch_frame, 0) == pdTRUE) touch_has_frame = true;
    if (count && touch_phase == TOUCH_PENDING && (!pending_frame_current() ||
        (count > 1 && single_frame.epoch != touch_frame.epoch))) {
        if (single_pad_capture.valid)
            ESP_LOGI("djlink_hotcue", "hotcue_input,v1,phase=stale_touch,old_epoch=%u,new_epoch=%u", single_frame.epoch, touch_frame.epoch);
        djlink_gui_runtime_cancel_touch(); return true;
    }
    if (!count) {
        bool tap = touch_phase == TOUCH_PENDING;
        touch_phase = TOUCH_IDLE;
        pinch_valid = false;
        if (tap) activate_single(time_ms, true);
        return djlink_gui_runtime_touch(false, point_last_x, point_last_y, time_ms);
    }
    if (count == 2 && touch_phase == TOUCH_SINGLE && contact.held &&
        contact.owner.action == DJLINK_UI_CUE && points[0].id != points[1].id) {
        unsigned primary = points[0].id == single_id ? 0 : 1;
        unsigned secondary = 1 - primary;
        djlink_ui_contact_t probe = {0};
        djlink_ui_event_t pressed, released;
        djlink_ui_touch(&probe, &touch_frame.model, true, points[secondary].x, points[secondary].y, time_ms, &pressed);
        djlink_ui_touch(&probe, &touch_frame.model, false, points[secondary].x, points[secondary].y, time_ms, &released);
        if (points[primary].id == single_id && released.action == DJLINK_UI_PLAY) {
            djlink_gui_runtime_touch(true, points[primary].x, points[primary].y, time_ms);
            uint32_t cue = atomic_load_explicit(&desired_cue, memory_order_acquire);
            if (cue) atomic_store_explicit(&cue_play_contact, cue, memory_order_release);
            return true;
        }
    }
    if (count == 1 && (touch_phase == TOUCH_IDLE || touch_phase == TOUCH_PENDING || touch_phase == TOUCH_SINGLE)) {
        if (touch_phase == TOUCH_IDLE) {
            single_id = points[0].id;
            single_started = time_ms;
            single_origin_x = points[0].x; single_origin_y = points[0].y;
            single_frame = touch_frame;
            djlink_ui_contact_t probe = {0};
            djlink_ui_event_t ignored;
            djlink_ui_touch(&probe, &touch_frame.model, true, points[0].x, points[0].y, time_ms, &ignored);
            single_pad_capture = probe.owner.action == DJLINK_UI_PAD ? capture_pad(time_ms) : (pad_capture_t){0};
            if (probe.owner.action == DJLINK_UI_SEEK_PREVIEW) {
                unsigned idle = 0;
                atomic_compare_exchange_strong(&seek_freeze, &idle, 1);
            }
            touch_phase = TOUCH_PENDING;
        } else if (single_id != points[0].id) {
            if (single_pad_capture.valid) ESP_LOGI("djlink_hotcue", "hotcue_input,v1,phase=id_changed");
            djlink_gui_runtime_cancel_touch(); return true;
        }
        point_last_x = points[0].x; point_last_y = points[0].y;
        if (touch_phase == TOUCH_PENDING) {
            if ((uint32_t)(time_ms - single_started) < TOUCH_ARBITRATION_MS) return true;
            touch_phase = TOUCH_SINGLE;
            activate_single(time_ms, false);
            return true;
        }
        return djlink_gui_runtime_touch(true, point_last_x, point_last_y, time_ms);
    }
    if (count == 1) { djlink_gui_runtime_cancel_touch(); return true; }
    if (count != 2) return true;
    if (touch_phase == TOUCH_DRAIN) return true;
    if (touch_phase == TOUCH_SINGLE || (touch_phase == TOUCH_PENDING &&
        (uint32_t)(time_ms - single_started) >= TOUCH_ARBITRATION_MS)) {
        djlink_gui_runtime_cancel_touch(); return true;
    }
    if (touch_phase != TOUCH_MULTI) {
        bool valid = touch_has_frame && !touch_blocked && !touch_frame.mock_scene &&
            touch_frame.model.screen != DJLINK_UI_BROWSER && points[0].id != points[1].id;
        djlink_gui_runtime_cancel_touch();
        touch_phase = TOUCH_MULTI;
        pinch_valid = valid;
        pinch_distance = 0;
        pinch_committed = false;
        pinch_id_a = points[0].id; pinch_id_b = points[1].id;
        pinch_screen = touch_frame.model.screen; pinch_generation = touch_frame.model.generation;
    }
    if (pinch_generation != touch_frame.model.generation || pinch_screen != (unsigned)touch_frame.model.screen ||
        !((points[0].id == pinch_id_a && points[1].id == pinch_id_b) ||
          (points[0].id == pinch_id_b && points[1].id == pinch_id_a))) pinch_valid = false;
    for (unsigned index = 0; index < 2; index++)
        if (points[index].x >= 480 || points[index].y >= 480) pinch_valid = false;
    if (!pinch_valid) { touch_phase = TOUCH_DRAIN; return true; }
    if (pinch_committed) return true;
    int dx = (int)points[0].x - (int)points[1].x, dy = (int)points[0].y - (int)points[1].y;
    unsigned distance = (unsigned)(dx * dx + dy * dy);
    if (distance < 16) return true;
    if (!pinch_distance) { pinch_distance = distance; return true; }
    bool inward = distance >= pinch_distance * 4;
    if (!inward && distance * 4 > pinch_distance) return true;
    djlink_ui_input_t input = {.event = {inward ? DJLINK_UI_ZOOM_IN : DJLINK_UI_ZOOM_OUT, 0}, .generation = touch_frame.model.generation,
        .revision = touch_frame.model.revision, .epoch = touch_frame.epoch};
    if (xQueueSend(inputs, &input, 0) != pdTRUE) atomic_fetch_add(&drops, 1);
    pinch_committed = true;
    pinch_distance = distance;
    return true;
}

static atomic_uint published, received, receive_timeouts, receive_us;

void djlink_gui_runtime_read_counters(djlink_gui_counters_t *out)
{
    out->published = atomic_load_explicit(&published, memory_order_relaxed);
    out->received = atomic_load_explicit(&received, memory_order_relaxed);
    out->receive_timeouts = atomic_load_explicit(&receive_timeouts, memory_order_relaxed);
    out->receive_us = atomic_load_explicit(&receive_us, memory_order_relaxed);
}

bool djlink_gui_runtime_view(djlink_ui_snapshot_t *snapshot)
{
    return xQueueReceive(views, snapshot, pdMS_TO_TICKS(20)) == pdTRUE;
}

void djlink_gui_runtime_visible(const djlink_ui_snapshot_t *snapshot)
{
    if(snapshot->model.screen==DJLINK_UI_LIBRARY) atomic_store(&library_visible,true);
    input_frame_t frame = {.model = snapshot->model, .epoch = snapshot->epoch, .mock_scene = snapshot->mock_scene,
        .repeat_epoch_floor = snapshot->repeat_epoch_floor, .repeat_slot_plus_one = snapshot->repeat_slot_plus_one};
    xQueueOverwrite(frames, &frame);
}

static const char *track_title(uint32_t track)
{
    const char *title = djlink_storage_mp3_title(track);
    if (title) return title;
    const char *path = djlink_storage_mp3_path(track);
    if (!path) return "";
    const char *base = strrchr(path, '/');
    return base ? base + 1 : path;
}

static void playlist_open(djlink_ui_model_t *model, uint32_t node)
{
    uint32_t parent = 0;
    bool folder = true;
    if (node && !djlink_storage_playlist_parent(node, &parent, &folder)) return;
    model->playlist_node = node;
    model->playlist_tracks = !folder;
    model->playlist_total = (uint32_t)djlink_storage_playlist_count(node) + (node ? 1 : 0);
    model->scroll = model->playlist_scroll = 0;
    model->selected = model->playlist_selected = DJLINK_UI_NO_TRACK;
    model->revision++;
}

static void browser_select(djlink_ui_model_t *model, uint32_t row)
{
    if (model->category != DJLINK_UI_PLAYLIST) { djlink_ui_select(model, row); return; }
    if (model->screen != DJLINK_UI_BROWSER || model->confirming || row >= model->playlist_total) return;
    if (model->playlist_node && !row) {
        uint32_t parent; bool folder;
        if (djlink_storage_playlist_parent(model->playlist_node, &parent, &folder)) playlist_open(model, parent);
        return;
    }
    djlink_storage_playlist_row_t item;
    if (!djlink_storage_playlist_row(model->playlist_node, row - (model->playlist_node ? 1 : 0), &item)) return;
    if (item.is_track) djlink_ui_select(model, item.id);
    else playlist_open(model, item.id);
}

static bool hotcue_committed(const control_state_t *state)
{
    return state->busy && state->pending.operation == DJLINK_UI_WORK_CUE_GO &&
        state->audio.hotcue_commits != state->hotcue_baseline;
}

#if DJLINK_SYNC_FIXED_RATE
static void fixed_rate_end(control_state_t *state,const char *reason)
{
    (void)reason; /* Host logging stubs discard arguments. */
    if(!state->fixed_active) return;
    state->fixed_active=false;
    state->sync_requested=false;
    state->sync_base_rate_ppm=0;
    if(state->sync_token!=UINT32_MAX) state->sync_token++;
    djlink_audio_output_phase_cancel();
    ESP_LOGI("djlink_pair_sync","fixed_rate end reason=%s",reason);
}
#endif

static void publish(control_state_t *state)
{
    if (state->sync_generation!=state->model.generation) {
        state->sync_generation=state->model.generation; state->sync_requested=false;
        state->sync_base_rate_ppm=0;
        if (state->sync_token!=UINT32_MAX) state->sync_token++;
    }
    bool phase_blocked=!state->sync_requested || state->busy || state->cue_contact || state->audio.scratching ||
        state->audio.paused || state->model.confirming || state->model.screen==DJLINK_UI_USB;
    if(state->phase_control_token!=state->sync_token || state->phase_control_generation!=state->model.generation) {
        djlink_audio_output_phase_cancel();
        if(!state->phase_detail.reason || !state->phase_result_valid || state->phase_result.payload.result.state<DJLINK_V3_APPLIED)
            state->phase_result_valid=false;
        state->phase_on_us=state->sync_requested?(uint64_t)esp_timer_get_time():0;
        state->phase_applied_us=state->phase_published_us=0;state->sync_operating=false;state->operating_session=0;
        state->phase_control_token=state->sync_token;state->phase_control_generation=state->model.generation;
    } else if(phase_blocked && !state->phase_blocked) djlink_audio_output_phase_cancel();
    state->phase_blocked=phase_blocked;
    if(phase_blocked || !state->audio.ready || state->audio.fault ||
       (state->sync_operating && state->audio.sync_source_epoch && state->audio.sync_source_epoch!=state->operating_source) ||
       (state->sync_operating && state->audio.sync_transport_epoch && state->audio.sync_transport_epoch!=state->operating_epoch))
        state->sync_operating=false;
#if DJLINK_SYNC_FIXED_RATE
    if(state->fixed_active) {
        if(state->audio.sync_transport_epoch==state->fixed_post_epoch) state->fixed_post_seen=true;
        if(phase_blocked || !state->audio.ready || state->audio.fault ||
           (state->fixed_source && state->audio.sync_source_epoch && state->audio.sync_source_epoch!=state->fixed_source) ||
           (state->fixed_post_seen && state->audio.sync_transport_epoch && state->audio.sync_transport_epoch!=state->fixed_post_epoch))
            fixed_rate_end(state,"local_operation_or_context");
    }
#endif
    djlink_sync_v3_t phase_result;
    djlink_phase_detail_t phase_detail;
    if(djlink_audio_output_phase_result_detail(&phase_result,&phase_detail) &&
       (!state->phase_result.context.request || state->phase_result.session!=phase_result.session ||
        phase_result.context.request>state->phase_result.context.request ||
        (phase_result.context.request==state->phase_result.context.request &&
         (state->phase_result.payload.result.state<DJLINK_V3_APPLIED ||
          (phase_result.context.revision==state->phase_result.context.revision &&
           phase_result.payload.result.state==state->phase_result.payload.result.state)))) &&
       (!state->link.diagnostic.active_session || phase_result.session==state->link.diagnostic.active_session) &&
       (!state->link.has_phase || state->link.phase_command.session!=phase_result.session ||
        phase_result.context.request>=state->link.phase_command.context.request) &&
       (phase_detail.reason || (phase_result.context.follower_token==state->sync_token &&
        phase_result.context.follower_generation==state->model.generation))) {
        if(phase_result.payload.result.state>=DJLINK_V3_CANCELLED && (!state->phase_result_valid ||
           state->phase_result.payload.result.state!=phase_result.payload.result.state))
            ESP_LOGI("djlink_pair_sync","phase_terminal token=%" PRIu32 " request=%" PRIu32 " revision=%" PRIu32 " state=%u",
                state->sync_token,phase_result.context.request,phase_result.context.revision,(unsigned)phase_result.payload.result.state);
        state->phase_result=phase_result;state->phase_detail=phase_detail;state->phase_result_valid=true;
        if(phase_result.payload.result.state==DJLINK_V3_APPLIED &&
           phase_result.context.follower_token==state->sync_token &&
           phase_result.context.follower_generation==state->model.generation &&
           (!state->link.diagnostic.active_session || phase_result.session==state->link.diagnostic.active_session)) {
            bool new_applied=state->phase_control_session!=phase_result.session ||
                phase_result.context.request>state->last_applied_capture;
            if(new_applied) {
                state->phase_control_session=phase_result.session;
                state->last_applied_capture=phase_result.context.request;
                state->sync_base_rate_ppm=phase_result.context.base_ppm;
                if(phase_detail.reason)
                    ESP_LOGI("djlink_pair_sync","recapture_applied id=%" PRIu32 " reason=%u token=%" PRIu32 " applied_us=%" PRIu64,
                        state->last_applied_capture,(unsigned)phase_detail.reason,phase_result.context.follower_token,phase_result.payload.result.applied_us);
            }
#if DJLINK_SYNC_FIXED_RATE
            if(new_applied && !state->fixed_active && state->sync_requested && !phase_blocked) {
                state->fixed_active=true;state->fixed_post_seen=false;
                state->fixed_base=phase_result.context.base_ppm;
                state->fixed_source=state->audio.sync_source_epoch;
                state->fixed_post_epoch=phase_result.payload.result.post_epoch;
                state->fixed_session=phase_result.session;
                state->fixed_capture=phase_result.context.request;
                (void)djlink_audio_output_set_stream_rate_ppm(state->fixed_base);
                ESP_LOGI("djlink_pair_sync","fixed_rate receiver_start capture=%" PRIu32
                    " base_ppm=%" PRIu32 " nudge_ppm=0",phase_result.context.request,state->fixed_base);
            }
#endif
            if(!state->phase_applied_us) {
                state->phase_applied_us=phase_result.payload.result.applied_us;
                ESP_LOGI("djlink_pair_sync","phase_applied token=%" PRIu32 " on_us=%" PRIu64 " applied_us=%" PRIu64
                    " reference_us=%" PRIu64 " on_to_applied_us=%" PRIu64 " frame=%" PRIu32 " post_epoch=%" PRIu32,
                    state->sync_token,state->phase_on_us,state->phase_applied_us,phase_result.payload.result.reference_us,
                    state->phase_applied_us>=state->phase_on_us?state->phase_applied_us-state->phase_on_us:0,
                    phase_result.payload.result.source_frame,phase_result.payload.result.post_epoch);
            }
        }
    }
    djlink_gui_link_view_t incoming;
    if (!state->busy && !state->cue_contact && !state->audio.scratching &&
        !state->model.confirming && state->model.screen != DJLINK_UI_USB &&
        xQueueReceive(link_views, &incoming, 0) == pdTRUE) {
        if (incoming.state == DJLINK_UI_LINK_APPROVAL && incoming.attempt == state->decided_attempt)
            incoming.state = state->link.state;
        bool prompt = incoming.state == DJLINK_UI_LINK_APPROVAL && incoming.attempt != 0;
        if (state->model.pair_confirming != prompt || state->link.attempt != incoming.attempt ||
            memcmp(state->link.peer, incoming.peer, 6)) state->model.revision++;
        if(incoming.state!=DJLINK_UI_LINK_CONNECTED && state->link.state==DJLINK_UI_LINK_CONNECTED)
            djlink_audio_output_phase_cancel();
        bool same_session=!incoming.diagnostic.active_session ||
            !state->operating_session || incoming.diagnostic.active_session==state->operating_session;
        bool valid_command=incoming.state==DJLINK_UI_LINK_CONNECTED && same_session &&
            incoming.sync_token==state->sync_token && incoming.track_generation==state->model.generation &&
            (uint64_t)esp_timer_get_time()<incoming.command_expires_us;
        uint32_t target_epoch=incoming.sync==DJLINK_UI_SYNC_MASTER?incoming.diagnostic.master_epoch:incoming.diagnostic.follower_epoch;
        bool current_epoch=!target_epoch || target_epoch==state->audio.sync_transport_epoch;
        if(state->sync_requested && valid_command && incoming.diagnostic.follower_epoch && current_epoch && !incoming.has_phase &&
           incoming.diagnostic.session==incoming.diagnostic.active_session && incoming.diagnostic.session &&
           incoming.diagnostic.kind==DJLINK_V3_RATE && incoming.sync==DJLINK_UI_SYNC_OFF) {
            /* MASTER changed track. Freeze the rate Audio actually adopted;
             * neither the new command nor the old musical base owns tempo now. */
            unsigned held=state->audio.active_rate_ppm;
            if(held>=DJLINK_ENGINE_RATE_MIN_PPM && held<=DJLINK_ENGINE_RATE_MAX_PPM)
                (void)djlink_audio_output_set_stream_rate_ppm(held);
            state->sync_requested=false;state->sync_base_rate_ppm=0;
            state->sync_operating=false;state->operating_session=0;
            if(state->sync_token!=UINT32_MAX) state->sync_token++;
            djlink_audio_output_phase_cancel();
            valid_command=false;
        }
        if(incoming.state!=DJLINK_UI_LINK_CONNECTED || !same_session) {state->sync_operating=false;state->operating_session=0;}
        if(valid_command && current_epoch && !phase_blocked) {
            if(incoming.sync==DJLINK_UI_SYNC_SYNCED && !incoming.has_phase) {
                state->sync_operating=true;
                state->operating_session=incoming.diagnostic.active_session;
                state->operating_source=state->audio.sync_source_epoch;
                state->operating_epoch=state->audio.sync_transport_epoch;
            } else if(incoming.has_phase && incoming.phase_command.context.request!=state->last_applied_capture)
                state->sync_operating=false;
            else if(incoming.diagnostic.kind==DJLINK_V3_RATE && incoming.sync!=DJLINK_UI_SYNC_SYNCED)
                state->sync_operating=false;
        }
        state->link = incoming;
#if DJLINK_SYNC_FIXED_RATE
        if(state->fixed_active) {
            if(incoming.state!=DJLINK_UI_LINK_CONNECTED || incoming.sync==DJLINK_UI_SYNC_OFF ||
               (incoming.sync_token && incoming.sync_token!=state->sync_token) ||
               (incoming.track_generation && incoming.track_generation!=state->model.generation) ||
               (incoming.diagnostic.active_session && incoming.diagnostic.active_session!=state->fixed_session) ||
               (incoming.has_phase && incoming.phase_command.context.request!=state->fixed_capture))
                fixed_rate_end(state,"peer_operation_or_disconnect");
            else {
                incoming.sync_rate_ppm=state->fixed_base;
                incoming.sync_base_rate_ppm=state->fixed_base;
                state->sync_base_rate_ppm=state->fixed_base;
            }
        }
#endif
        if(state->phase_result_valid && incoming.diagnostic.active_session==state->phase_result.session && incoming.result_ack==state->phase_result.context.request &&
           incoming.revision_ack==state->phase_result.context.revision &&
           incoming.state_ack==state->phase_result.payload.result.state && incoming.state_ack>=DJLINK_V3_APPLIED)
            state->phase_result_valid=false;
        state->model.pair_confirming = prompt;
        if (state->sync_requested && incoming.state!=DJLINK_UI_LINK_CONNECTED && state->sync_base_rate_ppm)
            djlink_audio_output_set_stream_rate_ppm(state->sync_base_rate_ppm);
        if(incoming.has_phase && state->sync_requested && !phase_blocked &&
#if DJLINK_SYNC_FIXED_RATE
           !state->fixed_active &&
#endif
           incoming.state==DJLINK_UI_LINK_CONNECTED &&
           incoming.phase_command.context.follower_generation==state->model.generation &&
           incoming.phase_command.context.follower_token==state->sync_token &&
           incoming.phase_command.context.follower_epoch==state->audio.sync_transport_epoch &&
           state->audio.sync_source_epoch && state->audio.ready && !state->audio.fault &&
           (uint64_t)esp_timer_get_time()<=incoming.phase_command.payload.phase.expires_us) {
            const djlink_sync_v3_t *p=&incoming.phase_command;
            bool terminal=state->phase_result_valid && state->phase_result.session==p->session &&
                state->phase_result.context.request==p->context.request &&
                state->phase_result.payload.result.state>=DJLINK_V3_APPLIED;
            if(!terminal) {
                djlink_phase_detail_t detail=incoming.phase_detail;
                detail.preparation_failed=djlink_audio_output_prepare_phase_resources()!=ESP_OK;
                (void)djlink_audio_output_phase_submit_detail(p,&detail);
            }
        }
        if (state->sync_requested && incoming.sync!=DJLINK_UI_SYNC_MASTER && valid_command && current_epoch &&
            incoming.sync_rate_ppm>=DJLINK_ENGINE_RATE_MIN_PPM && incoming.sync_rate_ppm<=DJLINK_ENGINE_RATE_MAX_PPM &&
            state->audio.ready && !state->audio.fault) {
            state->error=djlink_audio_output_set_stream_rate_ppm(
                state->audio.paused ? incoming.sync_base_rate_ppm : incoming.sync_rate_ppm);
            state->sync_base_rate_ppm=incoming.sync_base_rate_ppm;
        } else if (!incoming.has_phase && incoming.sync!=DJLINK_UI_SYNC_MASTER && state->sync_requested && state->sync_base_rate_ppm && state->audio.ready && !state->audio.fault) {
            // Never keep a transient phase nudge after its command expires or is invalidated.
            djlink_audio_output_set_stream_rate_ppm(state->sync_base_rate_ppm);
        }
    }
    #if DJLINK_SYNC_FIXED_RATE
    if(state->fixed_active) state->sync_base_rate_ppm=state->fixed_base;
#endif
    if(state->sync_requested && state->link.sync!=DJLINK_UI_SYNC_MASTER && state->sync_base_rate_ppm && state->audio.ready && !state->audio.fault &&
       (phase_blocked || (uint64_t)esp_timer_get_time()>=state->link.command_expires_us))
        (void)djlink_audio_output_set_stream_rate_ppm(state->sync_base_rate_ppm);
    if(state->sync_requested && state->phase_applied_us && !state->phase_published_us && state->sync_operating) {
        state->phase_published_us=(uint64_t)esp_timer_get_time();
        ESP_LOGI("djlink_pair_sync","sync_published token=%" PRIu32 " on_to_synced_us=%" PRIu64 " applied_to_published_us=%" PRIu64,
            state->sync_token,state->phase_published_us-state->phase_on_us,state->phase_published_us-state->phase_applied_us);
    }
    djlink_gui_deck_view_t deck_view={.local_us=state->audio.sync_local_us,
        .anchor_sequence=state->audio.sync_sequence,.transport_epoch=state->audio.sync_transport_epoch,
        .pcm_epoch=state->audio.sync_source_epoch,
        .generation=state->model.generation,.sync_token=state->sync_token,
        .phase_q32=state->audio.sync_phase_q32,.native_bpm_x100=state->audio.native_bpm_x100,
        .rate_ppm=state->audio.paused ?
            (state->audio.requested_rate_ppm?state->audio.requested_rate_ppm:state->audio.requested_rate*1000) :
            (state->audio.active_rate_ppm?state->audio.active_rate_ppm:state->audio.active_rate*1000),.playing=state->audio.ready && !state->audio.paused && !state->audio.fault && !state->busy && !state->audio.scratching,
        .phase_valid=state->audio.sync_phase_valid,.sync_requested=state->sync_requested};
    deck_view.source_changing=state->cue_contact || state->model.screen==DJLINK_UI_USB || (state->busy &&
        (state->pending.operation==DJLINK_UI_WORK_LOAD || state->pending.operation==DJLINK_UI_WORK_PREPARE ||
         state->pending.operation==DJLINK_UI_WORK_MSC || state->pending.operation==DJLINK_UI_WORK_USB_EXIT ||
         state->pending.operation==DJLINK_UI_WORK_SEEK || state->pending.operation==DJLINK_UI_WORK_NORMAL_RETURN ||
         state->pending.operation==DJLINK_UI_WORK_PAUSE || state->pending.operation==DJLINK_UI_WORK_NORMAL_PREVIEW ||
         state->pending.operation==DJLINK_UI_WORK_JOG_BEGIN || state->pending.operation==DJLINK_UI_WORK_JOG_END ||
         state->pending.operation==DJLINK_UI_WORK_BEAT_JUMP || state->pending.operation==DJLINK_UI_WORK_CUE_GO));
    deck_view.rate_observation=state->audio.rate_observation;
    deck_view.has_phase_result=state->phase_result_valid;deck_view.phase_result=state->phase_result;
    deck_view.phase_detail=state->phase_detail;
    xQueueOverwrite(deck_views,&deck_view);
    djlink_ui_snapshot_t view;
    _Static_assert(sizeof(view.audio.preview) == sizeof(state->audio.preview), "Waveform capacities must match");
    djlink_ui_snapshot_init(&view, &state->model, ++state->sequence);
    view.link_state = state->link.state;
    view.sync_state=state->link.sync==DJLINK_UI_SYNC_MASTER?DJLINK_UI_SYNC_MASTER:DJLINK_UI_SYNC_OFF;
    if(state->sync_requested) {
        bool current=state->link.sync_token==state->sync_token && state->link.track_generation==state->model.generation &&
            (uint64_t)esp_timer_get_time()<state->link.command_expires_us;
        view.sync_state=current && state->link.sync!=DJLINK_UI_SYNC_SYNCED?state->link.sync:DJLINK_UI_SYNC_WAITING;
    }
    if(state->sync_requested && state->link.state==DJLINK_UI_LINK_CONNECTED && state->sync_operating)
        view.sync_state=DJLINK_UI_SYNC_SYNCED;
    if(state->sync_requested && phase_blocked && state->link.sync!=DJLINK_UI_SYNC_MASTER) view.sync_state=DJLINK_UI_SYNC_WAITING;
    djlink_ui_sync_change_t change;
    uint64_t transition_us=(uint64_t)esp_timer_get_time();
    if(djlink_ui_sync_trace(&state->sync_trace,transition_us,view.link_state,view.sync_state,state->sync_token,&change)) {
        sync_trace_record_t record={.at_us=transition_us,.token=state->sync_token,
            .link=(unsigned)view.link_state,.sync=(unsigned)view.sync_state,.change=change,
            .diagnostic=state->link.diagnostic,.generation=state->model.generation,.epoch=state->audio.sync_transport_epoch,
            .locked_token=state->sync_trace.locked_token,.locked_session=state->sync_trace.locked_session,
            .locked_expires_us=state->sync_trace.locked_expires_us,
            .conditions=djlink_ui_sync_conditions(&state->link.diagnostic,transition_us,view.link_state,
                state->sync_token,state->model.generation),
            .valid=transition_us<state->link.command_expires_us && state->link.sync_token==state->sync_token &&
                state->link.track_generation==state->model.generation};
        if(xQueueSend(sync_trace_events,&record,0)!=pdTRUE)
            atomic_fetch_add_explicit(&sync_trace_drops,1,memory_order_relaxed);
    }
    djlink_ui_sync_remember_locked(&state->sync_trace,state->sync_token,state->link.diagnostic.session,
        state->link.command_expires_us,transition_us<state->link.command_expires_us &&
        state->link.sync_token==state->sync_token && state->link.track_generation==state->model.generation,
        view.link_state,view.sync_state);
    view.sync_requested=state->sync_requested;
    view.display_rate_ppm=state->sync_requested && state->sync_base_rate_ppm ? state->sync_base_rate_ppm :
        state->audio.requested_rate_ppm ? state->audio.requested_rate_ppm : state->audio.requested_rate*1000;
    view.link_attempt = state->link.attempt;
    memcpy(view.link_peer, state->link.peer, 6);
    view.epoch = state->epoch;
    view.busy = state->busy;
    if(state->model.screen==DJLINK_UI_LIBRARY) {
        djlink_storage_library_status_t progress;djlink_storage_library_status(&progress);
        view.library_phase=state->library_phase==5?5:progress.phase;
        view.library_done=progress.done;view.library_total=progress.total;view.library_bytes=progress.bytes;
    }
    view.repeat_epoch_floor = state->repeat_epoch_floor;
    view.repeat_slot_plus_one = state->repeat_slot_plus_one;
    view.hotcue_committed = hotcue_committed(state);
    if (view.hotcue_committed) {
        if (!state->hotcue_seen) {
            ESP_LOGI("djlink_hotcue", "hotcue_ui,v1,phase=commit,slot=%u,position=%u", state->pending.argument + 1, state->audio.position_frames);
            state->hotcue_seen = true;
        }
        if (!state->audio.preview_checked) state->hotcue_metadata_misses++;
    }
    djlink_settings_t settings = djlink_settings_get();
    view.setting_backend = settings.backend; view.setting_volume = settings.volume;
    view.setting_brightness = settings.brightness; view.settings_dirty = settings.dirty;
    view.setting_quantize = settings.quantize; view.setting_quantize_divisor = settings.quantize_divisor;
    view.setting_snap = settings.snap; view.setting_snap_divisor = settings.snap_divisor;
    view.cue_sampling = state->cue_contact != 0;
    view.cue_position = state->cue_position;
    if (state->model.screen == DJLINK_UI_USB || state->model.screen == DJLINK_UI_LIBRARY) {
        view.last_error = state->error;
        xQueueOverwrite(views, &view);

        return;
    }
    unsigned point = atomic_load(&seek_point);
    if (!state->busy && !state->audio.scratching && state->audio.ready && state->audio.duration_frames && point &&
        atomic_load(&seek_generation) == state->model.generation && atomic_load(&seek_epoch) == state->epoch) {
        view.seek_preview = true;
        view.seek_frames = (uint32_t)((uint64_t)(point - 1) * (state->audio.duration_frames - 1) / 10000);
    } else if (state->busy && state->pending.operation == DJLINK_UI_WORK_SEEK) {
        view.seek_preview = true;
        view.seek_frames = state->pending.argument;
    }
    view.mock_scene = state->mock_scene;
    view.last_error = state->error;
    view.input_drops = atomic_load(&drops);
    if ((state->busy && state->pending.operation == DJLINK_UI_WORK_LOAD) || !state->audio.ready || state->audio.fault)
        state->native_bpm_x100 = 0;
    else if (state->audio.native_bpm_checked)
        state->native_bpm_x100 = state->audio.native_bpm_x100;
    view.audio = (djlink_ui_audio_view_t){.ready = state->audio.ready, .paused = state->audio.paused,
        .fault = state->audio.fault, .scratching = state->audio.scratching,
        .position_frames = state->audio.position_frames, .duration_frames = state->audio.duration_frames,
        .requested_rate = state->audio.requested_rate, .active_rate = state->audio.active_rate,
        .requested_rate_ppm=state->audio.requested_rate_ppm,.active_rate_ppm=state->audio.active_rate_ppm,
        .native_bpm_x100 = state->native_bpm_x100,
        .output_backend = state->audio.output_backend,
        .hotcue_mask = state->audio.hotcue_mask, .hotcue_ready_mask = state->audio.hotcue_ready_mask,
        .underruns = state->audio.underruns, .errors = state->audio.errors};
    if (!state->audio.ready || state->audio.fault || (state->busy && state->pending.operation == DJLINK_UI_WORK_LOAD))
        state->quantize_available = false;
    else if (state->audio.native_bpm_checked) state->quantize_available = state->audio.quantize_available;
    view.audio.quantize_available = state->quantize_available;
    bool grid_allowed = state->model.wave_scroll && state->audio.ready && !state->audio.fault &&
        !(state->busy && state->pending.operation == DJLINK_UI_WORK_LOAD);
    if (!grid_allowed || state->grid_start != state->model.wave_start || state->grid_end != state->model.wave_end ||
        state->grid_duration != state->audio.duration_frames) state->beatgrid = (djlink_audio_grid_t){0};
    if (grid_allowed && state->audio.beatgrid_checked) state->beatgrid = state->audio.beatgrid;
    state->grid_start = state->model.wave_start; state->grid_end = state->model.wave_end;
    state->grid_duration = state->audio.duration_frames;
    view.audio.beatgrid = state->beatgrid;
    memcpy(view.audio.hotcue_positions, state->audio.hotcue_positions, sizeof(view.audio.hotcue_positions));
    if ((state->busy && state->pending.operation == DJLINK_UI_WORK_LOAD) ||
        (!state->audio.ready && !state->busy)) state->preview_valid = false;
    else if (state->audio.preview_checked || state->audio.preview_valid) {
        state->preview_valid = state->audio.preview_valid && state->audio.preview_count &&
            state->audio.preview_count <= sizeof(state->preview);
        state->preview_count = state->audio.preview_count;
        memcpy(state->preview, state->audio.preview, sizeof(state->preview));
    }
    state->model.wave_bpm_x100 = state->native_bpm_x100;
    view.audio.preview_valid = state->preview_valid;
    view.audio.preview_count = state->preview_count;
    memcpy(view.audio.preview, state->preview, sizeof(view.audio.preview));
    for (unsigned row = 0; row < 4; row++) {
        uint32_t index = state->model.scroll + row, track = DJLINK_UI_NO_TRACK;
        view.row_tracks[row] = DJLINK_UI_NO_TRACK;
        if (state->model.category == DJLINK_UI_TRACKS && index < state->model.total) track = index;
        else if (state->model.category == DJLINK_UI_PLAYLIST && index < state->model.playlist_total) {
            if (state->model.playlist_node && !index) {
                djlink_ui_text_copy(view.rows[row], sizeof(view.rows[row]), "..  BACK");
                view.row_kinds[row] = 4;
            } else {
                djlink_storage_playlist_row_t item;
                if (djlink_storage_playlist_row(state->model.playlist_node, index - (state->model.playlist_node ? 1 : 0), &item)) {
                    if (item.is_track) track = item.id;
                    else {
                        djlink_ui_text_copy(view.rows[row], sizeof(view.rows[row]), item.name);
                        view.row_kinds[row] = item.is_folder ? 2 : 3;
                    }
                }
            }
        }
        if (track < state->model.total) {
            view.row_tracks[row] = track; view.row_kinds[row] = 1;
            djlink_ui_text_copy(view.rows[row], sizeof(view.rows[row]), track_title(track));
            view.row_bpm_x100[row] = djlink_storage_mp3_bpm_x100(track);
            djlink_ui_text_copy(view.row_keys[row], sizeof(view.row_keys[row]), djlink_storage_mp3_key(track));
        }
    }
    djlink_ui_text_copy(view.playlist_title, sizeof(view.playlist_title), djlink_storage_playlist_name(state->model.playlist_node));
    djlink_ui_text_copy(view.playing_title, sizeof(view.playing_title), track_title(state->model.loaded));
    djlink_ui_text_copy(view.selected_title, sizeof(view.selected_title), track_title(state->model.selected));
    xQueueOverwrite(views, &view);

}

static bool submit_at(control_state_t *state, djlink_ui_work_t operation, unsigned argument, uint32_t contact_id,
    uint32_t position, unsigned divisor, uint32_t touch_ms)
{
    if(operation==DJLINK_UI_WORK_LOAD && !djlink_storage_library_ready()) return false;
    if (state->busy || (operation != DJLINK_UI_WORK_LOAD && state->model.serial == UINT32_MAX)) return false;
    djlink_ui_load_t request;
    if (operation == DJLINK_UI_WORK_LOAD) {
#ifdef CONFIG_DJLINK_LOAD_DIAGNOSTICS
        state->model.request.touch_ms = (uint32_t)(esp_timer_get_time()/1000);
#endif
        request = state->model.request;
    }
    else request = (djlink_ui_load_t){.id = ++state->model.serial, .generation = state->model.generation,
        .track = state->model.loaded == DJLINK_UI_NO_TRACK ? 0 : state->model.loaded,
        .operation = operation, .argument = argument, .position = position, .quantize_divisor = divisor, .touch_ms = touch_ms};
    if (operation == DJLINK_UI_WORK_CUE_GO) {
        state->hotcue_baseline = djlink_audio_output_hotcue_commits();
        state->hotcue_metadata_misses = state->hotcue_rejected = 0;
        state->hotcue_repeat_requests = 0;
        state->hotcue_seen = false;
    }
    djlink_audio_output_phase_cancel();
    if (!djlink_gui_loader_submit(loader, request)) {
        state->error = ESP_ERR_INVALID_STATE;
        if (operation == DJLINK_UI_WORK_LOAD) djlink_ui_complete(&state->model, request, false);
        return false;
    }
    state->pending = request;
    state->busy = true;
    if (operation == DJLINK_UI_WORK_CUE_GO && !divisor && !djlink_settings_get().quantize) {
        if (state->repeat_slot_plus_one != argument + 1) state->repeat_epoch_floor = state->epoch;
        state->repeat_slot_plus_one = argument + 1;
    } else state->repeat_slot_plus_one = 0;
    state->epoch++;
    state->error = ESP_OK;
    if (operation == DJLINK_UI_WORK_JOG_BEGIN) state->jog = (djlink_ui_jog_owner_t){.contact = contact_id};
    return true;
}

static bool submit(control_state_t *state, djlink_ui_work_t operation, unsigned argument, uint32_t contact_id)
{
    return submit_at(state, operation, argument, contact_id, 0, 0, 0);
}

static void leave_usb(control_state_t *state)
{
    if(submit(state,DJLINK_UI_WORK_USB_EXIT,0,0)) {
        state->library_media=true;state->library_phase=1;state->model.screen=DJLINK_UI_LIBRARY;
    }
}

static void process(control_state_t *state, const djlink_ui_input_t *input)
{
    bool repeat_boundary = input->event.action == DJLINK_UI_PAD && state->model.screen == DJLINK_UI_CUES &&
        !state->model.cue_edit && state->repeat_slot_plus_one == (unsigned)input->event.value + 1 &&
        state->repeat_slot_plus_one && input->position_valid && !input->quantize_divisor && !djlink_settings_get().quantize &&
        input->generation == state->model.generation && input->revision == state->model.revision &&
        (uint32_t)((uint32_t)(esp_timer_get_time() / 1000) - input->touch_ms) <= 80 &&
        (uint32_t)(input->epoch - state->repeat_epoch_floor) <= (uint32_t)(state->epoch - state->repeat_epoch_floor);
    if ((!djlink_ui_input_current(&state->model, state->epoch, input) && !repeat_boundary) || state->mock_scene) {
        if (input->event.action == DJLINK_UI_PAD)
            ESP_LOGI("djlink_hotcue", "hotcue_input,v1,phase=stale_control,slot=%d", input->event.value + 1);
        if (input->event.action == DJLINK_UI_SEEK) atomic_store(&seek_freeze, 0);
        return;
    }
    djlink_ui_action_t action = input->event.action;
    if(state->model.screen==DJLINK_UI_LIBRARY) {
        if(action==DJLINK_UI_MSC) {
            state->library_start=false;
            if(state->busy) {state->library_usb=true;djlink_storage_library_cancel();}
            else {state->model.screen=DJLINK_UI_USB;submit(state,DJLINK_UI_WORK_MSC,0,0);}
        } else if(action==DJLINK_UI_LOAD && !state->busy) {
            state->library_start=false;state->library_phase=1;submit(state,state->library_media?DJLINK_UI_WORK_USB_EXIT:DJLINK_UI_WORK_PREPARE,0,0);
        }
        return;
    }
    int value = input->event.value;
    if (state->model.pair_confirming) {
        if (action == DJLINK_UI_CONFIRM || action == DJLINK_UI_CANCEL || action == DJLINK_UI_RETURN_DECK) {
            djlink_gui_link_decision_t decision = {.attempt = state->link.attempt, .approved = action == DJLINK_UI_CONFIRM};
            xQueueOverwrite(link_decisions, &decision);
            state->decided_attempt = state->link.attempt;
            state->model.pair_confirming = false;
            state->link.state = action == DJLINK_UI_CONFIRM ? DJLINK_UI_LINK_VERIFYING : DJLINK_UI_LINK_LOCAL;
            state->model.revision++;
        }
        return;
    }
    if (state->model.screen == DJLINK_UI_USB) {
        if (action == DJLINK_UI_USB_EXIT && !state->busy) leave_usb(state);
        return;
    }
    if (state->model.msc_confirming) {
        if (action == DJLINK_UI_CONFIRM && !state->busy) {
            if (state->model.generation >= UINT32_MAX - 1 || state->model.revision >= UINT32_MAX - 1 ||
                state->model.serial >= UINT32_MAX - 1) {
                state->error = ESP_ERR_INVALID_STATE;
                return;
            }
            djlink_ui_model_t previous = state->model;
            state->model.msc_confirming = state->model.confirming = false;
            state->model.screen = DJLINK_UI_USB;
            state->model.generation++;
            state->model.revision++;
            state->model.loaded = state->model.selected = DJLINK_UI_NO_TRACK;
            if (!submit(state, DJLINK_UI_WORK_MSC, 0, 0)) {
                uint32_t serial = state->model.serial;
                state->model = previous;
                state->model.serial = serial;
                state->model.confirming = state->model.msc_confirming = false;
                state->model.revision++;
            } else {
                state->cue_position = state->cue_contact = 0;
                state->cue_retry = false;
                state->preview_valid = false;
                state->jog = (djlink_ui_jog_owner_t){0};
                djlink_gui_loader_cue_contact(loader, 0);
                atomic_store(&desired_cue, 0);
                atomic_store(&desired_jog, 0);
                atomic_store(&seek_point, 0);
                atomic_store(&seek_freeze, 0);
            }
        } else if (action == DJLINK_UI_CANCEL || action == DJLINK_UI_RETURN_DECK) {
            state->model.msc_confirming = state->model.confirming = false;
            state->model.revision++;
            if (action == DJLINK_UI_RETURN_DECK) djlink_ui_navigate(&state->model, DJLINK_UI_DECK);
        }
        return;
    }
    bool scratch_boundary = state->audio.scratching || (state->busy &&
        (state->pending.operation == DJLINK_UI_WORK_JOG_BEGIN || state->pending.operation == DJLINK_UI_WORK_JOG_END));
    if (scratch_boundary) {
        if (action == DJLINK_UI_SEEK) atomic_store(&seek_freeze, 0);
        return;
    }
    if (state->cue_contact) {
        if (action == DJLINK_UI_PLAY && !state->cue_retry)
            atomic_store_explicit(&cue_play_contact, state->cue_contact, memory_order_release);
        return;
    }
    if (action == DJLINK_UI_ZOOM_OUT || (action == DJLINK_UI_ZOOM_IN && state->audio.preview_zoomable))
        state->error = ESP_OK;
    switch (action) {
    case DJLINK_UI_OPEN_BROWSER: djlink_ui_navigate(&state->model, DJLINK_UI_BROWSER); break;
    case DJLINK_UI_TOGGLE_CUE_EDIT:
        if (state->model.screen == DJLINK_UI_CUES && !state->busy) {
            state->model.cue_edit = !state->model.cue_edit;
            state->model.revision++;
        }
        break;
    case DJLINK_UI_RETURN_DECK: djlink_ui_navigate(&state->model, DJLINK_UI_DECK); break;
    case DJLINK_UI_OPEN_CUES: djlink_ui_navigate(&state->model, DJLINK_UI_CUES); break;
    case DJLINK_UI_SELECT: if (value >= 0) browser_select(&state->model, (uint32_t)value); break;
    case DJLINK_UI_SCROLL: djlink_ui_scroll(&state->model, value); break;
    case DJLINK_UI_CATEGORY: djlink_ui_category(&state->model, (djlink_ui_category_t)value); break;
    case DJLINK_UI_SETTINGS_PAGE:
        if (state->model.screen == DJLINK_UI_BROWSER && state->model.category == DJLINK_UI_SETTINGS && !state->model.confirming) {
            if (value < 0 || value > 2) break;
            state->model.settings_page = (unsigned)value;
            state->model.settings_scroll = 0;
            state->model.revision++;
        }
        break;
    case DJLINK_UI_SETTINGS_SCROLL:
        if (state->model.screen == DJLINK_UI_BROWSER && state->model.category == DJLINK_UI_SETTINGS && state->model.settings_page == 1) {
            int64_t next = (int64_t)state->model.settings_scroll + value;
            state->model.settings_scroll = next < 0 ? 0 : next > 128 ? 128 : (unsigned)next;
        }
        break;
    case DJLINK_UI_CANCEL: djlink_ui_confirm(&state->model, false, NULL); break;
    default:
        if (state->busy) {
            if (hotcue_committed(state) && action == DJLINK_UI_PAD && !state->model.cue_edit &&
                value == (int)state->pending.argument && !state->pending.quantize_divisor &&
                !input->quantize_divisor && !djlink_settings_get().quantize) {
                state->error = djlink_audio_output_hotcue_repeat((unsigned)value);
                if (state->error == ESP_OK) state->hotcue_repeat_requests++;
                else state->hotcue_rejected++;
                ESP_LOGI("djlink_hotcue", "hotcue_repeat,v1,slot=%u,result=%s", (unsigned)value + 1, esp_err_to_name(state->error));
                break;
            }
            if (state->pending.operation == DJLINK_UI_WORK_CUE_GO && action == DJLINK_UI_PAD) state->hotcue_rejected++;
            state->error = ESP_ERR_INVALID_STATE;
            break;
        }
        if (action == DJLINK_UI_LOAD || action == DJLINK_UI_CONFIRM) {
            djlink_ui_load_t request;
            bool ready = action == DJLINK_UI_LOAD ? djlink_ui_load(&state->model,
                state->audio.ready && !state->audio.paused, &request) : djlink_ui_confirm(&state->model, true, &request);
            if (ready) submit(state, DJLINK_UI_WORK_LOAD, 0, 0);
        } else if ((action == DJLINK_UI_ZOOM_IN || action == DJLINK_UI_ZOOM_OUT) && value >= 0 && value <= 10000 &&
            state->model.screen != DJLINK_UI_BROWSER) {
            if (!state->audio.preview_zoomable && action == DJLINK_UI_ZOOM_IN) state->error = ESP_ERR_NOT_SUPPORTED;
            else if (djlink_ui_wave_mode(&state->model, action == DJLINK_UI_ZOOM_IN,
                state->audio.position_frames, state->audio.duration_frames)) {
                state->preview_valid = false;
                state->epoch++;
            }
        } else if (action == DJLINK_UI_BEAT_JUMP && (value==-1 || value==1) && state->model.wave_scroll &&
            state->model.screen != DJLINK_UI_BROWSER && state->audio.ready && state->audio.duration_frames) {
            submit(state,DJLINK_UI_WORK_BEAT_JUMP,value>0?1u:0u,0);
        } else if (action == DJLINK_UI_SEEK && value >= 0 && value <= 10000 &&
            state->model.screen != DJLINK_UI_BROWSER && state->audio.ready && state->audio.duration_frames) {
            unsigned target = (unsigned)((uint64_t)(unsigned)value * (state->audio.duration_frames - 1) / 10000);
            submit(state, DJLINK_UI_WORK_SEEK, target, 0);
        } else if ((action == DJLINK_UI_QUANTIZE || action == DJLINK_UI_SNAP) && state->model.screen == DJLINK_UI_BROWSER && state->model.category == DJLINK_UI_SETTINGS &&
            state->model.settings_page == 1 && (value == 0 || value == 1 || value == 2 || value == 4 || value == 8 || value == 16 || value == 32)) {
            djlink_settings_t settings = djlink_settings_get();
            bool selected = action == DJLINK_UI_SNAP ? settings.snap : settings.quantize;
            bool enabled = value == 32 ? true : value == 16 ? false : value ? selected : !selected;
            unsigned divisor = value > 0 && value <= 8 ? (unsigned)value : action == DJLINK_UI_SNAP ? settings.snap_divisor : settings.quantize_divisor;
            submit(state, action == DJLINK_UI_SNAP ? DJLINK_UI_WORK_SNAP : DJLINK_UI_WORK_QUANTIZE, divisor | (enabled ? 128u : 0), 0);
        } else if (action == DJLINK_UI_MSC && state->model.screen == DJLINK_UI_BROWSER && state->model.category == DJLINK_UI_SETTINGS) {
            state->model.confirming = state->model.msc_confirming = true;
            state->model.revision++;
        } else if ((action == DJLINK_UI_VOLUME || action == DJLINK_UI_BRIGHTNESS || action == DJLINK_UI_SAVE_SETTINGS) &&
            state->model.screen == DJLINK_UI_BROWSER && state->model.category == DJLINK_UI_SETTINGS &&
            (action == DJLINK_UI_SAVE_SETTINGS ? value == 0 : value == -10 || value == 10)) {
            djlink_settings_t settings = djlink_settings_get();
            int next = (int)(action == DJLINK_UI_VOLUME ? settings.volume : settings.brightness) + value;
            int minimum = action == DJLINK_UI_VOLUME ? 0 : 10;
            if (next < minimum) next = minimum;
            if (next > 100) next = 100;
            submit(state, action == DJLINK_UI_VOLUME ? DJLINK_UI_WORK_VOLUME :
                action == DJLINK_UI_BRIGHTNESS ? DJLINK_UI_WORK_BRIGHTNESS : DJLINK_UI_WORK_SAVE_SETTINGS,
                action == DJLINK_UI_SAVE_SETTINGS ? 0 : (unsigned)next, 0);
        } else if (action == DJLINK_UI_OUTPUT && state->model.screen == DJLINK_UI_BROWSER &&
            state->model.category == DJLINK_UI_SETTINGS && (value == 1 || value == 2)) {
            submit(state, DJLINK_UI_WORK_OUTPUT, (unsigned)value, 0);
        } else if (action == DJLINK_UI_SYNC && state->model.screen==DJLINK_UI_DECK) {
            if (state->sync_token==UINT32_MAX) {state->sync_requested=false;state->error=ESP_ERR_INVALID_STATE;}
            else {state->sync_requested=!state->sync_requested;state->sync_token++;}
            if(state->sync_requested) djlink_gui_loader_sync_intent(loader,state->sync_token);
            if (!state->sync_requested && state->sync_base_rate_ppm) {
                djlink_audio_output_set_stream_rate_ppm(state->sync_base_rate_ppm);state->sync_base_rate_ppm=0;
            }
        } else if (action == DJLINK_UI_RATE) {
            bool was_following=state->sync_requested && state->link.sync!=DJLINK_UI_SYNC_MASTER;
            state->sync_requested=false;
            if(was_following && state->sync_token!=UINT32_MAX) state->sync_token++;
            state->sync_base_rate_ppm=0;
            state->error = value<(int)DJLINK_MANUAL_RATE_MIN || value>(int)DJLINK_MANUAL_RATE_MAX ? ESP_ERR_INVALID_ARG :
                djlink_audio_output_set_stream_rate((unsigned)value);
        } else if (action == DJLINK_UI_CUE && state->model.screen == DJLINK_UI_DECK &&
            state->audio.ready && !state->audio.fault && state->audio.duration_frames) {
            state->error = ESP_OK;
            if (state->audio.position_frames >= state->audio.duration_frames || state->cue_position >= state->audio.duration_frames) {
                state->error = ESP_ERR_INVALID_STATE;
            } else if (!state->audio.paused) {
                submit(state, DJLINK_UI_WORK_NORMAL_RETURN, state->cue_position, 0);
            } else if (state->audio.position_frames != state->cue_position) {
                state->cue_position = state->audio.position_frames;
            } else if (input->contact && atomic_load_explicit(&desired_cue, memory_order_acquire) == input->contact &&
                (uint32_t)((uint32_t)(esp_timer_get_time() / 1000) - atomic_load(&cue_updated_ms)) <= 80) {
                if (submit(state, DJLINK_UI_WORK_NORMAL_PREVIEW, input->contact, 0)) {
                    state->cue_contact = input->contact;
                    state->cue_retry = false;
                }
            }
        } else if (action == DJLINK_UI_PLAY && state->audio.ready) {
            submit(state, DJLINK_UI_WORK_PAUSE, !state->audio.paused, 0);
        } else if ((action == DJLINK_UI_PAD || action == DJLINK_UI_PAD_EDIT) && value >= 0 && value < 6 &&
            state->model.screen == DJLINK_UI_CUES && state->audio.ready) {
            bool occupied = (state->audio.hotcue_mask & (1U << value)) != 0;
            if (action == DJLINK_UI_PAD && !state->model.cue_edit) {
                if (occupied) submit_at(state, DJLINK_UI_WORK_CUE_GO, (unsigned)value, 0,
                    input->position, input->position_valid ? input->quantize_divisor : 0, input->touch_ms);
                else if (input->position_valid) submit_at(state, DJLINK_UI_WORK_CUE_SET, (unsigned)value, 0,
                    input->position, input->snap_divisor, input->touch_ms);
                else state->error = ESP_ERR_INVALID_STATE;
            }
            else if (action == DJLINK_UI_PAD_EDIT && state->model.cue_edit && occupied)
                submit(state, DJLINK_UI_WORK_CUE_CLEAR, (unsigned)value, 0);
        } else if (action == DJLINK_UI_JOG_BEGIN && input->contact &&
            atomic_load_explicit(&desired_jog, memory_order_acquire) == input->contact &&
            (uint32_t)((uint32_t)(esp_timer_get_time() / 1000) - atomic_load(&jog_updated_ms)) <= 80 && state->audio.ready) {
            submit(state, DJLINK_UI_WORK_JOG_BEGIN, 0, input->contact);
        } else state->error = ESP_ERR_NOT_SUPPORTED;
        break;
    }
    if (action == DJLINK_UI_SEEK && !(state->busy && state->pending.operation == DJLINK_UI_WORK_SEEK))
        atomic_store(&seek_freeze, 0);
}

void djlink_gui_runtime_control(void)
{
    /* One control owner; keep its boot-lifetime state off the task stack. */
    static control_state_t state;
    memset(&state,0,sizeof(state));
    state.epoch=1;
    djlink_audio_output_window_status(&state.audio, 0, 10000, DJLINK_UI_WAVE_DECK_WIDTH);
    djlink_ui_init(&state.model, (uint32_t)djlink_storage_mp3_count(), state.audio.ready ? 0 : DJLINK_UI_NO_TRACK);
    state.model.playlist_total = (uint32_t)djlink_storage_playlist_count(0);
    uint32_t initial_source,initial_request;
    if(state.model.loaded!=DJLINK_UI_NO_TRACK && djlink_audio_output_sync_source(&initial_source,&initial_request))
        (void)djlink_audio_output_sync_bind(initial_source,initial_request,state.model.generation);
    if (atomic_load(&requested_mock) == 4) state.model.screen = DJLINK_UI_USB;
    else if(!atomic_load(&requested_mock) && !djlink_storage_library_ready()) {
        state.model.screen=DJLINK_UI_LIBRARY;state.library_start=true;state.library_phase=1;
    }
    publish(&state);
    uint64_t next_publish_q3 = (uint64_t)esp_timer_get_time() * 3 + DJLINK_UI_REFRESH_Q3_US;
    uint32_t last_log = 0;
#ifdef CONFIG_DJLINK_LOAD_DIAGNOSTICS
    djlink_ui_load_t load_ready_request={0};
    bool load_ready_pending=false;
#endif
    for (;;) {
        bool changed = false;
        if(state.library_start && atomic_load(&library_visible) && !state.busy) {
            state.library_start=false;submit(&state,DJLINK_UI_WORK_PREPARE,0,0);changed=true;
        }
        djlink_ui_result_t result;
        if (djlink_gui_loader_poll(loader, &result) && state.busy && djlink_ui_request_equal(result.request, state.pending)) {
            bool source_result_accepted=true;
            if (result.request.operation == DJLINK_UI_WORK_SEEK) atomic_store(&seek_freeze, 0);
            if (result.request.operation == DJLINK_UI_WORK_LOAD) {
                source_result_accepted=djlink_ui_complete(&state.model, result.request, result.error == ESP_OK);
                if (result.error == ESP_OK) state.cue_position = 0;
#ifdef CONFIG_DJLINK_LOAD_DIAGNOSTICS
                load_ready_request=result.request;load_ready_pending=result.error==ESP_OK;
                ESP_LOGI("djlink_load","load_ui,v1,id=%lu,generation=%lu,result=%d,submit_to_control_ms=%lu",
                    (unsigned long)result.request.id,(unsigned long)result.request.generation,result.error,
                    (unsigned long)((uint32_t)(esp_timer_get_time()/1000)-result.request.touch_ms));
#endif
            }
            if (result.request.operation == DJLINK_UI_WORK_NORMAL_PREVIEW && result.error != ESP_OK)
                state.cue_contact = 0;
            if (result.request.operation == DJLINK_UI_WORK_NORMAL_RETURN && state.cue_contact) {
                if (result.error == ESP_OK) { state.cue_contact = 0; state.cue_retry = false; }
                else { state.cue_retry = true; state.cue_retry_ms = (uint32_t)(esp_timer_get_time() / 1000) + 500; }
            }
            if (state.pending.operation == DJLINK_UI_WORK_CUE_GO)
                ESP_LOGI("djlink_hotcue", "hotcue_ui,v1,phase=done,slot=%u,commit_seen=%u,metadata_misses=%u,rejected=%u,repeat_requests=%u,go_commits=%u,repeat_commits_total=%u",
                    state.pending.argument + 1, state.hotcue_seen, state.hotcue_metadata_misses, state.hotcue_rejected,
                    state.hotcue_repeat_requests, djlink_audio_output_hotcue_commits() - state.hotcue_baseline,
                    djlink_audio_output_hotcue_repeat_commits());
            state.busy = false;
            if(result.request.operation==DJLINK_UI_WORK_PREPARE || result.request.operation==DJLINK_UI_WORK_USB_EXIT) {
                state.library_phase=result.error?5:4;
                if(!result.error) {
                    state.model.screen=DJLINK_UI_DECK;state.model.loaded=djlink_storage_mp3_count()?0:DJLINK_UI_NO_TRACK;
                    state.model.generation++;state.model.revision++;
                }
            }
            if(state.library_usb) {
                state.library_usb=false;state.library_media=false;state.model.screen=DJLINK_UI_USB;
                submit(&state,DJLINK_UI_WORK_MSC,0,0);
            }
            if (result.request.operation == DJLINK_UI_WORK_CUE_GO && result.error != ESP_OK) state.repeat_slot_plus_one = 0;
            state.error = result.error;
            state.epoch++;
            if (result.request.operation == DJLINK_UI_WORK_USB_EXIT && result.media_ready && result.error==ESP_OK && !state.busy) {
                atomic_store(&requested_mock, 0);
                uint32_t generation = state.model.generation, revision = state.model.revision, serial = state.model.serial;
                djlink_audio_output_stream_status(&state.audio);
                djlink_ui_init(&state.model, (uint32_t)djlink_storage_mp3_count(),
                    state.audio.ready ? 0 : DJLINK_UI_NO_TRACK);
                state.model.generation = generation + 1;
                state.model.revision = revision + 1;
                state.model.serial = serial;
                state.model.playlist_total = (uint32_t)djlink_storage_playlist_count(0);
                state.cue_position = 0;
                state.preview_valid = false;
                state.beatgrid = (djlink_audio_grid_t){0};
            }
            if(source_result_accepted && result.error==ESP_OK && result.sync_source_epoch &&
               (result.request.operation==DJLINK_UI_WORK_LOAD || result.request.operation==DJLINK_UI_WORK_PREPARE ||
                result.request.operation==DJLINK_UI_WORK_USB_EXIT))
                (void)djlink_audio_output_sync_bind(result.sync_source_epoch,result.sync_request_id,state.model.generation);
            if (result.request.operation == DJLINK_UI_WORK_JOG_END && result.error == ESP_OK)
                state.jog = (djlink_ui_jog_owner_t){0};
            changed = true;
        }
        if(!state.busy && state.model.screen!=DJLINK_UI_LIBRARY && state.model.screen!=DJLINK_UI_USB &&
           !state.mock_scene && djlink_storage_library_managed() && !djlink_storage_library_ready()) {
            state.model.screen=DJLINK_UI_LIBRARY;state.model.confirming=state.model.msc_confirming=state.model.loading=false;
            state.library_phase=5;state.library_media=false;
            state.error=ESP_ERR_INVALID_STATE;state.epoch++;changed=true;
        }
        djlink_audio_output_window_status(&state.audio, state.model.wave_start, state.model.wave_end, djlink_ui_wave_width(&state.model));
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
#ifdef CONFIG_DJLINK_LOAD_DIAGNOSTICS
        if(load_ready_pending) {
            uint32_t ready_ms=djlink_load_diag_pcm_ready_ms();
            const char *event=NULL;
            if(state.busy || state.audio.fault || state.model.screen==DJLINK_UI_USB) event="interrupted";
            else if(ready_ms) event="source_block_ready";
            else if((uint32_t)(now-load_ready_request.touch_ms)>60000) event="timeout";
            if(event) {
                ESP_LOGI("djlink_load","load_ready,v1,id=%lu,generation=%lu,event=%s,submit_to_ready_ms=%lu",
                    (unsigned long)load_ready_request.id,(unsigned long)load_ready_request.generation,event,
                    (unsigned long)(ready_ms ? ready_ms-load_ready_request.touch_ms : 0));
                load_ready_pending=false;
            }
        }
#endif
        uint32_t wanted = atomic_load_explicit(&desired_jog, memory_order_acquire);
        uint32_t updated = atomic_load(&jog_updated_ms);
        if (state.audio.scratching) {
            int speed = state.jog.contact && wanted == state.jog.contact && (uint32_t)(now - updated) <= 80 ? atomic_load(&jog_speed) : 0;
            (void)djlink_audio_output_scratch_speed(speed);
        }
        if (djlink_ui_jog_release_work(&state.jog, wanted, updated, now, state.audio.scratching, state.busy) == DJLINK_UI_WORK_JOG_END) {
            submit(&state, DJLINK_UI_WORK_JOG_END, 0, 0);
            changed = true;
        }
        // A failed return can invalidate the decoder. Keep Pause, but allow LOAD recovery.
        if (state.cue_contact && !state.busy && state.cue_retry &&
            state.pending.operation == DJLINK_UI_WORK_NORMAL_RETURN && (!state.audio.ready || state.audio.fault)) {
            state.cue_contact = 0;
            state.cue_retry = false;
            changed = true;
        }
        if (state.cue_contact) {
            // Read release before PLAY so a chord published before release remains visible.
            bool released = atomic_load_explicit(&desired_cue, memory_order_acquire) != state.cue_contact ||
                (int32_t)(now - atomic_load(&cue_updated_ms)) > 80;
            bool promoted = !state.cue_retry && atomic_load_explicit(&cue_play_contact, memory_order_acquire) == state.cue_contact;
            if (released && !promoted && !state.cue_retry) {
                state.cue_retry = true;
                state.cue_retry_ms = now;
                djlink_gui_loader_cue_contact(loader, 0);
            }
            if (!state.busy) {
                if (promoted) {
                    state.cue_contact = 0;
                    /* Preserve playback, but report the independent PLAY
                     * promotion through the loader's operation producer. */
                    submit(&state,DJLINK_UI_WORK_PAUSE,0,0);changed = true;
                }
                else if (state.cue_retry && (int32_t)(now - state.cue_retry_ms) >= 0) {
                    submit(&state, DJLINK_UI_WORK_NORMAL_RETURN, state.cue_position, 0);
                    changed = true;
                }
            }
        }
        unsigned requested = atomic_load(&requested_mock);
        if (requested && requested != 4 && state.model.screen != DJLINK_UI_USB && !state.busy && !state.cue_contact && !state.audio.scratching && state.mock_scene != requested) {
            state.mock_scene = requested;
            state.epoch++;
            changed = true;
        }
        if (atomic_exchange(&requested_usb_exit, false) && state.model.screen == DJLINK_UI_USB && !state.busy)
            leave_usb(&state);
        djlink_ui_input_t input;
        unsigned wait_ms = changed ? 0 : djlink_ui_refresh_wait_ms((uint64_t)esp_timer_get_time() * 3, next_publish_q3);
        TickType_t wait_ticks = pdMS_TO_TICKS(wait_ms);
        // Yield at least one tick when idle, including overruns and sub-tick remainders.
        if (!changed && !wait_ticks) wait_ticks = 1;
        if (xQueueReceive(inputs, &input, wait_ticks) == pdTRUE) {
            process(&state, &input);
            changed = true;
        }
        uint64_t now_q3 = (uint64_t)esp_timer_get_time() * 3;
        now = (uint32_t)(now_q3 / 3000);
        if (changed || now_q3 >= next_publish_q3) {
            unsigned previous_start = state.model.wave_start, previous_end = state.model.wave_end;
            bool followed = (!state.busy || hotcue_committed(&state)) && !atomic_load(&seek_freeze) && state.audio.ready && state.model.screen != DJLINK_UI_BROWSER &&
                djlink_ui_follow_head(&state.model, state.audio.position_frames, state.audio.duration_frames);
            djlink_audio_output_window_status(&state.audio, state.model.wave_start, state.model.wave_end, djlink_ui_wave_width(&state.model));
            if (followed && !state.audio.preview_checked) {
                state.model.wave_start = previous_start;
                state.model.wave_end = previous_end;
            }
            publish(&state);
            next_publish_q3 = djlink_ui_refresh_next(now_q3, next_publish_q3);
        }
        if ((uint32_t)(now - last_log) >= 5000) {
            ESP_LOGI("djlink_gui", "ui_stats,v1,screen=%u,category=%u,loaded=%lu,selected=%lu,generation=%lu,busy=%u,drops=%u,control_stack_free=%u,loader_stack_free=%u",
                (unsigned)state.model.screen, (unsigned)state.model.category, (unsigned long)state.model.loaded,
                (unsigned long)state.model.selected, (unsigned long)state.model.generation, state.busy,
                (unsigned)atomic_load(&drops), (unsigned)uxTaskGetStackHighWaterMark(NULL), djlink_gui_loader_stack_free(loader));
            last_log = now;
        }
    }
}
