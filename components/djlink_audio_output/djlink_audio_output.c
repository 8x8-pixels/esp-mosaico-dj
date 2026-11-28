#include "djlink_load_diag.h"
#include "djlink_audio_pcm_prefetch.h"
#include "djlink_audio_pcm_trace.h"
#include "djlink_audio_beat_jump.h"
#include "djlink_audio_pcm_supply_mp3.h"
#include "djlink_rate.h"
#include <fcntl.h>
#include <inttypes.h>
#include <stdatomic.h>
#include "djlink_audio_gain.h"
#include "djlink_audio_anchor.h"
#include "djlink_audio_go_timing.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "djlink_audio_timeline.h"
#include "djlink_audio_wav.h"
#include "djlink_audio_output.h"
#include "djlink_audio_operation.h"
#include "djlink_audio_onboard.h"
#include "djlink_audio_mono.h"
#include "djlink_audio_picola_stream.h"
#include "djlink_audio_phase_resources.h"
#include "djlink_audio_phase_block.h"
#include "djlink_audio_picola_pie.h"
#include "djlink_audio_mp3.h"
#include "djlink_audio_seek.h"
#include "djlink_audio_hotcue.h"
#include "djlink_transport.h"
#include "esp_check.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_psram.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#define AUDIO_SAMPLE_RATE 48000
#define AUDIO_DMA_FRAMES 256
#define AUDIO_DMA_DESCRIPTORS 4
#define AUDIO_WRITE_TIMEOUT_MS 20
#define AUDIO_PA_GPIO GPIO_NUM_45
#define AUDIO_H1_DETECT_GPIO GPIO_NUM_10
#define AUDIO_H2_DETECT_GPIO GPIO_NUM_12
#define STREAM_RING_FRAMES 16384
#define STREAM_READ_FRAMES 2048
#define STREAM_MAX_BLOCK_ALIGN 6

typedef struct {
    const char *name;
    gpio_num_t mclk;
    gpio_num_t bclk;
    gpio_num_t ws;
    gpio_num_t data;
} audio_route_t;

static const audio_route_t onboard_route = {
    .name = "onboard", .mclk = GPIO_NUM_54, .bclk = GPIO_NUM_37,
    .ws = GPIO_NUM_49, .data = GPIO_NUM_52,
};
static const audio_route_t h1_route = {
    .name = "h1", .mclk = I2S_GPIO_UNUSED, .bclk = GPIO_NUM_46,
    .ws = GPIO_NUM_47, .data = GPIO_NUM_11,
};
static const audio_route_t h2_route = {
    .name = "h2", .mclk = I2S_GPIO_UNUSED, .bclk = GPIO_NUM_53,
    .ws = GPIO_NUM_48, .data = GPIO_NUM_13,
};

static const char *tag = "djlink_audio";
static i2s_chan_handle_t tx_channel;
static TaskHandle_t audio_task_handle;
static TaskHandle_t route_monitor_handle;
static atomic_bool output_park, output_parked;
static atomic_uint output_backend, output_requested = 2;
static atomic_uint output_volume = 100;

esp_err_t djlink_audio_output_set_volume(unsigned percent)
{
    if (percent > 100) return ESP_ERR_INVALID_ARG;
    atomic_store(&output_volume, percent);
    return ESP_OK;
}
static atomic_bool route_start_pending;
static atomic_uint blocks, write_errors, short_writes, notify_timeouts, max_write_us, transitions, resyncs;
/* Audio task is the sole writer; monitor reads cumulative diagnostics only.
 * Counters/totals wrap u32, maxima never reset. No new timer or UART in audio. */
_Static_assert(ATOMIC_INT_LOCK_FREE==2,"Audio work counters require lock-free atomics");
static atomic_uint work_calls,work_total_us,work_max_us,work_over;
static atomic_uint steady_calls,steady_total_us,steady_max_us,steady_over;
static atomic_uint status_lock_misses;
static atomic_uint write_calls_diag,write_total_us_diag,write_max_us_diag;
static void note_render(atomic_uint *calls,atomic_uint *total,atomic_uint *maximum,
    atomic_uint *over,unsigned us)
{
    atomic_fetch_add(calls,1);atomic_fetch_add(total,us);
    if(us>atomic_load(maximum)) atomic_store(maximum,us);
    if((uint64_t)us*AUDIO_SAMPLE_RATE>(uint64_t)AUDIO_DMA_FRAMES*1000000) atomic_fetch_add(over,1);
}
static djlink_audio_wav_t track;
static const audio_route_t *audio_route;

// NAND stream: reader task is the only producer, audio task the only consumer.
static bool stream_mode;
static int stream_fd = -1;
static djlink_audio_wav_stream_t stream_format;
static int16_t *stream_ring;
static unsigned stream_ring_frames = STREAM_RING_FRAMES;
static djlink_audio_mp3_t *stream_mp3;
static uint8_t stream_io[STREAM_READ_FRAMES * STREAM_MAX_BLOCK_ALIGN];
static atomic_uint stream_written_frames, stream_read_frames;
static atomic_bool stream_started;
static TaskHandle_t stream_reader_handle;
static atomic_bool stream_reader_enabled;
static atomic_uint underrun_frames, ring_min_frames, read_max_us, read_bytes, stream_loops, read_errors;
static djlink_audio_picola_stream_t *stream_picola;
static djlink_audio_picola_pie_workspace_t *stream_pie;
/* Single audio writer, monitor only reads. Diagnostic sums wrap modulo u32. */
static atomic_uint picola_search_calls,picola_search_total_us,picola_search_max_us;
static size_t measured_period_search(const int16_t *input,unsigned low,unsigned high,void *context)
{
    uint64_t start=(uint64_t)esp_timer_get_time();
    size_t period=djlink_audio_picola_search_quick(input,low,high,context);
    uint64_t elapsed=(uint64_t)esp_timer_get_time()-start;
    uint32_t us=elapsed>UINT32_MAX?UINT32_MAX:(uint32_t)elapsed;
    atomic_fetch_add(&picola_search_calls,1);atomic_fetch_add(&picola_search_total_us,us);
    if(us>atomic_load(&picola_search_max_us)) atomic_store(&picola_search_max_us,us);
    return period;
}

static int16_t stream_stereo[AUDIO_DMA_FRAMES * 2];
static atomic_uint stream_rate_request = 1000, stream_rate_active = 1000;
static atomic_uint stream_rate_request_ppm = DJLINK_RATE_UNITY_PPM, stream_rate_active_ppm = DJLINK_RATE_UNITY_PPM;
static atomic_uint picola_errors, render_max_us;
static atomic_bool picola_ready, picola_fault;
static atomic_bool stream_source_fault;
static atomic_bool stream_paused, stream_pause_ack, stream_reset;
static atomic_bool stream_reader_stop, stream_mp3_ready;
static SemaphoreHandle_t stream_lifecycle_mutex, stream_reader_stopped, pcm_control_mutex;
/* Control/lifecycle lock order: control then lifecycle. Worker borrows stable
 * metadata until its drain ACK; it never holds this lock while decoding. */
static void control_lifecycle_take(void)
{
    xSemaphoreTake(pcm_control_mutex,portMAX_DELAY);
    xSemaphoreTake(stream_lifecycle_mutex,portMAX_DELAY);
}
static void control_lifecycle_give(void)
{
    xSemaphoreGive(stream_lifecycle_mutex);xSemaphoreGive(pcm_control_mutex);
}
static char stream_mp3_path[256];
static atomic_uint stream_position, stream_duration, stream_origin;
static uint64_t stream_position_milli;
static portMUX_TYPE stream_anchor_lock = portMUX_INITIALIZER_UNLOCKED;
static djlink_operation_stream_t operation_stream;
static atomic_uint operation_reset_request;
static djlink_audio_anchor_store_t stream_anchor;
static djlink_rate_observation_t stream_rate_observation;
static djlink_audio_phase_block_t pcm_block;
static djlink_audio_rate_block_t pcm_rate_block;
static djlink_rate_observation_t pcm_rate_observation; /* Audio owner, shadow END point. */
static djlink_audio_local_history_t pcm_local_history;
static void sync_invalidate_locked(void);
static void sync_publish_locked(uint64_t epoch);
static bool stream_anchor_moving; // audio task only, reset at each render block

static void invalidate_stream_anchor(void)
{
    portENTER_CRITICAL(&stream_anchor_lock);
    djlink_audio_anchor_invalidate(&stream_anchor);
    stream_rate_observation.valid=stream_rate_observation.phase_valid=false;
    sync_invalidate_locked();
    portEXIT_CRITICAL(&stream_anchor_lock);
}

static uint64_t stream_anchor_epoch(void)
{
    portENTER_CRITICAL(&stream_anchor_lock);
    uint64_t epoch = stream_anchor.epoch;
    portEXIT_CRITICAL(&stream_anchor_lock);
    return epoch;
}

static void publish_stream_anchor(uint64_t epoch)
{
    static uint64_t history_epoch;
    if(history_epoch!=epoch) {
        pcm_local_history.point.valid=false;
        (void)djlink_audio_history_append(&pcm_rate_block,&pcm_rate_observation,&pcm_local_history);
        history_epoch=epoch;
    }
    djlink_audio_anchor_t value = {
        .position_frames = (uint32_t)(pcm_block.source_micro/1000000),
        .fraction_q16 = (uint32_t)((pcm_block.source_micro%1000000)*65536/1000000),
        .rate_ppm = pcm_block.rate_ppm,.local_us = pcm_block.reference_us,
        .valid = pcm_block.valid && atomic_load(&stream_mp3_ready) && !atomic_load(&stream_source_fault) && !atomic_load(&picola_fault),
        .moving = pcm_block.valid && !pcm_block.paused,
        .transport_epoch = pcm_block.transport_epoch,.source_epoch=pcm_block.source_epoch,.output_frame=pcm_block.output_frame,
    };
    portENTER_CRITICAL(&stream_anchor_lock);
    (void)djlink_audio_anchor_publish(&stream_anchor, epoch, value);
    if(epoch==stream_anchor.epoch) {
        stream_rate_observation=pcm_rate_observation;
        sync_publish_locked(epoch);
        if(!atomic_load(&stream_mp3_ready) || atomic_load(&stream_source_fault) || atomic_load(&picola_fault))
            stream_rate_observation.valid=stream_rate_observation.phase_valid=false;
    }
    portEXIT_CRITICAL(&stream_anchor_lock);
}

static djlink_audio_anchor_t read_stream_anchor(void)
{
    portENTER_CRITICAL(&stream_anchor_lock);
    djlink_audio_anchor_t value = stream_anchor.value;
    portEXIT_CRITICAL(&stream_anchor_lock);
    return value;
}
static atomic_bool stream_reader_notify;
// Worker writes fields before release ARM; audio commits and releases ACK.
static atomic_uint hotcue_command; // 0 idle, 1 armed, 2 committed, 3 failed
static atomic_uint hotcue_commits;
static atomic_uint hotcue_repeat_commits;
uint32_t djlink_audio_output_hotcue_repeat_commits(void) { return atomic_load(&hotcue_repeat_commits); }
static djlink_audio_hotcue_repeat_t hotcue_repeat;
static unsigned hotcue_slot;
static bool hotcue_repeat_allowed;


uint32_t djlink_audio_output_hotcue_commits(void) { return atomic_load(&hotcue_commits); }
static uint32_t hotcue_trigger,hotcue_origin;
static uint32_t hotcue_audio_target,hotcue_audio_slot;
static bool hotcue_waiting,hotcue_audio_repeat,hotcue_audio_is_repeat;
static bool hotcue_scheduled;
static atomic_uint hotcue_mask,hotcue_revision,hotcue_ready_mask,hotcue_ready_revision;
static atomic_uint hotcue_positions[DJLINK_AUDIO_HOTCUE_SLOTS];
static atomic_bool hotcue_pending;
/* MP3: one audio cache owner, one worker codec owner, fixed3MiB pool. */
static djlink_audio_pcm_cached_engine_t pcm_engine;
static djlink_audio_phase_resources_t pcm_phase_resources;
static void *pcm_phase_alloc(void *ctx,size_t size)
{(void)ctx;return heap_caps_malloc(size,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);}
static void pcm_phase_free(void *ctx,void *p)
{(void)ctx;heap_caps_free(p);}
static djlink_audio_pcm_cache_t pcm_cache;
static djlink_audio_pcm_supply_t pcm_supply;
static djlink_audio_pcm_prefetch_t pcm_prefetch;
static djlink_audio_pcm_supply_mp3_t pcm_mp3_adapter;
static djlink_audio_pcm_source_ops_t pcm_source_ops;
static int16_t *pcm_buffers[3];
static atomic_bool pcm_enabled, pcm_suspended=true, pcm_source_live;
static atomic_uint pcm_generation, pcm_applied_id, pcm_outstanding;
static atomic_uint pcm_command_id;
static uint32_t  pcm_audio_reply;
static atomic_bool pcm_quiesced;
static atomic_uint pcm_ready_pages,pcm_risk,pcm_hits,pcm_misses,pcm_codec_count;
static atomic_uint pcm_prepare_us,pcm_first_page_us,pcm_publication_us;
static atomic_uint pcm_target_wait_us;
static djlink_audio_pcm_trace_t pcm_trace;
static djlink_audio_beat_jump_t pcm_beat;
static atomic_uint pcm_prepare_count,pcm_cancel_count;
static uint32_t pcm_trace_called_us; /* Control publishes before command ARM; audio reads before applied ACK. */
static atomic_uint pcm_ahead_frames;
static uint32_t pcm_transport_seed=1; /* Quiescent lifecycle owner; never reset within this boot. */
#ifdef CONFIG_DJLINK_LOAD_DIAGNOSTICS
static atomic_uint load_pcm_ready_ms;
uint32_t djlink_load_diag_pcm_ready_ms(void) { return atomic_load(&load_pcm_ready_ms); }
#endif
static uint64_t pcm_wait_started; /* Audio only. */
static int64_t pcm_job_started,pcm_last_publication;
static bool reader_yield_required; /* Worker only; block after codec quantum, not token bookkeeping. */
_Static_assert(sizeof(pcm_cache)+sizeof(pcm_supply)+sizeof(pcm_engine)+sizeof(pcm_prefetch)+
    sizeof(pcm_mp3_adapter)+sizeof(pcm_source_ops)+sizeof(pcm_trace)+sizeof(pcm_beat)+512<=8192,"PCM native management and glue budget");
static atomic_bool scratch_active;
static atomic_int scratch_speed;
static unsigned stream_fade;
static bool pcm_initialize(uint32_t origin,uint32_t input,uint32_t duration);
static bool pcm_retire_quiescent(void);
static esp_err_t pcm_request_locked(unsigned type,uint32_t argument);
static int reader_supply_step(void);
static esp_err_t stop_reader_locked(void);

static void import_hotcues_locked(const char *path);

extern const uint8_t track_start[] asm("_binary_p4_track_wav_start");
extern const uint8_t track_end[] asm("_binary_p4_track_wav_end");

static IRAM_ATTR bool audio_sent(i2s_chan_handle_t handle, i2s_event_data_t *event, void *user_context)
{
    (void)handle;
    (void)event;
    (void)user_context;
    BaseType_t higher_priority_task_woken = pdFALSE;
    if (audio_task_handle != NULL) { vTaskNotifyGiveFromISR(audio_task_handle, &higher_priority_task_woken); }
    return higher_priority_task_woken == pdTRUE;
}

static djlink_audio_snapshot_t make_snapshot(const djlink_deck_app_view_t *view,
                                             const djlink_deck_snapshot_t *deck,
                                             uint64_t output_frame, uint64_t position_q32)
{
    return (djlink_audio_snapshot_t){.session = view->session, .generation = view->generation,
        .revision = deck->revision, .epoch = deck->epoch, .bpm_milli = deck->bpm_milli,
        .position_q32 = position_q32, .cue_q32 = deck->decks[0].cue_q32,
        .effective_output_frame = output_frame, .sample_clock_correction_ppb = 0,
        .playing = (deck->decks[0].bits & 1U) != 0, .synchronized = view->synchronized};
}

static int16_t track_sample(uint64_t source_q32, unsigned channel)
{
    uint32_t first_frame = (uint32_t)(source_q32 >> 32);
    uint32_t second_frame = first_frame + 1 == track.frame_count ? 0 : first_frame + 1;
    int16_t first, second;
    if (!djlink_audio_wav_sample(&track, first_frame, channel, &first) ||
        !djlink_audio_wav_sample(&track, second_frame, channel, &second)) { return 0; }
    return djlink_audio_linear_sample(first, second, (uint32_t)source_q32);
}

static void render_segment(int16_t *samples, unsigned first, unsigned count,
                           const djlink_audio_timeline_t *timeline, uint64_t output_frame)
{
    uint64_t position, source;
    if (!timeline->initialized || !timeline->snapshot.playing ||
        !djlink_audio_timeline_position(timeline, output_frame + first, &position, &source)) {
        for (unsigned frame = first; frame < first + count; ++frame) {
            samples[frame * 2] = 0;
            samples[frame * 2 + 1] = 0;
        }
        return;
    }
    uint64_t step_q32 = (uint64_t)timeline->snapshot.bpm_milli * DJLINK_AUDIO_Q32 /
                        timeline->config.native_bpm_milli;
    uint64_t loop_q32 = (uint64_t)track.frame_count * DJLINK_AUDIO_Q32;
    for (unsigned frame = first; frame < first + count; ++frame) {
        samples[frame * 2] = track_sample(source, 0);
        samples[frame * 2 + 1] = track_sample(source, 1);
        source = (source + step_q32) % loop_q32;
    }
}

static void render_stream_segment(int16_t *samples, unsigned frames)
{
    if (atomic_load(&stream_paused)) {
        stream_anchor_moving = false;
        atomic_store(&stream_pause_ack, true);
        memset(samples, 0, frames * 2 * sizeof(int16_t));
        return;
    }
    atomic_store(&stream_pause_ack, false);
    if (atomic_exchange(&stream_reset, false)) {
        (void)djlink_audio_picola_stream_set_rate_ppm(stream_picola, atomic_load(&stream_rate_request_ppm));
        djlink_audio_picola_stream_reset(stream_picola);
        stream_position_milli = (uint64_t)atomic_load(&stream_origin) * 1000;
    }
    unsigned read_frames = atomic_load(&stream_read_frames);
    unsigned available = atomic_load(&stream_written_frames) - read_frames;
    if (!atomic_load(&stream_started) && available >= STREAM_RING_FRAMES / 2) { atomic_store(&stream_started, true); }
    size_t count = 0;
    bool used_ring = false;
    if (atomic_load(&stream_started) && atomic_load(&picola_ready) && !atomic_load(&picola_fault) &&
        !atomic_load(&stream_source_fault)) {
        (void)djlink_audio_picola_stream_set_rate_ppm(stream_picola, atomic_load(&stream_rate_request_ppm));
        while (count < frames) {
            available = atomic_load(&stream_written_frames) - read_frames;
            unsigned start = read_frames % stream_ring_frames;
            unsigned contiguous = available < stream_ring_frames - start ? available : stream_ring_frames - start;
            const int16_t *input;
            input = contiguous ? stream_ring + start * 2 : NULL;
            djlink_audio_picola_stream_result_t result;
            if (!djlink_audio_picola_stream_process(stream_picola, input, contiguous,
                                                    stream_stereo + count * 2, frames - count, &result)) {
                atomic_fetch_add(&picola_errors, 1);
                atomic_store(&picola_fault, true);
                count = 0;
                break;
            }
            if(result.consumed) used_ring=true;
            read_frames+=(unsigned)result.consumed;atomic_store(&stream_read_frames,read_frames);
            count += result.produced;
            if (!result.consumed && !result.produced) break;
        }
        atomic_store(&stream_rate_active, stream_picola->rate);
        atomic_store(&stream_rate_active_ppm, stream_picola->rate_ppm);
        if (used_ring && count == frames) atomic_store(&hotcue_pending, false);
        if (count < frames) {
            atomic_fetch_add(&underrun_frames, (unsigned)(frames - count));
        }
        unsigned remaining = atomic_load(&stream_written_frames) - read_frames;
        unsigned minimum = atomic_load(&ring_min_frames);
        while (remaining < minimum &&
               !atomic_compare_exchange_weak(&ring_min_frames, &minimum, remaining)) {}
    }
    if (count < frames) stream_anchor_moving = false;
    memset(stream_stereo + count * 2, 0, (frames - count) * 2 * sizeof(int16_t));
    stream_position_milli = (uint64_t)atomic_load(&stream_origin) * 1000 + stream_picola->source_milli;
    unsigned duration = atomic_load(&stream_duration);
    atomic_store(&stream_position, (unsigned)(duration ? (stream_position_milli / 1000) % duration : stream_position_milli / 1000));
    for (unsigned frame = 0; stream_fade < AUDIO_DMA_FRAMES && frame < count; ++frame) {
        int32_t gain=(int32_t)++stream_fade;
        for (unsigned c=0;c<2;c++) stream_stereo[frame*2+c]=(int16_t)((int32_t)stream_stereo[frame*2+c]*gain/AUDIO_DMA_FRAMES);
    }
    memcpy(samples,stream_stereo,frames*2*sizeof(int16_t));
    if (atomic_load(&stream_reader_notify) && stream_reader_handle != NULL) { xTaskNotifyGive(stream_reader_handle); }
}

esp_err_t djlink_audio_output_hotcue_repeat(unsigned slot)
{
    if (slot >= DJLINK_AUDIO_HOTCUE_SLOTS) return ESP_ERR_INVALID_ARG;
    if (!atomic_load(&stream_mp3_ready) || atomic_load(&stream_source_fault) ||
        atomic_load(&picola_fault) || atomic_load(&scratch_active) || atomic_load(&stream_paused) ||
        atomic_load(&output_park) || !atomic_load(&output_backend)) return ESP_ERR_INVALID_STATE;
    return djlink_audio_hotcue_repeat_request(&hotcue_repeat, slot) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static void stream_reader(void *argument);
static void operation_before(bool owned,uint64_t reference,uint64_t frame);
static void operation_after(bool owned,uint64_t reference,uint64_t frame);
#include "djlink_audio_pcm_runtime.inc"
#include "djlink_audio_sync_runtime.inc"
static void operation_environment(djlink_operation_observation_t *o)
{
    o->current_source=sync_store.changing?0:sync_store.snapshot.source_epoch;
    o->current_gate=sync_store.object_serial;
}
#include "djlink_audio_operation_runtime.inc"

static void stream_reader(void *argument)
{
    (void)argument;
    /* Stay outside FatFS until startup is committed. A failed route-monitor
     * start can then delete this waiting task without abandoning an I/O lock. */
    while (!atomic_load(&stream_reader_enabled)) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    uint32_t frames_left=stream_format.frame_count;
    while(stream_mp3 || !atomic_load(&stream_reader_stop)) {
        if(stream_mp3) {
            int result=reader_supply_step();
            if(result==DJLINK_PCM_SUPPLY_STOPPED) break;
            if(result==DJLINK_PCM_SUPPLY_IDLE || result==DJLINK_PCM_SUPPLY_BLOCKED || result==DJLINK_PCM_SUPPLY_CLOSE_FAILED)
                ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(10));
            else if(reader_yield_required) vTaskDelay(1);
            else taskYIELD();
            continue;
        }
        unsigned written=atomic_load(&stream_written_frames);
        unsigned future=written-atomic_load(&stream_read_frames);
        unsigned free_frames=future<stream_ring_frames?stream_ring_frames-future:0;
        if(free_frames<STREAM_READ_FRAMES) {ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(20));continue;}
        if (frames_left == 0) {
            if (lseek(stream_fd, (off_t)stream_format.data_offset, SEEK_SET) < 0) {
                atomic_fetch_add(&read_errors, 1);
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            frames_left = stream_format.frame_count;
            atomic_fetch_add(&stream_loops, 1);
        }
        unsigned frames = frames_left < STREAM_READ_FRAMES ? frames_left : STREAM_READ_FRAMES;
        size_t bytes = (size_t)frames * stream_format.block_align;
        uint64_t started = (uint64_t)esp_timer_get_time();
        ssize_t result = read(stream_fd, stream_io, bytes);
        uint64_t elapsed = (uint64_t)esp_timer_get_time() - started;
        unsigned maximum = atomic_load(&read_max_us);
        while (elapsed > maximum && !atomic_compare_exchange_weak(&read_max_us, &maximum, (unsigned)elapsed)) {}
        if (result != (ssize_t)bytes) {
            atomic_fetch_add(&read_errors, 1);
            frames_left = 0;
            continue;
        }
        atomic_fetch_add(&read_bytes, (unsigned)bytes);
        frames_left -= frames;
        int16_t *converted = (int16_t *)(void *)stream_io;
        (void)djlink_audio_pcm_to_s16(stream_io, (size_t)frames * 2, stream_format.bits_per_sample,
                                      converted);
        unsigned start = written % stream_ring_frames;
        unsigned first = frames < stream_ring_frames - start ? frames : stream_ring_frames - start;
        memcpy(stream_ring + start * 2, converted, first * 2 * sizeof(int16_t));
        memcpy(stream_ring, converted + first * 2, (frames - first) * 2 * sizeof(int16_t));
        atomic_store(&stream_written_frames, written + frames);
    }
    /* Drain all reader-owned continuations and failed leases before lifecycle
     * receives ACK and resets the queue/closes the borrowed metadata source. */
    /* MP3 supply has returned every token and closed its codec before ACK. */
    xSemaphoreGive(stream_reader_stopped);
    vTaskDelete(NULL);
}

static void render_track_block(int16_t *samples, djlink_audio_timeline_t *timeline,
                               uint64_t output_frame, uint64_t anchor_local_us)
{
    djlink_deck_app_view_t view;
    bool have_view = djlink_deck_link_app_view(&view);
    uint64_t transition_frame = UINT64_MAX;
    djlink_audio_snapshot_t transition;
    if (have_view && view.connected && view.active.revision != 0) {
        if (!timeline->initialized) {
            uint64_t position = view.active.decks[0].position_q32;
            uint64_t now = (uint64_t)esp_timer_get_time();
            (void)djlink_deck_position(&view.active, 0, now, &position);
            djlink_audio_snapshot_t initial = make_snapshot(&view, &view.active, output_frame, position);
            if (djlink_audio_timeline_apply(timeline, &initial)) { atomic_fetch_add(&resyncs, 1); }
        } else if (view.has_staged && view.staged.revision > timeline->snapshot.revision &&
                   djlink_audio_frame_at_local_time(anchor_local_us, 0, view.staged_local_effective_us,
                                                    AUDIO_SAMPLE_RATE, &transition_frame)) {
            transition = make_snapshot(&view, &view.staged, transition_frame,
                                       view.staged.decks[0].position_q32);
        } else if (view.active.revision > timeline->snapshot.revision) {
            uint64_t position = view.active.decks[0].position_q32;
            uint64_t now = (uint64_t)esp_timer_get_time();
            (void)djlink_deck_position(&view.active, 0, now, &position);
            djlink_audio_snapshot_t current = make_snapshot(&view, &view.active, output_frame, position);
            if (djlink_audio_timeline_apply(timeline, &current)) { atomic_fetch_add(&resyncs, 1); }
        }
    }
    size_t transition_offset = AUDIO_DMA_FRAMES;
    if (transition_frame != UINT64_MAX) {
        (void)djlink_audio_transition_offset(output_frame, AUDIO_DMA_FRAMES,
                                              transition_frame, &transition_offset);
    }
    render_segment(samples, 0, (unsigned)transition_offset, timeline, output_frame);
    if (transition_offset < AUDIO_DMA_FRAMES && djlink_audio_timeline_apply(timeline, &transition)) {
        atomic_fetch_add(&transitions, 1);
        render_segment(samples, (unsigned)transition_offset,
                       AUDIO_DMA_FRAMES - (unsigned)transition_offset, timeline, output_frame);
    }
}

static void audio_task(void *argument)
{
    (void)argument;
    configASSERT(xPortGetCoreID() == 1);
    if (stream_mode) {
        bool passed = djlink_audio_picola_pie_self_test(stream_pie);
        atomic_store(&picola_ready, passed);
        atomic_store(&picola_fault, !passed);
        if (passed) {
            passed = djlink_audio_picola_stream_set_search(stream_picola, measured_period_search, &stream_pie->search);
            atomic_store(&picola_ready, passed);
            atomic_store(&picola_fault, !passed);
        }
        if (!passed) {
            atomic_fetch_add(&picola_errors, 1);
            ESP_LOGE(tag, "PICOLA PIE self-test failed; NAND stream muted");
        }
        ESP_LOGI(tag, "picola_init core=%d backend=pie_amdf self_test=%s workspace=%p state_bytes=%u workspace_bytes=%u pcm_channels=%u",
                 xPortGetCoreID(), passed ? "pass" : "fail_muted", (void *)stream_pie,
                 (unsigned)sizeof(*stream_picola), (unsigned)sizeof(*stream_pie), stream_picola->channels);
    }
    int16_t samples[AUDIO_DMA_FRAMES * 2];
    const djlink_audio_config_t config = {.output_rate_hz = AUDIO_SAMPLE_RATE,
        .source_rate_hz = AUDIO_SAMPLE_RATE, .native_bpm_milli = 120000,
        .frames_per_beat = 24000, .track_frames = 24000};
    djlink_audio_timeline_t timeline;
    if (!djlink_audio_timeline_init(&timeline, &config)) {
        ESP_LOGE(tag, "timeline initialization failed");
        audio_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }
    uint64_t output_frame = 0;
    uint64_t anchor_local_us = (uint64_t)esp_timer_get_time();
    unsigned primed = 0;
    int32_t gain = (int32_t)(atomic_load(&output_volume) * 65536u / 100u);
    while (true) {
        if (atomic_load(&output_park)) {
            invalidate_stream_anchor();
            atomic_store(&output_parked, true);
            while (atomic_load(&output_park)) vTaskDelay(pdMS_TO_TICKS(1));
            atomic_store(&output_parked, false);
            primed = 0;
            ulTaskNotifyTake(pdTRUE, 0);
        }
        if (!atomic_load(&output_backend)) { invalidate_stream_anchor(); vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        if (primed >= AUDIO_DMA_DESCRIPTORS && ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(100)) == 0) {
            atomic_fetch_add(&notify_timeouts, 1);
            continue;
        }
        uint64_t render_started = (uint64_t)esp_timer_get_time();
        if (stream_mode) {
            uint64_t epoch = stream_anchor_epoch();
            stream_anchor_moving = true;
            render_stream(samples,render_started,output_frame);
            publish_stream_anchor(epoch);
        } else {
            render_track_block(samples, &timeline, output_frame, anchor_local_us);
        }
        djlink_audio_gain(samples, AUDIO_DMA_FRAMES, atomic_load(&output_volume), &gain);
#if defined(DJLINK_AUDIO_PERF_DIAGNOSTICS)
        unsigned render_elapsed = (unsigned)((uint64_t)esp_timer_get_time() - render_started);
        note_render(&work_calls,&work_total_us,&work_max_us,&work_over,render_elapsed);
        if(stream_mode && stream_anchor_moving && !phase_pending &&
           !atomic_load(&stream_paused) && !atomic_load(&scratch_active) &&
           !atomic_load(&stream_source_fault) && !atomic_load(&picola_fault))
            note_render(&steady_calls,&steady_total_us,&steady_max_us,&steady_over,render_elapsed);
        unsigned render_maximum = atomic_load(&render_max_us);
        while (render_elapsed > render_maximum &&
               !atomic_compare_exchange_weak(&render_max_us, &render_maximum, render_elapsed)) {}
#endif
        size_t bytes_written = 0;
#if defined(DJLINK_AUDIO_PERF_DIAGNOSTICS)
        uint64_t started = (uint64_t)esp_timer_get_time();
#endif
        uint32_t timeout_ms = primed < AUDIO_DMA_DESCRIPTORS ? 100 : AUDIO_WRITE_TIMEOUT_MS;
        esp_err_t result = i2s_channel_write(tx_channel, samples, sizeof(samples), &bytes_written, timeout_ms);
#if defined(DJLINK_AUDIO_PERF_DIAGNOSTICS)
        uint64_t elapsed = (uint64_t)esp_timer_get_time() - started;
        uint32_t write_us=elapsed>UINT32_MAX?UINT32_MAX:(uint32_t)elapsed;
        atomic_fetch_add(&write_calls_diag,1);atomic_fetch_add(&write_total_us_diag,write_us);
        if(write_us>atomic_load(&write_max_us_diag)) atomic_store(&write_max_us_diag,write_us);
        unsigned maximum = atomic_load(&max_write_us);
        while (elapsed > maximum && !atomic_compare_exchange_weak(&max_write_us, &maximum, (unsigned)elapsed)) {}
#endif
        if (result != ESP_OK || bytes_written != sizeof(samples)) invalidate_stream_anchor();
        if (result != ESP_OK) { atomic_fetch_add(&write_errors, 1); }
        else if (bytes_written != sizeof(samples)) { atomic_fetch_add(&short_writes, 1); }
        else {
            atomic_fetch_add(&blocks, 1);
            output_frame += AUDIO_DMA_FRAMES;
            if (primed < AUDIO_DMA_DESCRIPTORS) { ++primed; }
        }
    }
}

static const char *pcm_trace_kind(uint32_t kind)
{
    switch(kind) {
    case DJLINK_PCM_TRACE_ACCEPT:return "accept";
    case DJLINK_PCM_TRACE_COMMIT:return "commit";
    case DJLINK_PCM_TRACE_SUPERSEDED:return "superseded";
    case DJLINK_PCM_TRACE_FAILED:return "failed";
    case DJLINK_PCM_TRACE_REJECT:return "reject";
    case DJLINK_PCM_TRACE_CANCELLED:return "cancelled";
    case DJLINK_PCM_TRACE_TARGET:return "target";
    case DJLINK_PCM_TRACE_PAUSED:return "paused";
    default:return "unknown";
    }
}
static void audio_logger(void *argument)
{
    vTaskDelete(NULL);

    (void)argument;
    uint64_t next_stats=(uint64_t)esp_timer_get_time()+5000000;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(50));
        for(unsigned i=0;i<8;i++) {
            djlink_audio_pcm_trace_event_t e;
            if(!djlink_audio_pcm_trace_read(&pcm_trace,&e)) break;
            if(e.kind>DJLINK_PCM_TRACE_BEAT_BASE) {
                static const char *names[]={"none","armed","coalesced","fire","deferred","cancelled"};
                uint32_t kind=e.kind-DJLINK_PCM_TRACE_BEAT_BASE;
                ESP_LOGD("djlink_pcm","beat_jump,v1,event=%s,epoch=%lu,reservation=%lu,direction=%ld,trigger=%lu,target=%lu,inputs=%lu,command=%lu,input_wait_us=%lu,quantize_wait_us=%lu,accepted=%lu,drop=%u",
                    kind<6?names[kind]:"unknown",(unsigned long)e.epoch,(unsigned long)e.id,(long)e.interest_to-1,
                    (unsigned long)e.interest_from,(unsigned long)e.target,(unsigned long)e.batch,(unsigned long)e.outstanding,
                    (unsigned long)e.dispatch_us,(unsigned long)e.wait_us,(unsigned long)e.result,atomic_load(&pcm_trace.dropped));
                continue;
            }
            ESP_LOGD("djlink_pcm","jump,v1,event=%s,epoch=%lu,id=%lu,from=%lu,target=%lu,chunk=%lu,cache=%s,result=%lu,interest=%lu->%lu,old_batch=%lu,old_out=%lu,dispatch_us=%lu,wait_us=%lu,prepares=%lu,cancelled=%lu,miss_blocks=%lu,risk=%lu,drop=%u",
                pcm_trace_kind(e.kind),(unsigned long)e.epoch,(unsigned long)e.id,(unsigned long)e.from,(unsigned long)e.target,
                (unsigned long)(e.target/8192),e.result==DJLINK_CACHED_OK?"hit":e.result==DJLINK_CACHED_PENDING?"miss":"reject",
                (unsigned long)e.result,(unsigned long)e.interest_from,(unsigned long)e.interest_to,(unsigned long)e.batch,(unsigned long)e.outstanding,
                (unsigned long)e.dispatch_us,(unsigned long)e.wait_us,(unsigned long)e.prepares,(unsigned long)e.cancelled,
                (unsigned long)e.miss_blocks,(unsigned long)e.risk,atomic_load(&pcm_trace.dropped));
        }
        uint64_t now=(uint64_t)esp_timer_get_time();
        if(now<next_stats) continue;
        next_stats=now+5000000;
        ESP_LOGI(tag, "stats backend=external mode=%s rate_hz=%u frames=%u blocks=%u"
                 " write_errors=%u short_writes=%u notify_timeouts=%u transitions=%u resyncs=%u"
                 " max_write_us=%u stack_free=%u",
                 stream_mode ? "stream" : "track", AUDIO_SAMPLE_RATE, AUDIO_DMA_FRAMES, atomic_load(&blocks), atomic_load(&write_errors),
                 atomic_load(&short_writes), atomic_load(&notify_timeouts), atomic_load(&transitions), atomic_load(&resyncs),
                 atomic_exchange(&max_write_us, 0),
                 (unsigned)uxTaskGetStackHighWaterMark(audio_task_handle));
        if (stream_mode && xSemaphoreTake(stream_lifecycle_mutex, 0) == pdTRUE) {
            const djlink_sync_metadata_t *retired_metadata=sync_detach_retired();
            struct {unsigned started,underruns,ring_min,ring_frames,read_max,read_bytes,loops,errors,reader_stack;} stats={
                atomic_load(&stream_started),atomic_load(&underrun_frames),
                atomic_exchange(&ring_min_frames,stream_ring_frames),stream_ring_frames,
                atomic_exchange(&read_max_us,0),atomic_exchange(&read_bytes,0),atomic_load(&stream_loops),
                atomic_load(&read_errors),stream_reader_handle?(unsigned)uxTaskGetStackHighWaterMark(stream_reader_handle):0U};
            djlink_audio_mp3_stats_t mp3;
            djlink_audio_mp3_stats_snapshot(stream_mp3,&mp3);
            /* All following output uses copied values/boot-lifetime atomics.
             * Never keep the GUI's nonblocking lifecycle read behind UART. */
            xSemaphoreGive(stream_lifecycle_mutex);
            heap_caps_free((void *)retired_metadata);
            ESP_LOGI(tag, "stream_stats,v1,started=%d,underrun_frames=%u,ring_min_frames=%u,ring_frames=%u,"
                     "read_max_us=%u,read_bytes=%u,loops=%u,read_errors=%u,reader_stack_free=%u",
                     (int)stats.started,stats.underruns,stats.ring_min,stats.ring_frames,stats.read_max,
                     stats.read_bytes,stats.loops,stats.errors,stats.reader_stack);
            djlink_audio_mp3_stats_log(&mp3);
            if(atomic_load(&pcm_source_live)) ESP_LOGD("djlink_pcm",
                "cache,v2,epoch=%u,ready=%u,outstanding=%u,risk=%u,hit_blocks=%u,miss_blocks=%u,prepare_us=%u,first_page_us=%u,publication_us=%u,codec=%u,ahead_frames=%u,target_wait_us=%u",
                atomic_load(&pcm_generation),atomic_load(&pcm_ready_pages),atomic_load(&pcm_outstanding),atomic_load(&pcm_risk),
                atomic_load(&pcm_hits),atomic_load(&pcm_misses),atomic_load(&pcm_prepare_us),atomic_load(&pcm_first_page_us),
                atomic_load(&pcm_publication_us),atomic_load(&pcm_codec_count),
                atomic_load(&pcm_ahead_frames),atomic_load(&pcm_target_wait_us));
            ESP_LOGI("djlink_pair_sync","picola_search calls=%u total_us=%u max_us=%u requested_ppm=%u active_ppm=%u mode=quick8",
                atomic_load(&picola_search_calls),atomic_load(&picola_search_total_us),atomic_load(&picola_search_max_us),
                atomic_load(&stream_rate_request_ppm),atomic_load(&stream_rate_active_ppm));
            ESP_LOGI("djlink_pair_sync","audio_work sample_us=%" PRIu64 " render_calls=%u render_total_us=%u render_max_us=%u render_over=%u steady_calls=%u steady_total_us=%u steady_max_us=%u steady_over=%u paused=%u fault=%u status_lock_misses=%u",
                now,atomic_load(&work_calls),atomic_load(&work_total_us),atomic_load(&work_max_us),atomic_load(&work_over),
                atomic_load(&steady_calls),atomic_load(&steady_total_us),atomic_load(&steady_max_us),atomic_load(&steady_over),
                (unsigned)atomic_load(&stream_paused),(unsigned)(atomic_load(&stream_source_fault)||atomic_load(&picola_fault)),
                atomic_load(&status_lock_misses));
            ESP_LOGI("djlink_pair_sync","audio_supply sample_us=%" PRIu64 " write_calls=%u write_total_us=%u write_max_us=%u write_errors=%u short_writes=%u notify_timeouts=%u underrun_frames=%u read_errors=%u miss_blocks=%u ahead_frames=%u ready_pages=%u outstanding=%u risk=%u",
                now,atomic_load(&write_calls_diag),atomic_load(&write_total_us_diag),atomic_load(&write_max_us_diag),
                atomic_load(&write_errors),atomic_load(&short_writes),atomic_load(&notify_timeouts),
                atomic_load(&underrun_frames),atomic_load(&read_errors),atomic_load(&pcm_misses),
                atomic_load(&pcm_ahead_frames),atomic_load(&pcm_ready_pages),atomic_load(&pcm_outstanding),atomic_load(&pcm_risk));
            ESP_LOGI("djlink_pair_sync","phase_audio blocks=%u commits=%u render_max_us=%u audio_stack_free=%u staging_bytes=%u mode=single_picola",
                atomic_load(&phase_blocks),atomic_load(&phase_commits),atomic_load(&phase_render_max_us),
                audio_task_handle?(unsigned)uxTaskGetStackHighWaterMark(audio_task_handle):0U,
                atomic_load(&pcm_phase_resources.bundle)?(unsigned)sizeof(djlink_audio_phase_bundle_t):0U);
            ESP_LOGI(tag, "picola_stats,v1,backend=pie_amdf,ready=%d,fault=%d,requested_rate=%u,active_rate=%u,"
                     "render_max_us=%u,errors=%u",
                     atomic_load(&picola_ready), atomic_load(&picola_fault),
                     atomic_load(&stream_rate_request), atomic_load(&stream_rate_active),
                     atomic_exchange(&render_max_us, 0), atomic_load(&picola_errors));
        }
    }
}

static unsigned detect_route(void)
{
    bool h1_connected = gpio_get_level(AUDIO_H1_DETECT_GPIO) == 0;
    bool h2_connected = gpio_get_level(AUDIO_H2_DETECT_GPIO) == 0;
    return (h1_connected ? 1U : 0U) | (h2_connected ? 2U : 0U);
}

static esp_err_t start_selected_route(const audio_route_t *route)
{
    audio_route = route;
    i2s_chan_config_t channel_config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel_config.auto_clear = true;
    channel_config.dma_desc_num = AUDIO_DMA_DESCRIPTORS;
    channel_config.dma_frame_num = AUDIO_DMA_FRAMES;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel_config, &tx_channel, NULL), tag, "I2S channel failed");
    i2s_std_config_t standard_config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = audio_route->mclk, .bclk = audio_route->bclk, .ws = audio_route->ws,
            .dout = audio_route->data, .din = I2S_GPIO_UNUSED},
    };
    standard_config.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    esp_err_t setup = i2s_channel_init_std_mode(tx_channel, &standard_config);
    if (setup != ESP_OK) goto channel_failed;
    const i2s_event_callbacks_t callbacks = {.on_sent = audio_sent};
    setup = i2s_channel_register_event_callback(tx_channel, &callbacks, NULL);
    if (setup != ESP_OK) goto channel_failed;
    setup = i2s_channel_enable(tx_channel);
    if (setup != ESP_OK) goto channel_failed;
    if (atomic_load(&output_requested) == 1) {
        esp_err_t codec_result = djlink_audio_onboard_open(tx_channel);
        if (codec_result != ESP_OK) {
            i2s_channel_disable(tx_channel);
            i2s_del_channel(tx_channel);
            tx_channel = NULL;
            return codec_result;
        }
    }
    if (xTaskCreatePinnedToCore(audio_task, "audio_track", 4096, NULL, 7, &audio_task_handle, 1) != pdPASS) {
        djlink_audio_onboard_close();
        i2s_channel_disable(tx_channel);
        i2s_del_channel(tx_channel);
        tx_channel = NULL;
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(audio_logger, "audio_log", 3072, NULL, 3, NULL) != pdPASS) {
        vTaskDelete(audio_task_handle);
        audio_task_handle = NULL;
        djlink_audio_onboard_close();
        i2s_channel_disable(tx_channel);
        i2s_del_channel(tx_channel);
        tx_channel = NULL;
        return ESP_ERR_NO_MEM;
    }
    atomic_store(&output_backend, atomic_load(&output_requested));
    ESP_LOGI(tag, "started route=%s mode=%s rate_hz=%u bits=16 channels=2 track_frames=%u mclk=%d bclk=%d ws=%d data=%d dma=%ux%u",
             audio_route->name, stream_mode ? "stream" : "track", AUDIO_SAMPLE_RATE,
             stream_mode ? stream_format.frame_count : track.frame_count, audio_route->mclk,
             audio_route->bclk, audio_route->ws, audio_route->data,
             AUDIO_DMA_DESCRIPTORS, AUDIO_DMA_FRAMES);
    return ESP_OK;
channel_failed:
    (void)i2s_channel_disable(tx_channel);
    i2s_del_channel(tx_channel);
    tx_channel = NULL;
    return setup;
}

static void route_monitor(void *argument)
{
    (void)argument;
    unsigned previous = 0;
    unsigned stable_samples = 0;
    bool conflict_reported = false;
    while (true) {
        if (atomic_load(&output_requested) == 1 && (detect_route() & 1)) {
            route_monitor_handle = NULL;
            atomic_store(&route_start_pending, false);
            vTaskDelete(NULL);
            return;
        }
        unsigned detected = atomic_load(&output_requested) == 1 ? 1 : detect_route();
        if (detected == 3) {
            if (!conflict_reported) { ESP_LOGE(tag, "route detection conflict: h1=connected h2=connected"); }
            conflict_reported = true;
            stable_samples = 0;
        } else if (detected == 1 || detected == 2) {
            conflict_reported = false;
            stable_samples = detected == previous ? stable_samples + 1 : 1;
            if (stable_samples >= 5) {
                if (stream_lifecycle_mutex) xSemaphoreTake(stream_lifecycle_mutex, portMAX_DELAY);
                // A Settings request can change while the monitor waits for the mutex.
                unsigned latest = detect_route();
                bool onboard = atomic_load(&output_requested) == 1;
                const audio_route_t *selected = onboard ? &onboard_route : latest == 1 ? &h1_route : &h2_route;
                esp_err_t result = (onboard ? !(latest & 1) : latest == 1 || latest == 2) ?
                    start_selected_route(selected) : ESP_ERR_INVALID_STATE;
                if (stream_lifecycle_mutex) xSemaphoreGive(stream_lifecycle_mutex);
                if (result != ESP_OK) {
                    ESP_LOGE(tag, "route=%s start failed: %s", selected->name, esp_err_to_name(result));
                }
                route_monitor_handle = NULL;
                atomic_store(&route_start_pending, false);
                vTaskDelete(NULL);
                return;
            }
        } else {
            conflict_reported = false;
            stable_samples = 0;
        }
        previous = detected;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static esp_err_t start_route_monitor(void)
{
    gpio_config_t pa = {.pin_bit_mask = 1ULL << AUDIO_PA_GPIO, .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE};
    ESP_RETURN_ON_ERROR(gpio_config(&pa), tag, "PA GPIO configure failed");
    ESP_RETURN_ON_ERROR(gpio_set_level(AUDIO_PA_GPIO, 0), tag, "PA off failed");

    gpio_config_t detect = {
        .pin_bit_mask = (1ULL << AUDIO_H1_DETECT_GPIO) | (1ULL << AUDIO_H2_DETECT_GPIO),
        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE, .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&detect), tag, "route detect GPIO configure failed");
    atomic_store(&route_start_pending, true);
    if (xTaskCreate(route_monitor, "audio_route", 3072, NULL, 3, &route_monitor_handle) != pdPASS) {
        atomic_store(&route_start_pending, false);
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(tag, "route monitor started h1_detect=%d h2_detect=%d debounce_ms=100",
             AUDIO_H1_DETECT_GPIO, AUDIO_H2_DETECT_GPIO);
    return ESP_OK;
}

esp_err_t djlink_audio_output_start_external_track(void)
{
    if (tx_channel != NULL || audio_task_handle != NULL || route_monitor_handle != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!djlink_audio_wav_open(track_start, (size_t)(track_end - track_start), &track) ||
        track.frame_count != 24000) { return ESP_ERR_INVALID_SIZE; }
    return start_route_monitor();
}

static esp_err_t start_external_stream(const char *path, bool mp3, bool paused)
{
    if (path == NULL) { return ESP_ERR_INVALID_ARG; }
    if (mp3 && strlen(path) >= sizeof(stream_mp3_path)) return ESP_ERR_INVALID_ARG;
    if (tx_channel != NULL || audio_task_handle != NULL || route_monitor_handle != NULL || stream_fd >= 0 || stream_mp3 != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    struct stat file_stat = {0};
    if (stat(path, &file_stat) != 0) { return ESP_ERR_NOT_FOUND; }
    esp_err_t ret = ESP_OK;
    if (!stream_lifecycle_mutex) stream_lifecycle_mutex = xSemaphoreCreateMutex();
    if (!stream_reader_stopped) stream_reader_stopped = xSemaphoreCreateBinary();
    if (!pcm_control_mutex) pcm_control_mutex = xSemaphoreCreateMutex();
    if (!stream_lifecycle_mutex || !stream_reader_stopped || !pcm_control_mutex) return ESP_ERR_NO_MEM;
    bool sync_started=false;
    if(mp3) {if(!sync_source_begin()) return ESP_ERR_INVALID_STATE;sync_started=true;}
    if (mp3) {
        ESP_LOGI(tag, "psram initialized=%d total=%u free=%u", esp_psram_is_initialized(),
                 (unsigned)esp_psram_get_size(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        if (!esp_psram_is_initialized()) {sync_source_commit(false);return ESP_ERR_NOT_SUPPORTED;}
        ret = djlink_audio_mp3_open_finite(path, &stream_mp3);
        if (ret != ESP_OK) {sync_source_commit(false);return ret;}
        stream_ring_frames = 512U * 1024U / sizeof(int16_t);
        stream_ring = heap_caps_malloc(stream_ring_frames * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        pcm_buffers[0]=stream_ring;
        for(unsigned i=1;i<3;i++) if(!pcm_buffers[i])
            pcm_buffers[i]=heap_caps_malloc(stream_ring_frames*2*sizeof(int16_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        stream_format = (djlink_audio_wav_stream_t){0};
    } else {
        stream_fd = open(path, O_RDONLY);
        if (stream_fd < 0) { return ESP_ERR_NOT_FOUND; }
        ssize_t prefix = read(stream_fd, stream_io, sizeof(stream_io));
        if (prefix <= 0 || !djlink_audio_wav_parse_stream(stream_io, (size_t)prefix, (uint64_t)file_stat.st_size,
                                                          &stream_format)) {
            ESP_LOGE(tag, "stream header rejected path=%s (need 48 kHz stereo PCM 16/24-bit, header in first %u bytes)",
                     path, (unsigned)sizeof(stream_io));
            ret = ESP_ERR_NOT_SUPPORTED;
            goto fail;
        }
        if (lseek(stream_fd, (off_t)stream_format.data_offset, SEEK_SET) < 0) {
            ret = ESP_FAIL;
            goto fail;
        }
        stream_ring = malloc(STREAM_RING_FRAMES * 2 * sizeof(int16_t));
        stream_ring_frames = STREAM_RING_FRAMES;
    }
    stream_picola = heap_caps_malloc(sizeof(*stream_picola), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    djlink_audio_phase_resources_init(&pcm_phase_resources,stream_picola);
    stream_pie = heap_caps_aligned_alloc(16, sizeof(*stream_pie), MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (stream_ring == NULL || stream_picola == NULL || stream_pie == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }
    stream_fade = AUDIO_DMA_FRAMES;
    if (!djlink_audio_picola_pie_memory_valid(stream_pie)) {
        ESP_LOGE(tag, "PICOLA PIE workspace outside aligned internal SRAM: %p", (void *)stream_pie);
        ret = ESP_ERR_NOT_SUPPORTED;
        goto fail;
    }
    if (!djlink_audio_picola_stream_init_stereo(stream_picola, 1000, 120, 739, stream_pie->probe)) {
        ret = ESP_ERR_INVALID_STATE;
        goto fail;
    }
    if(mp3) {
        memcpy(stream_mp3_path,path,strlen(path)+1);
        djlink_audio_mp3_retire_decoder(stream_mp3);
        import_hotcues_locked(path);
        if(!pcm_buffers[1] || !pcm_buffers[2] || !pcm_initialize(0,0,djlink_audio_mp3_duration(stream_mp3))) {ret=ESP_ERR_NO_MEM;goto fail;}
    }
    atomic_store(&ring_min_frames, stream_ring_frames);
    atomic_store(&stream_reader_enabled, false);
    (void)djlink_audio_beat_jump_submit(&pcm_beat,0,(uint32_t)esp_timer_get_time());
    atomic_store(&stream_paused, paused);
    stream_mode = true;
    if (xTaskCreatePinnedToCore(stream_reader, "audio_reader", 6144, NULL, 5, &stream_reader_handle, 0) != pdPASS) {
        stream_mode = false;
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }
    ESP_LOGI(tag, "stream opened path=%s bits=%u frames=%" PRIu32 " data_offset=%" PRIu64
             " ring_frames=%u read_frames=%u conversion=%s",
             path, stream_format.bits_per_sample, stream_format.frame_count, stream_format.data_offset,
             stream_ring_frames, STREAM_READ_FRAMES,
             stream_format.bits_per_sample == 24 ? "truncate_24_to_16" : "none");
    ret = start_route_monitor();
    if (ret == ESP_OK) {
        if(mp3) memcpy(stream_mp3_path,path,strlen(path)+1);
        if(mp3) atomic_store(&pcm_suspended,false);
        atomic_store(&stream_reader_enabled, true);
        xTaskNotifyGive(stream_reader_handle);
        atomic_store(&stream_mp3_ready, mp3);
        if(sync_started) sync_source_commit(true);
        atomic_store(&stream_reader_notify, true);
        if (mp3) memcpy(stream_mp3_path, path, strlen(path) + 1);
        return ESP_OK;
    }
    vTaskDelete(stream_reader_handle);
    stream_reader_handle = NULL;

fail:
    atomic_store(&pcm_suspended,true);
    if(atomic_load(&pcm_source_live) && stop_reader_locked()!=ESP_OK) return ESP_ERR_INVALID_STATE;
    if(!pcm_retire_quiescent()) return ESP_ERR_INVALID_STATE;
    stream_mode = false;
    heap_caps_free(pcm_phase_resources.primary);
    djlink_audio_phase_resources_init(&pcm_phase_resources,NULL);
    heap_caps_free(stream_pie);
    stream_picola = NULL;
    stream_pie = NULL;
    free(stream_ring);
    stream_ring = NULL;
    for(unsigned i=1;i<3;i++) {heap_caps_free(pcm_buffers[i]);pcm_buffers[i]=NULL;}
    pcm_buffers[0]=NULL;atomic_store(&pcm_enabled,false);atomic_store(&pcm_suspended,true);
    if (stream_fd >= 0) close(stream_fd);
    stream_fd = -1;
    djlink_audio_mp3_close(stream_mp3);
    stream_mp3 = NULL;
    if(sync_started) sync_source_commit(false);
    return ret;
}

esp_err_t djlink_audio_output_start_external_stream(const char *path)
{
    return start_external_stream(path, false, false);
}

esp_err_t djlink_audio_output_start_external_mp3(const char *path)
{
    return start_external_stream(path, true, false);
}

esp_err_t djlink_audio_output_set_stream_rate(unsigned rate_permille)
{
    if (rate_permille < DJLINK_ENGINE_RATE_MIN || rate_permille > DJLINK_ENGINE_RATE_MAX) return ESP_ERR_INVALID_ARG;
    return djlink_audio_output_set_stream_rate_ppm(rate_permille*1000);
}

esp_err_t djlink_audio_output_set_stream_rate_ppm(uint32_t rate_ppm)
{
    if (rate_ppm<DJLINK_ENGINE_RATE_MIN_PPM || rate_ppm>DJLINK_ENGINE_RATE_MAX_PPM) return ESP_ERR_INVALID_ARG;
    if (!stream_mode) return ESP_ERR_INVALID_STATE;
    atomic_store(&stream_rate_request_ppm,rate_ppm);
    atomic_store(&stream_rate_request,(rate_ppm+500)/1000);
    return ESP_OK;
}

esp_err_t djlink_audio_output_prepare_phase_resources(void)
{
    if(!stream_mode || !stream_lifecycle_mutex || !pcm_control_mutex) return ESP_ERR_INVALID_STATE;
    control_lifecycle_take();
    esp_err_t result=ESP_ERR_INVALID_STATE;
    if(atomic_load(&pcm_enabled) && !atomic_load(&pcm_suspended) && atomic_load(&stream_mp3_ready) &&
       atomic_load(&picola_ready) && !atomic_load(&picola_fault) && !atomic_load(&stream_source_fault) && stream_pie) {
        djlink_audio_phase_grid_t grid;
        result=djlink_audio_mp3_prepare_phase_grid(stream_mp3,atomic_load(&pcm_generation),1,&grid);
        if(result==ESP_OK) result=djlink_audio_phase_resources_prepare(&pcm_phase_resources,pcm_phase_alloc,pcm_phase_free,NULL,
            &grid)?ESP_OK:ESP_ERR_NO_MEM;
    }
    control_lifecycle_give();return result;
}

esp_err_t djlink_audio_output_set_backend(unsigned backend)
{
    if (backend != 1 && backend != 2) return ESP_ERR_INVALID_ARG;
    if (!stream_lifecycle_mutex || !stream_mode) return ESP_ERR_INVALID_STATE;
    control_lifecycle_take();
    esp_err_t result = ESP_OK;
    unsigned detected = detect_route();
    if (atomic_load(&scratch_active) || (backend == 1 && (detected & 1)) ||
        (backend == 2 && detected != 1 && detected != 2)) {
        result = ESP_ERR_INVALID_STATE;
        goto done;
    }
    if (atomic_load(&output_backend) == backend) goto done;
    if (!tx_channel) {
        if (!atomic_load(&route_start_pending)) {
            atomic_store(&output_requested, backend);
            result = start_selected_route(backend == 1 ? &onboard_route : detected == 1 ? &h1_route : &h2_route);
            goto done;
        }
        // External boot detection already runs independently. Do not make a
        // loader job wait forever if its cable disappears during debounce.
        if (backend == 2) { result = ESP_ERR_INVALID_STATE; goto done; }
        // The existing boot monitor owns first channel/task creation.
        atomic_store(&output_requested, backend);
        control_lifecycle_give();
        while (atomic_load(&route_start_pending)) vTaskDelay(pdMS_TO_TICKS(10));
        return atomic_load(&output_backend) == backend ? ESP_OK : ESP_FAIL;
    }
    if (!audio_task_handle) { result = ESP_ERR_INVALID_STATE; goto done; }
    atomic_store(&output_park, true);
    while (!atomic_load(&output_parked)) vTaskDelay(pdMS_TO_TICKS(1));
    atomic_store(&output_backend, 0);
    djlink_audio_onboard_close();
    // Codec close may already have disabled the shared TX channel.
    (void)i2s_channel_disable(tx_channel);
    const audio_route_t *route = backend == 1 ? &onboard_route : detected == 1 ? &h1_route : &h2_route;
    i2s_std_gpio_config_t pins = {.mclk = route->mclk, .bclk = route->bclk,
        .ws = route->ws, .dout = route->data, .din = I2S_GPIO_UNUSED};
    result = i2s_channel_reconfig_std_gpio(tx_channel, &pins);
    if (result == ESP_OK) result = i2s_channel_enable(tx_channel);
    if (result == ESP_OK && backend == 1) result = djlink_audio_onboard_open(tx_channel);
    if (result == ESP_OK) {
        audio_route = route;
        atomic_store(&output_requested, backend);
        atomic_store(&output_backend, backend);
    } else {
        djlink_audio_onboard_close();
        (void)i2s_channel_disable(tx_channel);
    }
    atomic_store(&output_park, false);
    while (atomic_load(&output_parked)) vTaskDelay(pdMS_TO_TICKS(1));
done:
    control_lifecycle_give();
    return result;
}

esp_err_t djlink_audio_output_pause_stream(bool paused)
{
    if (!atomic_load(&stream_mp3_ready)) return ESP_ERR_INVALID_STATE;
    control_lifecycle_take();
    if (atomic_load(&scratch_active)) {
        control_lifecycle_give();
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&stream_paused, paused);
    invalidate_stream_anchor();
    control_lifecycle_give();
    return ESP_OK;
}

void djlink_audio_output_stream_status(djlink_audio_output_status_t *status)
{
    djlink_audio_output_window_status(status, 0, 10000, 328);
}

void djlink_audio_output_window_status(djlink_audio_output_status_t *status, unsigned start, unsigned end, unsigned width)
{
    if (!status) return;
    // Observe the commit before reading position, not the other way around.
    unsigned commits = atomic_load_explicit(&hotcue_commits, memory_order_acquire);
    unsigned cue_revision=atomic_load(&hotcue_revision);
    *status = (djlink_audio_output_status_t){
        .ready = atomic_load(&stream_mp3_ready), .paused = atomic_load(&stream_paused),
        .phase_blocks=atomic_load(&phase_blocks),.phase_commits=atomic_load(&phase_commits),
        .phase_render_max_us=atomic_load(&phase_render_max_us),
        .phase_resources_ready = atomic_load_explicit(&pcm_phase_resources.bundle,memory_order_acquire)!=NULL,
        .output_backend = atomic_load(&output_backend),
        .fault = atomic_load(&stream_source_fault) || atomic_load(&picola_fault),
        .requested_rate = atomic_load(&stream_rate_request), .active_rate = atomic_load(&stream_rate_active),
        .requested_rate_ppm = atomic_load(&stream_rate_request_ppm), .active_rate_ppm = atomic_load(&stream_rate_active_ppm),
        .underruns = atomic_load(&underrun_frames),
        .errors = atomic_load(&read_errors) + atomic_load(&picola_errors) + atomic_load(&write_errors),
        .position_frames = atomic_load(&stream_position), .duration_frames = atomic_load(&stream_duration),
        .hotcue_mask = atomic_load(&hotcue_mask), .hotcue_pending = atomic_load(&hotcue_pending),
        .hotcue_ready_mask = atomic_load(&hotcue_ready_revision)==atomic_load(&hotcue_revision)?atomic_load(&hotcue_ready_mask):0,
        .hotcue_commits = commits,
        .scratching = atomic_load(&scratch_active), .scratch_speed = atomic_load(&scratch_speed),
    };
    for (unsigned slot = 0; slot < DJLINK_AUDIO_HOTCUE_SLOTS; slot++)
        status->hotcue_positions[slot] = atomic_load(&hotcue_positions[slot]);
    if((cue_revision&1U) || cue_revision!=atomic_load(&hotcue_revision) || cue_revision!=atomic_load(&hotcue_ready_revision))
        status->hotcue_ready_mask=0;
    bool lifecycle_owned = stream_lifecycle_mutex && xSemaphoreTake(stream_lifecycle_mutex, 0) == pdTRUE;
    if(!lifecycle_owned && status->ready) atomic_fetch_add(&status_lock_misses,1);
    if(lifecycle_owned) {
        if (atomic_load(&stream_mp3_ready)) {
            status->position_frames = atomic_load(&stream_position);
            status->paused = atomic_load(&stream_paused);
            status->scratching = atomic_load(&scratch_active);
            djlink_audio_anchor_t anchor = read_stream_anchor();
            portENTER_CRITICAL(&stream_anchor_lock);
            status->rate_observation=stream_rate_observation;
            portEXIT_CRITICAL(&stream_anchor_lock);
            if(status->paused || status->scratching || status->fault ||
               status->rate_observation.source_epoch!=atomic_load(&pcm_generation))
                status->rate_observation.valid=status->rate_observation.phase_valid=false;
            if(status->rate_observation.valid &&
               !djlink_audio_mp3_observation_phase(stream_mp3,&status->rate_observation))
                status->rate_observation.bpm_x100=djlink_audio_mp3_bpm_at(stream_mp3,
                    (uint32_t)(status->rate_observation.source_micro/1000000));
            bool paired = djlink_audio_anchor_usable(&anchor, status->paused) && !status->scratching;
            status->sync_local_us = anchor.valid ? anchor.local_us : 0;
            status->sync_sequence = anchor.sequence;
            status->sync_transport_epoch = anchor.transport_epoch;
            status->sync_source_epoch = anchor.source_epoch;status->sync_fraction_q16=anchor.fraction_q16;
            status->sync_output_frame=anchor.output_frame;
            unsigned phase_position = paired ? anchor.position_frames : status->position_frames;
            status->native_bpm_x100 = djlink_audio_mp3_bpm_at(stream_mp3, phase_position);
            if (paired) {
                status->active_rate_ppm = anchor.rate_ppm;
                status->active_rate = (anchor.rate_ppm+500)/1000;
            }
            uint32_t nearest;
            if (paired && status->native_bpm_x100 && djlink_audio_mp3_nearest_beat(stream_mp3,phase_position,&nearest)) {
                int64_t distance=(int64_t)phase_position-(int64_t)nearest;
                double phase=((double)distance+anchor.fraction_q16/65536.0)*status->native_bpm_x100/288000000.0;
                phase-=(int64_t)phase;
                if (phase<0) phase+=1;
                status->sync_phase_q32=(uint32_t)(phase*4294967296.0);
                status->sync_phase_valid=true;
            }
            if(status->rate_observation.valid && status->rate_observation.phase_valid) {
                const djlink_rate_observation_t *o=&status->rate_observation;
                status->sync_local_us=o->local_us;status->sync_sequence=o->sequence;
                status->sync_transport_epoch=o->transport_epoch;status->sync_source_epoch=o->source_epoch;
                status->sync_output_frame=o->output_frame;status->sync_fraction_q16=(uint32_t)((o->source_micro%1000000)*65536/1000000);
                status->sync_phase_q32=o->phase_q32;status->sync_phase_valid=true;status->native_bpm_x100=o->bpm_x100;
                status->active_rate_ppm=o->rate_ppm;status->active_rate=(o->rate_ppm+500)/1000;
            }
            status->native_bpm_checked = true;
            status->quantize_available = djlink_audio_mp3_quantize_available(stream_mp3);
            status->preview_valid = djlink_audio_mp3_window(stream_mp3, start, end, width, status->preview, &status->preview_count);
            status->preview_zoomable = djlink_audio_mp3_zoomable(stream_mp3);
            status->preview_checked = true;
            djlink_audio_mp3_grid(stream_mp3, &status->beatgrid);
            status->beatgrid_checked = true;
        }
        xSemaphoreGive(stream_lifecycle_mutex);
    }
    portENTER_CRITICAL(&stream_anchor_lock);
    status->sync_source_epoch=sync_store.snapshot.source_epoch;
    status->sync_transport_epoch=sync_store.snapshot.transport_epoch;
    portEXIT_CRITICAL(&stream_anchor_lock);
}

esp_err_t djlink_audio_output_scratch_speed(int speed_permille)
{
    if (speed_permille < -6000 || speed_permille > 6000) return ESP_ERR_INVALID_ARG;
    if (!atomic_load(&scratch_active)) return ESP_ERR_INVALID_STATE;
    atomic_store(&scratch_speed, speed_permille);
    return ESP_OK;
}

esp_err_t djlink_audio_output_scratch_begin(void)
{
    if(!atomic_load(&stream_mp3_ready) || !stream_lifecycle_mutex) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(pcm_control_mutex,portMAX_DELAY);
    esp_err_t result=atomic_load(&scratch_active)?ESP_OK:
        pcm_request_locked(DJLINK_CACHED_BEGIN,0);
    if(result==ESP_OK) atomic_store(&scratch_speed,0);
    invalidate_stream_anchor();xSemaphoreGive(pcm_control_mutex);return result;
}

esp_err_t djlink_audio_output_scratch_end(void)
{
    if(!stream_lifecycle_mutex) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(pcm_control_mutex,portMAX_DELAY);
    esp_err_t result=pcm_request_locked(DJLINK_CACHED_END,0);
    if(result==ESP_OK) atomic_store(&scratch_speed,0);
    invalidate_stream_anchor();xSemaphoreGive(pcm_control_mutex);return result;
}

/* Single control/loader producer. Audio reads a revision-consistent value set;
 * assignment and prepared PCM are independent. No Cue PCM is allocated here. */
static void invalidate_hotcues(void)
{
    djlink_audio_hotcue_repeat_close(&hotcue_repeat);
    atomic_fetch_add(&hotcue_revision,1);atomic_store(&hotcue_mask,0);
    for(unsigned i=0;i<8;i++) atomic_store(&hotcue_positions[i],0);
    atomic_store(&hotcue_ready_mask,0);atomic_fetch_add(&hotcue_revision,1);
}
static void import_hotcues_locked(const char *path)
{
    (void)path;invalidate_hotcues();
    uint32_t positions[8]={0};unsigned mask=djlink_audio_mp3_imported_hotcues(stream_mp3,positions);
    uint32_t duration=djlink_audio_mp3_duration(stream_mp3);
    atomic_fetch_add(&hotcue_revision,1);
    for(unsigned i=0;i<8;i++) if(mask&(1U<<i)) {
        if(positions[i]>=duration) mask&=~(1U<<i);
        else atomic_store(&hotcue_positions[i],positions[i]);
    }
    atomic_store(&hotcue_mask,mask);atomic_fetch_add(&hotcue_revision,1);
    ESP_LOGI(tag,"hotcue_import,v2,assigned_mask=%02x,storage=pcm_pool",mask);
}

esp_err_t djlink_audio_output_release_storage(void)
{
    if (!stream_mode || !stream_lifecycle_mutex) return ESP_OK;
    control_lifecycle_take();
    esp_err_t result = ESP_OK;
    bool sync_started=false;
    if (atomic_load(&scratch_active) || stream_fd >= 0) {
        result = ESP_ERR_INVALID_STATE;
        goto done;
    }
    if(!sync_source_begin()) {result=ESP_ERR_INVALID_STATE;goto done;}
    sync_started=true;
    result=stop_reader_locked();
    if(result!=ESP_OK) goto done;
    if(!pcm_retire_quiescent()) {result=ESP_ERR_INVALID_STATE;goto done;}
    atomic_store(&stream_paused,true);
    djlink_audio_mp3_close(stream_mp3);
    stream_mp3 = NULL;
    stream_mp3_path[0] = '\0';
    invalidate_hotcues();
    atomic_store(&hotcue_pending, false);
    atomic_store(&stream_position, 0);
    invalidate_stream_anchor();
    atomic_store(&stream_duration, 0);
    atomic_store(&stream_source_fault, false);
done:
    if(sync_started) sync_source_commit(false);
    control_lifecycle_give();
    return result;
}

static esp_err_t replace_mp3(const char *path,bool seek,unsigned target,bool cue_return,int beat_direction)
{
    if(!path || strlen(path)>=sizeof(stream_mp3_path)) return ESP_ERR_INVALID_ARG;
    if(stream_fd>=0 || !stream_lifecycle_mutex) return ESP_ERR_INVALID_STATE;
    uint32_t called_us=(uint32_t)esp_timer_get_time();
    int64_t diagnostic_began=djlink_load_diag_now();
    control_lifecycle_take();
    djlink_load_diag_add(LD_MUTEX,djlink_load_diag_now()-diagnostic_began);
    esp_err_t result=ESP_ERR_INVALID_STATE;
    bool sync_started=false;
    if(atomic_load(&scratch_active)) goto done;
    if(seek) {
        if(!atomic_load(&stream_mp3_ready) || atomic_load(&stream_source_fault)) goto done;
        uint32_t jump_target=target;
        if(beat_direction && !djlink_audio_mp3_beat_jump(stream_mp3,atomic_load(&stream_position),beat_direction,&jump_target)) {result=ESP_ERR_NOT_FOUND;goto done;}
        target=jump_target;
        if(target>=atomic_load(&stream_duration)) {result=ESP_ERR_NOT_FOUND;goto done;}
        if(cue_return) atomic_store(&stream_paused,true);
        result=pcm_request_at_locked(DJLINK_CACHED_JUMP,target,called_us);
        if(result==ESP_OK) {djlink_audio_hotcue_repeat_close(&hotcue_repeat);invalidate_stream_anchor();}
        goto done;
    }
    if(!sync_source_begin()) goto done;
    sync_started=true;
    diagnostic_began=djlink_load_diag_now();
    result=stop_reader_locked();
    djlink_load_diag_add(LD_STOP,djlink_load_diag_now()-diagnostic_began);
    if(result!=ESP_OK) goto done;
    diagnostic_began=djlink_load_diag_now();
    if(!pcm_retire_quiescent()) {result=ESP_ERR_INVALID_STATE;goto done;}
    djlink_audio_hotcue_repeat_close(&hotcue_repeat);
    atomic_store(&hotcue_command,0);atomic_store(&hotcue_pending,false);
    djlink_audio_mp3_close(stream_mp3);stream_mp3=NULL;
    invalidate_hotcues();atomic_store(&stream_duration,0);
    atomic_store(&stream_rate_request,1000);atomic_store(&stream_rate_request_ppm,DJLINK_RATE_UNITY_PPM);
    djlink_load_diag_add(LD_OLD_CLEANUP,djlink_load_diag_now()-diagnostic_began);
    diagnostic_began=djlink_load_diag_now();
    result=djlink_audio_mp3_open_finite(path,&stream_mp3);
    djlink_load_diag_add(LD_OPEN,djlink_load_diag_now()-diagnostic_began);
    if(result==ESP_OK) {
        memcpy(stream_mp3_path,path,strlen(path)+1);
        diagnostic_began=djlink_load_diag_now();
        djlink_audio_mp3_retire_decoder(stream_mp3);
        djlink_load_diag_add(LD_RETIRE,djlink_load_diag_now()-diagnostic_began);
        diagnostic_began=djlink_load_diag_now();import_hotcues_locked(path);
        djlink_load_diag_add(LD_CUES,djlink_load_diag_now()-diagnostic_began);
        diagnostic_began=djlink_load_diag_now();
        bool initialized=pcm_initialize(0,0,djlink_audio_mp3_duration(stream_mp3));
        djlink_load_diag_add(LD_INIT,djlink_load_diag_now()-diagnostic_began);
        if(!initialized) result=ESP_ERR_INVALID_STATE;
        else {
            diagnostic_began=djlink_load_diag_now();result=start_reader_locked();
            djlink_load_diag_add(LD_WORKER,djlink_load_diag_now()-diagnostic_began);
        }
        if(result!=ESP_OK) {
            if(atomic_load(&pcm_source_live)) {
                if(stop_reader_locked()!=ESP_OK || !pcm_retire_quiescent()) goto failed;
            }
            djlink_audio_mp3_close(stream_mp3);stream_mp3=NULL;
        }
    }
failed:
    atomic_store(&stream_source_fault,result!=ESP_OK);
    if(result==ESP_OK) {
        atomic_store(&stream_origin,0);atomic_store(&stream_position,0);atomic_store(&stream_paused,true);
        atomic_store(&stream_mp3_ready,true);atomic_store(&pcm_suspended,false);
        if(atomic_load(&output_parked)) atomic_store(&output_park,false);
        invalidate_stream_anchor();
    }
done:
    if(sync_started) sync_source_commit(result==ESP_OK && stream_mp3 && atomic_load(&stream_mp3_ready));
    control_lifecycle_give();return result;
}

esp_err_t djlink_audio_output_select_mp3(const char *path)
{
    if (!stream_mode) return start_external_stream(path, true, true);
    return replace_mp3(path, false, 0, false, 0);
}

esp_err_t djlink_audio_output_seek_mp3(unsigned target_frame)
{
    if (!stream_mode) return ESP_ERR_INVALID_STATE;
    return replace_mp3(stream_mp3_path, true, target_frame, false, 0);
}

esp_err_t djlink_audio_output_beat_jump(int direction)
{
    if (direction!=-1 && direction!=1) return ESP_ERR_INVALID_ARG;
    if (!stream_mode) return ESP_ERR_INVALID_STATE;
    uint32_t called=(uint32_t)esp_timer_get_time();
    control_lifecycle_take();
    esp_err_t result=pcm_beat_request_locked(direction,called);
    control_lifecycle_give();return result;
}

esp_err_t djlink_audio_output_cue_return(unsigned target_frame)
{
    if (!stream_mode) return ESP_ERR_INVALID_STATE;
    return replace_mp3(stream_mp3_path, true, target_frame, true, 0);
}

bool djlink_audio_output_capture_position(uint32_t *position)
{
    if (!position || !atomic_load(&stream_mp3_ready) || atomic_load(&stream_source_fault) ||
        atomic_load(&picola_fault) || atomic_load(&scratch_active)) return false;
    *position = atomic_load(&stream_position);
    return atomic_load(&stream_mp3_ready);
}

static esp_err_t hotcue_set(unsigned slot, bool captured, uint32_t position, unsigned divisor)
{
    if (slot >= DJLINK_AUDIO_HOTCUE_SLOTS) return ESP_ERR_INVALID_ARG;
    if (divisor != 0 && divisor != 1 && divisor != 2 && divisor != 4 && divisor != 8) return ESP_ERR_INVALID_ARG;
    if (!stream_mode || !stream_lifecycle_mutex) return ESP_ERR_INVALID_STATE;
    control_lifecycle_take();
    esp_err_t result = ESP_ERR_INVALID_STATE;
    int64_t began = esp_timer_get_time();
    uint32_t target = 0, raw_position = 0;
    bool quantized = false;
    if (atomic_load(&scratch_active)) goto done;
    if (!atomic_load(&stream_mp3_ready) || atomic_load(&stream_source_fault) || atomic_load(&picola_fault)) goto done;
    if (!djlink_audio_mp3_indexed(stream_mp3)) { result = ESP_ERR_NOT_SUPPORTED; goto done; }
    unsigned duration = djlink_audio_mp3_duration(stream_mp3);
    if (!duration) goto done;
    target = captured ? position : atomic_load(&stream_position) % duration;
    if (target >= duration) { result = ESP_ERR_INVALID_ARG; goto done; }
    raw_position = target;
    if (divisor) quantized = djlink_audio_mp3_quantize(stream_mp3, target, divisor, &target);
    djlink_audio_hotcue_repeat_close(&hotcue_repeat);
    atomic_fetch_add(&hotcue_revision,1);
    atomic_store(&hotcue_positions[slot],target);
    atomic_fetch_or(&hotcue_mask,1U<<slot);
    atomic_fetch_add(&hotcue_revision,1);result=ESP_OK;

done:
    ESP_LOGW(tag, "hotcue_set_position,v1,slot=%u,captured=%u,input=%u,target=%u,delta_frames=%lld,divisor=%u,quantized=%u",
        slot + 1, captured, (unsigned)raw_position, (unsigned)target,
        (long long)target - raw_position, divisor, quantized);
    ESP_LOGW(tag, "hotcue_set,v2,slot=%u,target=%u,prepare_us=%lld,result=%s", slot + 1, (unsigned)target, (long long)(esp_timer_get_time() - began), esp_err_to_name(result));
    control_lifecycle_give();
    return result;
}

esp_err_t djlink_audio_output_hotcue_set(unsigned slot) { return hotcue_set(slot, false, 0, 0); }
esp_err_t djlink_audio_output_hotcue_set_at(unsigned slot, uint32_t position, unsigned divisor)
{
    return hotcue_set(slot, true, position, divisor);
}

esp_err_t djlink_audio_output_hotcue_clear(unsigned slot)
{
    if (slot >= DJLINK_AUDIO_HOTCUE_SLOTS) return ESP_ERR_INVALID_ARG;
    if (!stream_mode || !stream_lifecycle_mutex) return ESP_ERR_INVALID_STATE;
    control_lifecycle_take();
    djlink_audio_hotcue_repeat_close(&hotcue_repeat);
    atomic_fetch_add(&hotcue_revision,1);atomic_fetch_and(&hotcue_mask,~(1U<<slot));
    atomic_store(&hotcue_positions[slot],0);atomic_fetch_add(&hotcue_revision,1);
    control_lifecycle_give();
    return ESP_OK;
}

esp_err_t djlink_audio_output_hotcue_go(unsigned slot)
{
    return djlink_audio_output_hotcue_go_at(slot, 0, 0, 0);
}

esp_err_t djlink_audio_output_hotcue_go_at(unsigned slot, uint32_t position, unsigned divisor, uint32_t touch_ms)
{
    if (slot >= DJLINK_AUDIO_HOTCUE_SLOTS) return ESP_ERR_INVALID_ARG;
    if (!stream_mode || !stream_lifecycle_mutex) return ESP_ERR_INVALID_STATE;
    control_lifecycle_take();
    esp_err_t result=ESP_ERR_INVALID_STATE;
    if(atomic_load(&scratch_active) || !atomic_load(&stream_mp3_ready) || atomic_load(&stream_source_fault) || atomic_load(&picola_fault)) goto done;
    if(!(atomic_load(&hotcue_mask)&(1U<<slot))) {result=ESP_ERR_NOT_FOUND;goto done;}
    if(!audio_task_handle || !atomic_load(&output_backend) || atomic_load(&output_park)) goto done;
    hotcue_origin=atomic_load(&hotcue_positions[slot]);hotcue_slot=slot;hotcue_repeat_allowed=divisor==0;
    hotcue_scheduled=false;hotcue_trigger=0;
    if(divisor && !atomic_load(&stream_paused)) {
        uint32_t current=atomic_load(&stream_position),candidate;
        uint64_t earliest=(uint64_t)current+2ULL*AUDIO_DMA_FRAMES*atomic_load(&stream_rate_request_ppm)/1000000+1;
        if(earliest<=UINT32_MAX) {
            uint32_t requested=position<earliest?(uint32_t)earliest:position;
            if(djlink_audio_mp3_grid_after(stream_mp3,requested,divisor,&candidate)) {
                uint32_t available=atomic_load(&pcm_ahead_frames);
                if((uint64_t)(candidate-current)+4096<available) {hotcue_trigger=candidate;hotcue_scheduled=true;}
            }
        }
    }
    djlink_audio_hotcue_repeat_close(&hotcue_repeat);
    (void)djlink_audio_beat_jump_submit(&pcm_beat,0,(uint32_t)esp_timer_get_time());
    atomic_store_explicit(&hotcue_command,1,memory_order_release);
    while(atomic_load_explicit(&hotcue_command,memory_order_acquire)==1) vTaskDelay(1);
    result=atomic_load(&hotcue_command)==2?ESP_OK:ESP_ERR_INVALID_STATE;
    atomic_store(&hotcue_command,0);
    ESP_LOGI("djlink_hotcue","hotcue_go,v2,slot=%u,target=%u,divisor=%u,scheduled=%u,trigger=%u,touch_ms=%u,result=%s",
        slot+1,(unsigned)hotcue_origin,divisor,hotcue_scheduled,(unsigned)hotcue_trigger,(unsigned)touch_ms,esp_err_to_name(result));
done:
    control_lifecycle_give();return result;
}

static djlink_phase_mailbox_t *phase_mailbox;
bool djlink_audio_output_operation(djlink_operation_command_t c)
{
    if(c.stage==DJLINK_OP_BEGIN) djlink_audio_output_phase_cancel();
    return djlink_operation_stream_command(&operation_stream,c);
}
bool djlink_audio_output_operation_event(djlink_operation_event_t *e)
{return djlink_operation_stream_pop(&operation_stream,e);}
djlink_operation_view_t djlink_audio_output_operation_view(uint32_t *parent)
{
    portENTER_CRITICAL(&stream_anchor_lock);
    djlink_operation_view_t v=operation_stream.view;
    if(parent) *parent=operation_stream.active_parent?operation_stream.active_parent:operation_stream.scratch_parent;
    portEXIT_CRITICAL(&stream_anchor_lock);
    return v;
}
void djlink_audio_output_operation_intent(uint32_t parent,uint32_t token)
{
    portENTER_CRITICAL(&stream_anchor_lock);
    operation_stream.intent_parent=parent;operation_stream.intent_token=token;
    portEXIT_CRITICAL(&stream_anchor_lock);
}
bool djlink_audio_output_operation_reset(uint32_t current)
{if(current>=UINT32_MAX-1) return false;atomic_store(&operation_reset_request,current+1);return true;}
bool djlink_audio_output_phase_register(djlink_audio_phase_hook_t hook,void *context,djlink_phase_mailbox_t *mailbox)
{
    if(audio_task_handle || tx_channel || phase_hook || !hook || !mailbox) return false;
    phase_hook=hook;phase_hook_context=context;phase_mailbox=mailbox;return true;
}
bool djlink_audio_output_phase_submit(const djlink_sync_v3_t *f)
{return phase_mailbox && djlink_phase_mailbox_send(phase_mailbox,f);}
bool djlink_audio_output_phase_submit_detail(const djlink_sync_v3_t *f,const djlink_phase_detail_t *d)
{return phase_mailbox && djlink_phase_mailbox_send_detail(phase_mailbox,f,d);}
void djlink_audio_output_phase_cancel(void)
{if(phase_mailbox) (void)djlink_phase_mailbox_cancel(phase_mailbox);}
bool djlink_audio_output_phase_result(djlink_sync_v3_t *f)
{return phase_mailbox && djlink_phase_mailbox_result(phase_mailbox,f);}
bool djlink_audio_output_phase_result_detail(djlink_sync_v3_t *f,djlink_phase_detail_t *d)
{return phase_mailbox && djlink_phase_mailbox_result_detail(phase_mailbox,f,d);}
