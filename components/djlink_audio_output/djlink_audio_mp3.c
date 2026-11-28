#include "djlink_audio_mp3.h"
#include "djlink_load_diag.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "djlink_audio_resample.h"
#include "djlink_audio_seek.h"
#include "djlink_audio_mp3_index.h"
#include "djlink_audio_mp3_pvbr.h"
#include "djlink_storage_probe.h"
#include "rekordbox_anlz.h"
#include "djlink_rekordbox_analysis.h"
#include "esp_audio_simple_dec.h"
#include "esp_mp3_dec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#ifdef CONFIG_DJLINK_LOAD_DIAGNOSTICS
/* Fixed counters owned exclusively by the GUI loader. Other tasks never mutate them. */
static _Atomic(TaskHandle_t) load_owner;
static int64_t load_values[LD_COUNT], load_began;
static uint32_t load_id, load_generation, load_track, load_submitted;
int64_t djlink_load_diag_now(void)
{
    return atomic_load(&load_owner) == xTaskGetCurrentTaskHandle() ? esp_timer_get_time() : 0;
}
void djlink_load_diag_add(unsigned field, int64_t value)
{
    if (field < LD_COUNT && djlink_load_diag_now()) load_values[field] += value;
}
void djlink_load_diag_begin(uint32_t id,uint32_t generation,uint32_t track,uint32_t submitted_ms)
{
    TaskHandle_t empty = NULL;
    if (!atomic_compare_exchange_strong(&load_owner,&empty,xTaskGetCurrentTaskHandle())) return;
    memset(load_values,0,sizeof(load_values));
    load_id=id;load_generation=generation;load_track=track;load_submitted=submitted_ms;
    load_began=esp_timer_get_time();
}
void djlink_load_diag_end(int result)
{
    if (!djlink_load_diag_now()) return;
    int64_t end=esp_timer_get_time();
    static const char *names[LD_COUNT]={"mutex_us","stop_us","retire_us","open_us","cues_us","init_us","worker_us",
        "analysis_us","pvbr_us","dji_us","probe_us","open_attempts","pvbr_attempts","pvbr_ok","dji_attempts","dji_ok",
        "headers","reads","bytes","read_us","seeks","seek_us","delays","delay_us","old_cleanup_us","crc_us","finite_decode_us","route","managed_attempts","managed_ok","managed_index_bytes"};
    char record[1024];
    int used=snprintf(record,sizeof(record),"load,v1,id=%lu,generation=%lu,track=%lu,result=%d,total_us=%lld,submit_to_end_ms=%lu",
        (unsigned long)load_id,(unsigned long)load_generation,(unsigned long)load_track,result,(long long)(end-load_began),
        (unsigned long)((uint32_t)(end/1000)-load_submitted));
    /* One UART record, after measured work and completion publication. */
    for(unsigned i=0;i<LD_COUNT && used>0 && (size_t)used<sizeof(record);++i) {
        int count=snprintf(record+used,sizeof(record)-(size_t)used,",%s=%lld",names[i],(long long)load_values[i]);
        if(count<0) break;
        used+=count;
    }
    ESP_LOGI("djlink_load","%s",record);
    atomic_store(&load_owner,NULL);
}
#endif

#define MP3_CACHE_BYTES (256U * 1024U)
#define MP3_FEED_BYTES 4096U
#define MP3_PCM_BYTES 4608U
#define MP3_RUN_BUDGET_US 4000

typedef struct {
    djlink_mp3_index_t view;
    uint8_t *data;
    djlink_mp3_pvbr_t *pvbr;
    unsigned references, file_bytes;
    djlink_library_token_t token; /* nonzero generation selects strict prepared mode */
} mp3_index_owner_t;

typedef struct {
    anlz_metadata_t metadata;
    unsigned references;
    bool grid_ordered;
} mp3_analysis_owner_t;

typedef enum {
    MP3_INDEX_SHARED,
    MP3_INDEX_PVBR_FIRST,
    MP3_INDEX_DJI_ONLY,
    MP3_INDEX_PREPARED,
} mp3_index_load_t;

typedef struct {
    uint8_t feed[MP3_FEED_BYTES];
    int16_t pcm[MP3_PCM_BYTES / 2];
    int16_t stereo[2048 * 2];
} mp3_work_buffers_t;

_Static_assert(sizeof(mp3_work_buffers_t) == 16896, "MP3 scratch buffer size must remain bounded");

struct djlink_audio_mp3 {
    int fd;
    uint8_t *cache;
    mp3_work_buffers_t *work;
    size_t feed_length, feed_offset;
    size_t primed_frames;
    unsigned file_size, file_read;
    unsigned read_limit, frame_cursor, warm_limit, good_frames;
    mp3_index_owner_t *index;
    mp3_analysis_owner_t *analysis;
    uint32_t *phase_frames;
    uint32_t phase_count,phase_duration;
    atomic_uint written, consumed;
    atomic_uint read_bytes, read_max_us, decode_max_us, loops, errors;
    atomic_bool eof, fault, stop;
    bool decoded_this_pass;
    bool finite;
    uint32_t pass_frames;
    atomic_uint duration;
    unsigned preview_start, preview_end, preview_duration, preview_width, preview_count;
    bool preview_cached, preview_valid;
    uint8_t preview_columns[ANLZ_DISPLAY_COLUMNS_MAX];
    djlink_audio_grid_t beatgrid;
    int64_t last_decode_block_us;
    esp_audio_simple_dec_handle_t decoder;
    esp_audio_simple_dec_info_t format;
    djlink_audio_resample_t resample;
    TaskHandle_t reader;
    SemaphoreHandle_t stopped;
};

static const char *tag = "djlink_audio";
static bool registered;

bool djlink_audio_mp3_preview(const djlink_audio_mp3_t *source, unsigned width, unsigned char columns[416], unsigned *count)
{
    return anlz_waveform_preview(source && source->analysis ? &source->analysis->metadata : NULL, width, columns, count);
}

bool djlink_audio_mp3_zoomable(const djlink_audio_mp3_t *source)
{
    return source && source->index && source->analysis && source->analysis->metadata.waveform_high &&
        source->analysis->metadata.waveform_high_len && source->analysis->metadata.waveform_span_ms;
}

static bool build_window(const djlink_audio_mp3_t *source, unsigned start, unsigned end, unsigned width, unsigned char columns[416], unsigned *count)
{
    *count = 0;
    if (!start && end == 10000) return djlink_audio_mp3_preview(source, width, columns, count);
    memset(columns, 0, ANLZ_DISPLAY_COLUMNS_MAX);
    if (start >= end || end > 10000 || !djlink_audio_mp3_zoomable(source)) return false;
    uint32_t duration = atomic_load(&source->duration);
    if (!duration) return false;
    const mp3_index_owner_t *index = source->index;
    unsigned metadata_frames = index->pvbr ? index->pvbr->metadata_frames : (index->data[56] & 1);
    uint32_t first_ms, last_ms;
    if (!djlink_audio_analysis_time_ms((uint32_t)((uint64_t)(duration - 1) * start / 10000), index->view.rate, metadata_frames, &first_ms) ||
        !djlink_audio_analysis_time_ms((uint32_t)((uint64_t)(duration - 1) * end / 10000), index->view.rate, metadata_frames, &last_ms)) return false;
    const anlz_metadata_t *meta = &source->analysis->metadata;
    return anlz_waveform_window(meta, first_ms, last_ms, width, columns, count);
}

static void build_grid(djlink_audio_mp3_t *source, unsigned start, unsigned end, unsigned duration)
{
    source->beatgrid = (djlink_audio_grid_t){0};
    if (!source->analysis || !source->index || !duration || start >= end || end > 10000) return;
    const mp3_index_owner_t *index = source->index;
    unsigned metadata_frames = index->pvbr ? index->pvbr->metadata_frames : (index->data[56] & 1);
    uint32_t first = (uint32_t)((uint64_t)(duration - 1) * start / 10000);
    uint32_t last = (uint32_t)((uint64_t)(duration - 1) * end / 10000);
    djlink_audio_grid_window(&source->analysis->metadata, source->analysis->grid_ordered,
        index->view.rate, metadata_frames, duration, first, last, &source->beatgrid);
}

void djlink_audio_mp3_grid(const djlink_audio_mp3_t *source, djlink_audio_grid_t *grid)
{
    *grid = source ? source->beatgrid : (djlink_audio_grid_t){0};
}

esp_err_t djlink_audio_mp3_prepare_phase_grid(djlink_audio_mp3_t *s,uint32_t generation,
    uint32_t epoch,djlink_audio_phase_grid_t *out)
{
    if(!s || !out || !generation || generation==UINT32_MAX || !epoch || epoch==UINT32_MAX) return ESP_ERR_INVALID_ARG;
    if(s->decoder || s->reader || s->fd>=0) return ESP_ERR_INVALID_STATE;
    uint32_t duration=atomic_load(&s->duration);
    if(s->phase_frames) {
        if(duration!=s->phase_duration) return ESP_ERR_INVALID_STATE;
        *out=(djlink_audio_phase_grid_t){s->phase_frames,s->phase_count,duration,generation,epoch};return ESP_OK;
    }
    if(!s->index || !s->analysis || !s->analysis->grid_ordered || !s->analysis->metadata.beats || duration<2) return ESP_ERR_NOT_SUPPORTED;
    const anlz_metadata_t *metadata=&s->analysis->metadata;
    uint32_t count=metadata->beat_count;
    if(count<2 || count>DJLINK_PHASE_GRID_MAX) return ESP_ERR_NOT_SUPPORTED;
    uint32_t *frames=heap_caps_malloc((size_t)count*sizeof(*frames),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!frames) return ESP_ERR_NO_MEM;
    unsigned rate=s->index->view.rate;
    unsigned skipped=s->index->pvbr?s->index->pvbr->metadata_frames:(s->index->data[56]&1);
    djlink_audio_phase_grid_t view;
    bool valid=true;
    for(uint32_t i=0;i<count;i++) if(!djlink_audio_hotcue_import_position(metadata->beats[i].time_ms,rate,skipped,duration,&frames[i])) {valid=false;break;}
    if(!valid || !djlink_audio_phase_grid_init(&view,frames,count,duration,generation,epoch)) {
        heap_caps_free(frames);return ESP_ERR_NOT_SUPPORTED;
    }
    s->phase_frames=frames;s->phase_count=count;s->phase_duration=duration;
    *out=view;return ESP_OK;
}

bool djlink_audio_mp3_quantize_available(const djlink_audio_mp3_t *source)
{
    if (!source || !source->analysis || !source->analysis->grid_ordered || !source->index) return false;
    const mp3_index_owner_t *index = source->index;
    unsigned metadata_frames = index->pvbr ? index->pvbr->metadata_frames : (index->data[56] & 1);
    uint32_t target;
    return djlink_audio_grid_quantize(&source->analysis->metadata, true, index->view.rate,
        metadata_frames, atomic_load(&source->duration), 0, 1, &target);
}

bool djlink_audio_mp3_quantize(const djlink_audio_mp3_t *source, uint32_t position, unsigned divisor, uint32_t *target)
{
    if (!target) return false;
    *target = position;
    if (!djlink_audio_mp3_quantize_available(source)) return false;
    const mp3_index_owner_t *index = source->index;
    unsigned metadata_frames = index->pvbr ? index->pvbr->metadata_frames : (index->data[56] & 1);
    const anlz_metadata_t *meta = &source->analysis->metadata;
    bool applied = djlink_audio_grid_quantize(meta, true, index->view.rate,
        metadata_frames, atomic_load(&source->duration), position, divisor, target);
    unsigned lower = 0, upper = meta->beat_count;
    while (lower < upper) {
        unsigned middle = lower + (upper - lower) / 2;
        uint32_t frame = 0;
        if (djlink_audio_hotcue_import_position(meta->beats[middle].time_ms, index->view.rate,
                metadata_frames, UINT32_MAX, &frame) && frame <= position) lower = middle + 1;
        else upper = middle;
    }
    uint32_t left = 0, right = 0;
    if (lower) (void)djlink_audio_hotcue_import_position(meta->beats[lower - 1].time_ms,
        index->view.rate, metadata_frames, UINT32_MAX, &left);
    if (lower < meta->beat_count) (void)djlink_audio_hotcue_import_position(meta->beats[lower].time_ms,
        index->view.rate, metadata_frames, UINT32_MAX, &right);
    ESP_LOGW(tag, "hotcue_grid,v1,input=%u,target=%u,divisor=%u,applied=%u,rate=%u,metadata_frames=%u,left_valid=%u,left_ms=%u,left_frame=%u,right_valid=%u,right_ms=%u,right_frame=%u",
        (unsigned)position, (unsigned)*target, divisor, applied, index->view.rate, metadata_frames,
        lower != 0, lower ? (unsigned)meta->beats[lower - 1].time_ms : 0, (unsigned)left,
        lower < meta->beat_count, lower < meta->beat_count ? (unsigned)meta->beats[lower].time_ms : 0, (unsigned)right);
    return applied;
}

bool djlink_audio_mp3_grid_after(const djlink_audio_mp3_t *source, uint32_t position, unsigned divisor, uint32_t *target)
{
    if (!target || !djlink_audio_mp3_quantize_available(source)) return false;
    const mp3_index_owner_t *index = source->index;
    unsigned metadata_frames = index->pvbr ? index->pvbr->metadata_frames : (index->data[56] & 1);
    return djlink_audio_grid_after(&source->analysis->metadata, true, index->view.rate,
        metadata_frames, atomic_load(&source->duration), position, divisor, target);
}
bool djlink_audio_mp3_nearest_beat(const djlink_audio_mp3_t *source,uint32_t position,uint32_t *target)
{
    if (!target || !djlink_audio_mp3_quantize_available(source)) return false;
    const mp3_index_owner_t *index=source->index;
    unsigned metadata_frames=index->pvbr?index->pvbr->metadata_frames:(index->data[56]&1);
    return djlink_audio_grid_quantize(&source->analysis->metadata,true,index->view.rate,
        metadata_frames,atomic_load(&source->duration),position,1,target);
}

static bool observation_beat(const djlink_audio_mp3_t *s,uint32_t i,uint32_t *frame)
{
    const mp3_index_owner_t *index=s->index;
    unsigned skipped=index->pvbr?index->pvbr->metadata_frames:(index->data[56]&1);
    return djlink_audio_hotcue_import_position(s->analysis->metadata.beats[i].time_ms,index->view.rate,
        skipped,atomic_load(&s->duration),frame);
}
static bool observation_grid_phase(const djlink_audio_mp3_t *s,djlink_rate_observation_t *o)
{
    if(!s || !o || !o->valid) return false;
    o->phase_valid=false;
    uint32_t duration=atomic_load(&s->duration);
    if(s->phase_frames && duration==s->phase_duration) {
        djlink_audio_phase_grid_t g={s->phase_frames,s->phase_count,duration,o->source_epoch,o->transport_epoch};
        return djlink_audio_observation_phase(o,&g);
    }
    if(!s->index || !s->analysis || !s->analysis->grid_ordered || !s->analysis->metadata.beats ||
       s->analysis->metadata.beat_count<2) return false;
    uint32_t lo=0,hi=s->analysis->metadata.beat_count-1,frames[2],mid_frame;
    if(!observation_beat(s,lo,&frames[0]) || !observation_beat(s,hi,&frames[1]) ||
       o->source_micro<(uint64_t)frames[0]*1000000 || o->source_micro>=(uint64_t)frames[1]*1000000) return false;
    while(hi-lo>1) {
        uint32_t mid=lo+(hi-lo)/2;
        if(!observation_beat(s,mid,&mid_frame)) return false;
        if((uint64_t)mid_frame*1000000<=o->source_micro) lo=mid;else hi=mid;
    }
    if(!observation_beat(s,lo,&frames[0]) || !observation_beat(s,hi,&frames[1]) || frames[1]<=frames[0]) return false;
    djlink_audio_phase_grid_t g={frames,2,duration,o->source_epoch,o->transport_epoch};
    return djlink_audio_observation_phase(o,&g);
}

bool djlink_audio_mp3_observation_phase(const djlink_audio_mp3_t *s,djlink_rate_observation_t *o)
{
    if(!observation_grid_phase(s,o)) return false;
    /* Grid spacing defines phase geometry; its millisecond rounding is not tempo. */
    unsigned bpm=djlink_audio_mp3_bpm_at(s,(uint32_t)(o->source_micro/1000000));
    o->bpm_x100=bpm;
    if(!bpm) {o->phase_valid=false;o->phase_q32=0;return false;}
    return true;
}

static bool sync_beat_read(void *ctx,uint32_t n,uint32_t *ms,uint32_t *bpm)
{
    const anlz_metadata_t *m=ctx;
    if(n>=m->beat_count) return false;
    *ms=m->beats[n].time_ms;*bpm=m->beats[n].bpm_x100;return true;
}
djlink_sync_metadata_t *djlink_audio_mp3_sync_metadata(const djlink_audio_mp3_t *s,uint32_t id,uint32_t epoch)
{
    if(!s || !s->index || !s->analysis || !s->analysis->grid_ordered || !s->analysis->metadata.beats) return NULL;
    const mp3_index_owner_t *index=s->index;
    size_t bytes=djlink_sync_metadata_bytes(s->analysis->metadata.beat_count);
    if(!bytes) return NULL;
    djlink_sync_metadata_t *m=heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!m) {ESP_LOGW(tag,"sync_metadata_unavailable reason=oom bytes=%u",(unsigned)bytes);return NULL;}
    unsigned skip=index->pvbr?index->pvbr->metadata_frames:(index->data[56]&1);
    if(!djlink_sync_metadata_build(m,bytes,s->analysis->metadata.beat_count,atomic_load(&s->duration),
        index->view.rate,skip,id,epoch,sync_beat_read,&s->analysis->metadata)) {heap_caps_free(m);return NULL;}
    return m;
}

bool djlink_audio_mp3_beat_jump(const djlink_audio_mp3_t *source,uint32_t position,int direction,uint32_t *target)
{
    if (!target || !djlink_audio_mp3_quantize_available(source)) return false;
    const mp3_index_owner_t *index=source->index;
    unsigned metadata_frames=index->pvbr?index->pvbr->metadata_frames:(index->data[56]&1);
    return djlink_audio_grid_jump(&source->analysis->metadata,true,index->view.rate,
        metadata_frames,atomic_load(&source->duration),position,direction,target);
}

bool djlink_audio_mp3_window(djlink_audio_mp3_t *source, unsigned start, unsigned end, unsigned width, unsigned char columns[416], unsigned *count)
{
    if (!columns || !count) return false;
    *count = 0;
    if (!source) { memset(columns, 0, ANLZ_DISPLAY_COLUMNS_MAX); return false; }
    unsigned duration = atomic_load(&source->duration);
    if (!source->preview_cached || source->preview_start != start || source->preview_end != end || source->preview_duration != duration || source->preview_width != width) {
        source->preview_valid = build_window(source, start, end, width, source->preview_columns, &source->preview_count);
        build_grid(source, start, end, duration);
        source->preview_width = width;
        source->preview_start = start; source->preview_end = end; source->preview_duration = duration;
        source->preview_cached = true;
    }
    memcpy(columns, source->preview_columns, ANLZ_DISPLAY_COLUMNS_MAX);
    *count = source->preview_count;
    return source->preview_valid;
}

unsigned djlink_audio_mp3_bpm_at(const djlink_audio_mp3_t *source, uint32_t position)
{
    if (!source || !source->analysis || !source->analysis->grid_ordered || !source->index) return 0;
    const mp3_index_owner_t *index = source->index;
    unsigned metadata_frames = index->pvbr ? index->pvbr->metadata_frames : (index->data[56] & 1);
    uint32_t time_ms;
    if (!djlink_audio_analysis_time_ms(position, index->view.rate, metadata_frames, &time_ms)) return 0;
    return djlink_rekordbox_bpm_at(&source->analysis->metadata, time_ms);
}

unsigned djlink_audio_mp3_imported_hotcues(const djlink_audio_mp3_t *source,
    uint32_t positions[DJLINK_AUDIO_HOTCUE_SLOTS])
{
    if (!positions) return 0;
    memset(positions, 0, DJLINK_AUDIO_HOTCUE_SLOTS * sizeof(*positions));
    if (!source || !source->analysis || !source->index) return 0;
    const mp3_index_owner_t *index = source->index;
    unsigned metadata_frames = index->pvbr ? index->pvbr->metadata_frames : (index->data[56] & 1);
    _Static_assert(DJLINK_AUDIO_HOTCUE_SLOTS == ANLZ_MAX_CUES, "Hot Cue slot counts must match");
    uint32_t time_ms[ANLZ_MAX_CUES];
    unsigned candidates = djlink_rekordbox_hotcue_points(&source->analysis->metadata, time_ms);
    unsigned mask = 0;
    for (unsigned slot = 0; slot < DJLINK_AUDIO_HOTCUE_SLOTS; slot++) {
        if (!(candidates & (1U << slot))) continue;
        uint32_t position;
        if (!djlink_audio_hotcue_import_position(time_ms[slot], index->view.rate, metadata_frames,
            djlink_mp3_index_duration(&index->view), &position)) continue;
        positions[slot] = position;
        mask |= 1U << slot;
    }
    return mask;
}

static void block_for_budget(int64_t *last_block_us)
{
    if (esp_timer_get_time() - *last_block_us >= MP3_RUN_BUDGET_US) {
        int64_t diagnostic_began=djlink_load_diag_now();
        vTaskDelay(1);
        *last_block_us = esp_timer_get_time();
        djlink_load_diag_add(LD_DELAYS,1);
        djlink_load_diag_add(LD_DELAY_US,*last_block_us-diagnostic_began);
    }
}

static void update_max(atomic_uint *maximum, unsigned value)
{
    unsigned previous = atomic_load(maximum);
    while (value > previous && !atomic_compare_exchange_weak(maximum, &previous, value)) {}
}

static void cache_reader(void *argument)
{
    djlink_audio_mp3_t *source = argument;
    int64_t last_block_us = esp_timer_get_time();
    while (!atomic_load(&source->stop)) {
        block_for_budget(&last_block_us);
        unsigned written = atomic_load(&source->written);
        unsigned free_bytes = MP3_CACHE_BYTES - (written - atomic_load(&source->consumed));
        if (!free_bytes || atomic_load(&source->eof) || atomic_load(&source->fault)) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
            continue;
        }
        unsigned start = written % MP3_CACHE_BYTES;
        unsigned count = MP3_CACHE_BYTES - start;
        if (count > free_bytes) count = free_bytes;
        if (count > MP3_FEED_BYTES * 4) count = MP3_FEED_BYTES * 4;
        unsigned left = source->read_limit - source->file_read;
        if (count > left) count = left;
        if (!count) {
            atomic_store(&source->eof, true);
            continue;
        }
        int64_t began = esp_timer_get_time();
        ssize_t result = read(source->fd, source->cache + start, count);
        update_max(&source->read_max_us, (unsigned)(esp_timer_get_time() - began));
        if (result <= 0) {
            atomic_fetch_add(&source->errors, 1);
            atomic_store(&source->fault, true);
            continue;
        }
        source->file_read += (unsigned)result;
        atomic_fetch_add(&source->read_bytes, (unsigned)result);
        atomic_store(&source->written, written + (unsigned)result);
        if (source->file_read == source->read_limit) atomic_store(&source->eof, true);
    }
    xSemaphoreGive(source->stopped);
    for (;;) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

static esp_err_t rewind_source(djlink_audio_mp3_t *source)
{
    atomic_store(&source->duration, source->pass_frames);
    if (source->finite) return ESP_ERR_NOT_FOUND;
    unsigned start = source->index ? source->index->view.start : 0;
    if (!source->decoded_this_pass || lseek(source->fd, start, SEEK_SET) < 0 ||
        esp_audio_simple_dec_reset(source->decoder) != ESP_AUDIO_ERR_OK) return ESP_FAIL;
    source->file_read = start;
    source->frame_cursor = source->warm_limit = source->good_frames = 0;
    source->decoded_this_pass = false;
    source->pass_frames = 0;
    source->resample = (djlink_audio_resample_t){0};
    atomic_fetch_add(&source->loops, 1);
    atomic_store(&source->eof, false);
    if (source->reader) xTaskNotifyGive(source->reader);
    return ESP_OK;
}

static esp_err_t indexed_next(djlink_audio_mp3_t *source, const int16_t **samples, size_t *frames)
{
    const djlink_mp3_index_t *index = &source->index->view;
    for (;;) {
        block_for_budget(&source->last_decode_block_us);
        if (atomic_load(&source->fault) || atomic_load(&source->stop)) return ESP_FAIL;
        if (source->frame_cursor == index->frames) {
            while (!atomic_load(&source->eof)) {
                if (atomic_load(&source->fault) || atomic_load(&source->stop)) return ESP_FAIL;
                vTaskDelay(1);
            }
            if (atomic_load(&source->written) != atomic_load(&source->consumed)) return ESP_FAIL;
            esp_err_t result = rewind_source(source);
            if (result != ESP_OK) return result;
        }
        unsigned frame_number = source->frame_cursor;
        unsigned bytes = 4;
        size_t filled = 0;
        while (filled < bytes) {
            block_for_budget(&source->last_decode_block_us);
            if (atomic_load(&source->fault) || atomic_load(&source->stop)) return ESP_FAIL;
            unsigned consumed = atomic_load(&source->consumed);
            unsigned available = atomic_load(&source->written) - consumed;
            if (!available) {
                if (atomic_load(&source->eof)) {
                    if (atomic_load(&source->written) != consumed) continue;
                    return ESP_FAIL;
                }
                vTaskDelay(1);
                continue;
            }
            unsigned start = consumed % MP3_CACHE_BYTES;
            unsigned count = MP3_CACHE_BYTES - start;
            if (count > available) count = available;
            if (count > bytes - filled) count = bytes - filled;
            memcpy(source->work->feed + filled, source->cache + start, count);
            filled += count;
            atomic_store(&source->consumed, consumed + count);
            xTaskNotifyGive(source->reader);
            if (filled == 4) {
                djlink_mp3_frame_t header;
                if (!djlink_mp3_frame_parse(source->work->feed, &header) || header.bytes > sizeof(source->work->feed) ||
                    header.rate != index->rate || header.channels != index->channels) return ESP_ERR_INVALID_RESPONSE;
                bytes = header.bytes;
                if (!source->index->pvbr && bytes != djlink_mp3_index_offset(index, frame_number + 1) -
                    djlink_mp3_index_offset(index, frame_number)) return ESP_ERR_INVALID_RESPONSE;
            }
        }
        djlink_mp3_frame_t header;
        if (!djlink_mp3_frame_parse(source->work->feed, &header) || header.bytes != bytes ||
            header.rate != index->rate || header.channels != index->channels) return ESP_ERR_INVALID_RESPONSE;
        esp_audio_simple_dec_raw_t raw = {.buffer = source->work->feed, .len = bytes};
        esp_audio_simple_dec_out_t decoded = {.buffer = (uint8_t *)source->work->pcm, .len = sizeof(source->work->pcm)};
        int64_t began = esp_timer_get_time();
        esp_audio_err_t result = esp_audio_simple_dec_process(source->decoder, &raw, &decoded);
        update_max(&source->decode_max_us, (unsigned)(esp_timer_get_time() - began));
        source->frame_cursor++;
        if (raw.consumed > bytes) return ESP_FAIL;
        bool complete = (result == ESP_AUDIO_ERR_OK || result == ESP_AUDIO_ERR_CONTINUE || result == ESP_AUDIO_ERR_DATA_LACK) &&
                        raw.consumed == bytes && decoded.decoded_size == 1152 * 2 * index->channels;
        if (!complete) {
            if (frame_number >= source->warm_limit || decoded.decoded_size > sizeof(source->work->pcm) ||
                (result != ESP_AUDIO_ERR_OK && result != ESP_AUDIO_ERR_FAIL && result != ESP_AUDIO_ERR_DATA_LACK &&
                 result != ESP_AUDIO_ERR_CONTINUE)) return ESP_FAIL;
            source->good_frames = 0;
            source->pass_frames = djlink_audio_resample_restart(&source->resample, index->rate, source->frame_cursor * 1152);
            continue;
        }
        esp_audio_simple_dec_info_t info;
        if (esp_audio_simple_dec_get_info(source->decoder, &info) != ESP_AUDIO_ERR_OK ||
            info.sample_rate != index->rate || info.channel != index->channels || info.bits_per_sample != 16) return ESP_FAIL;
        source->format = info;
        size_t count = 0;
        if (!djlink_audio_resample_stereo(&source->resample, index->rate, source->work->pcm, 1152, index->channels,
            source->work->stereo, 2048, &count)) return ESP_FAIL;
        source->decoded_this_pass = true;
        source->good_frames++;
        source->pass_frames += (uint32_t)count;
        *samples = source->work->stereo;
        *frames = count;
        return ESP_OK;
    }
}

esp_err_t djlink_audio_mp3_next(djlink_audio_mp3_t *source, const int16_t **samples, size_t *frames)
{
    if (!source || !samples || !frames) return ESP_ERR_INVALID_ARG;
    if (!source->decoder || !source->work) return ESP_ERR_INVALID_STATE;
    if (source->primed_frames) {
        *samples = source->work->stereo;
        *frames = source->primed_frames;
        source->primed_frames = 0;
        return ESP_OK;
    }
    if (source->index) return indexed_next(source, samples, frames);
    for (;;) {
        block_for_budget(&source->last_decode_block_us);
        if (atomic_load(&source->fault) || atomic_load(&source->stop)) return ESP_FAIL;
        if (source->feed_offset == source->feed_length) {
            unsigned consumed = atomic_load(&source->consumed);
            unsigned available = atomic_load(&source->written) - consumed;
            source->feed_offset = source->feed_length = 0;
            if (available) {
                unsigned start = consumed % MP3_CACHE_BYTES;
                unsigned count = MP3_CACHE_BYTES - start;
                if (count > available) count = available;
                if (count > MP3_FEED_BYTES) count = MP3_FEED_BYTES;
                memcpy(source->work->feed, source->cache + start, count);
                source->feed_length = count;
                atomic_store(&source->consumed, consumed + count);
                if (source->reader) xTaskNotifyGive(source->reader);
            } else if (!atomic_load(&source->eof)) {
                vTaskDelay(1);
                source->last_decode_block_us = esp_timer_get_time();
                continue;
            }
        }
        bool last = atomic_load(&source->eof) &&
                    atomic_load(&source->written) == atomic_load(&source->consumed);
        esp_audio_simple_dec_raw_t raw = {.buffer = source->work->feed + source->feed_offset,
            .len = source->feed_length - source->feed_offset, .eos = last};
        esp_audio_simple_dec_out_t decoded = {.buffer = (uint8_t *)source->work->pcm, .len = sizeof(source->work->pcm)};
        int64_t began = esp_timer_get_time();
        esp_audio_err_t result = esp_audio_simple_dec_process(source->decoder, &raw, &decoded);
        update_max(&source->decode_max_us, (unsigned)(esp_timer_get_time() - began));
        if (last && !raw.len && !decoded.decoded_size &&
            (result == ESP_AUDIO_ERR_OK || result == ESP_AUDIO_ERR_DATA_LACK ||
             result == ESP_AUDIO_ERR_CONTINUE || result == ESP_AUDIO_ERR_INVALID_PARAMETER)) {
            esp_err_t rewind_result = rewind_source(source);
            if (rewind_result == ESP_ERR_NOT_FOUND) return rewind_result;
            if (rewind_result != ESP_OK) break;
            continue;
        }
        if (raw.consumed > raw.len || decoded.decoded_size > sizeof(source->work->pcm) ||
            (result != ESP_AUDIO_ERR_OK && result != ESP_AUDIO_ERR_DATA_LACK && result != ESP_AUDIO_ERR_CONTINUE)) break;
        source->feed_offset += raw.consumed;
        if (decoded.decoded_size) {
            esp_audio_simple_dec_info_t info;
            if (esp_audio_simple_dec_get_info(source->decoder, &info) != ESP_AUDIO_ERR_OK ||
                info.bits_per_sample != 16 || (info.channel != 1 && info.channel != 2) ||
                (info.sample_rate != 44100 && info.sample_rate != 48000) ||
                decoded.decoded_size % (2 * info.channel) != 0) break;
            if (source->format.sample_rate && (source->format.sample_rate != info.sample_rate ||
                source->format.channel != info.channel)) break;
            source->format = info;
            size_t count = 0;
            if (!djlink_audio_resample_stereo(&source->resample, info.sample_rate, source->work->pcm,
                decoded.decoded_size / (2 * info.channel), info.channel, source->work->stereo, 2048, &count)) break;
            source->decoded_this_pass = true;
            if (!count) continue;
            if (count > UINT32_MAX - source->pass_frames) break;
            source->pass_frames += (uint32_t)count;
            *samples = source->work->stereo;
            *frames = count;
            return ESP_OK;
        }
        if (!raw.consumed) {
            if (last && !raw.len) {
                esp_err_t rewind_result = rewind_source(source);
                if (rewind_result == ESP_ERR_NOT_FOUND) return rewind_result;
                if (rewind_result != ESP_OK) break;
            } else {
                break;
            }
        }
    }
    atomic_fetch_add(&source->errors, 1);
    atomic_store(&source->fault, true);
    ESP_LOGE(tag, "MP3 decode stopped: invalid/unsupported stream or no progress (need 44.1/48 kHz mono/stereo s16)");
    return ESP_ERR_NOT_SUPPORTED;
}

static void index_release(mp3_index_owner_t *index)
{
    if (index && --index->references == 0) {
        heap_caps_free(index->data);
        heap_caps_free(index->pvbr);
        heap_caps_free(index);
    }
}

static void analysis_release(mp3_analysis_owner_t *analysis)
{
    if (analysis && --analysis->references == 0) {
        anlz_free(&analysis->metadata);
        heap_caps_free(analysis);
    }
}

static mp3_analysis_owner_t *analysis_load(const char *path)
{
    const char *base = djlink_storage_mp3_analysis_path(path);
    if (!base || strncmp(path, "/dj/", 4)) return NULL;
    mp3_analysis_owner_t *analysis = heap_caps_calloc(1, sizeof(*analysis), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!analysis) return NULL;
    analysis->references = 1;
    int64_t began = esp_timer_get_time();
    esp_err_t ext_result;
    esp_err_t result = djlink_rekordbox_analysis_load(base, path + 3, &analysis->metadata, &ext_result);
    if (result != ESP_OK) {
        ESP_LOGW(tag, "mp3_analysis rejected result=%s path=%s", esp_err_to_name(result), base);
        analysis_release(analysis);
        return NULL;
    }
    analysis->grid_ordered = djlink_rekordbox_beatgrid_ordered(&analysis->metadata);
    ESP_LOGI(tag, "mp3_analysis loaded bpm=%u beats=%u hot_cues=%u memory_cues=%u pvbr=%u wave_high=%lu ext=%s load_us=%lld",
        analysis->metadata.bpm, analysis->metadata.beat_count, analysis->metadata.cue_count,
        analysis->metadata.memory_cue_count, (unsigned)analysis->metadata.has_vbr,
        (unsigned long)analysis->metadata.waveform_high_len, esp_err_to_name(ext_result), esp_timer_get_time() - began);
    return analysis;
}

typedef struct {
    djlink_audio_mp3_t *source;
    unsigned start, count;
    int64_t last_block_us;
} mp3_scan_t;

static ssize_t load_read(int fd,void *data,size_t bytes)
{
    int64_t began=djlink_load_diag_now();
    ssize_t result=read(fd,data,bytes);
    int saved_errno=errno;
    djlink_load_diag_add(LD_READS,1);djlink_load_diag_add(LD_BYTES,result>0?result:0);
    djlink_load_diag_add(LD_READ_US,djlink_load_diag_now()-began);
    errno=saved_errno;return result;
}
static off_t load_seek(int fd,off_t offset,int whence)
{
    int64_t began=djlink_load_diag_now();
    off_t result=lseek(fd,offset,whence);
    int saved_errno=errno;
    djlink_load_diag_add(LD_SEEKS,1);djlink_load_diag_add(LD_SEEK_US,djlink_load_diag_now()-began);
    errno=saved_errno;return result;
}

static bool scan_read(void *context, uint32_t offset, void *data, size_t bytes)
{
    djlink_load_diag_add(LD_HEADERS,1);
    mp3_scan_t *scan = context;
    djlink_audio_mp3_t *source = scan->source;
    block_for_budget(&scan->last_block_us);
    if (atomic_load(&source->stop) || offset > source->file_size || bytes > source->file_size - offset) return false;
    if (offset < scan->start || offset - scan->start > scan->count || bytes > scan->count - (offset - scan->start)) {
        scan->start = offset;
        scan->count = source->file_size - offset;
        if (scan->count > 65536) scan->count = 65536;
        if (load_seek(source->fd, offset, SEEK_SET) < 0) return false;
        unsigned filled = 0;
        while (filled < scan->count) {
            block_for_budget(&scan->last_block_us);
            unsigned chunk = scan->count - filled;
            if (chunk > 16384) chunk = 16384;
            ssize_t actual = load_read(source->fd, source->cache + filled, chunk);
            if (actual <= 0) return false;
            filled += (unsigned)actual;
        }
    }
    if (bytes > scan->count - (offset - scan->start)) return false;
    memcpy(data, source->cache + offset - scan->start, bytes);
    return true;
}

static mp3_index_owner_t *pvbr_load(djlink_audio_mp3_t *source)
{
    if (!source->analysis || !source->analysis->metadata.has_vbr) return NULL;
    mp3_index_owner_t *index = heap_caps_calloc(1, sizeof(*index), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!index) return NULL;
    index->references = 1;
    index->pvbr = heap_caps_calloc(1, sizeof(*index->pvbr), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mp3_scan_t scan = {.source = source, .last_block_us = esp_timer_get_time()};
    int64_t began = esp_timer_get_time();
    bool valid = index->pvbr && djlink_mp3_pvbr_build(scan_read, &scan, source->file_size,
        source->analysis->metadata.vbr, index->pvbr);
    if (!valid) {
        ESP_LOGW(tag, "mp3_pvbr rejected scan_us=%lld; trying dji/parser", esp_timer_get_time() - began);
        index_release(index);
        return NULL;
    }
    const djlink_mp3_pvbr_t *pvbr = index->pvbr;
    index->file_bytes = source->file_size;
    index->view = (djlink_mp3_index_t){.rate = pvbr->rate, .channels = pvbr->channels,
        .frames = pvbr->frames, .start = pvbr->start, .end = pvbr->end};
    ESP_LOGI(tag, "mp3_pvbr validated frames=%lu metadata_frames=%lu audio_start=%lu scan_us=%lld",
        (unsigned long)pvbr->frames, (unsigned long)pvbr->metadata_frames, (unsigned long)pvbr->start, esp_timer_get_time() - began);
    return index;
}

static unsigned index_start(const mp3_index_owner_t *index, unsigned frame)
{
    if (!index->pvbr) return djlink_mp3_index_offset(&index->view, frame);
    if (!frame) return index->view.start;
    for (unsigned entry = 0; entry < DJLINK_MP3_PVBR_ENTRIES; entry++) {
        if (index->pvbr->frame_numbers[entry] == frame) return index->pvbr->offsets[entry];
    }
    return UINT32_MAX;
}

static mp3_index_owner_t *index_load(const char *path, djlink_audio_mp3_t *source)
{
    int64_t crc_began=0;
    char sidecar[260];
    if (strlen(path) + 5 > sizeof(sidecar)) return NULL;
    memcpy(sidecar, path, strlen(path));
    memcpy(sidecar + strlen(path), ".dji", 5);
    int fd = open(sidecar, O_RDONLY);
    if (fd < 0) {
        ESP_LOGW(tag, "mp3_index %s; sequential seek errno=%d path=%s", errno == ENOENT ? "missing" : "unavailable", errno, sidecar);
        return NULL;
    }
    mp3_index_owner_t *index = NULL;
    djlink_mp3_index_diagnostic_t diagnostic = {.reason = "stat"};
    unsigned io_offset = 0;
    int io_errno = 0;
    struct stat info = {0};
    if (fstat(fd, &info) != 0) { io_errno = errno; goto done; }
    unsigned maximum_bytes = DJLINK_MP3_INDEX_HEADER + (DJLINK_MP3_INDEX_MAX_FRAMES + 1) * 4;
    if (info.st_size < (int64_t)DJLINK_MP3_INDEX_HEADER || info.st_size > (int64_t)maximum_bytes) {
        diagnostic = (djlink_mp3_index_diagnostic_t){"sidecar_size",
            info.st_size < (int64_t)DJLINK_MP3_INDEX_HEADER ? DJLINK_MP3_INDEX_HEADER : maximum_bytes, (uint32_t)info.st_size};
        goto done;
    }
    diagnostic = (djlink_mp3_index_diagnostic_t){"alloc_internal", sizeof(*index),
        (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)};
    index = heap_caps_calloc(1, sizeof(*index), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!index) goto done;
    index->references = 1;
    index->file_bytes = source->file_size;
    diagnostic = (djlink_mp3_index_diagnostic_t){"alloc_psram", (uint32_t)info.st_size,
        (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)};
    index->data = heap_caps_malloc((size_t)info.st_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!index->data) goto invalid;
    size_t filled = 0;
    while (filled < (size_t)info.st_size) {
        block_for_budget(&source->last_decode_block_us);
        size_t count = (size_t)info.st_size - filled;
        if (count > MP3_FEED_BYTES) count = MP3_FEED_BYTES;
        ssize_t got = load_read(fd, index->data + filled, count);
        if (got <= 0) {
            diagnostic = (djlink_mp3_index_diagnostic_t){"sidecar_read", (uint32_t)count, 0};
            io_offset = (unsigned)filled;
            io_errno = got < 0 ? errno : 0;
            goto invalid;
        }
        filled += (size_t)got;
    }
    if (!djlink_mp3_index_parse_checked(index->data, filled, source->file_size, &index->view, &diagnostic)) goto invalid;
    if (load_seek(source->fd, 0, SEEK_SET) < 0) {
        diagnostic = (djlink_mp3_index_diagnostic_t){"mp3_seek", 0, 0};
        io_errno = errno;
        goto invalid;
    }
    crc_began=djlink_load_diag_now();
    uint32_t crc = 0;
    unsigned left = source->file_size;
    while (left) {
        block_for_budget(&source->last_decode_block_us);
        unsigned count = left < MP3_FEED_BYTES ? left : MP3_FEED_BYTES;
        ssize_t got = load_read(source->fd, source->work->feed, count);
        if (got <= 0) {
            diagnostic = (djlink_mp3_index_diagnostic_t){"mp3_read", count, 0};
            io_offset = source->file_size - left;
            io_errno = got < 0 ? errno : 0;
            goto invalid;
        }
        crc = djlink_mp3_crc32(crc, source->work->feed, (size_t)got);
        left -= (unsigned)got;
    }
    djlink_load_diag_add(LD_CRC,djlink_load_diag_now()-crc_began);crc_began=0;
    if (crc != index->view.file_crc) {
        diagnostic = (djlink_mp3_index_diagnostic_t){"mp3_crc", index->view.file_crc, crc};
        io_offset = source->file_size;
        goto invalid;
    }
    ESP_LOGI(tag, "mp3_index validated frames=%u bytes=%u rate=%u audio_start=%u file_crc=%08lx", index->view.frames,
             (unsigned)info.st_size, index->view.rate, index->view.start, (unsigned long)crc);
    goto done;
invalid:
    if(crc_began) djlink_load_diag_add(LD_CRC,djlink_load_diag_now()-crc_began);
    index_release(index);
    index = NULL;
done:
    close(fd);
    if (!index) {
        ESP_LOGW(tag, "mp3_index_reject,v1,reason=%s,expected=%08lx,actual=%08lx,offset=%u,errno=%d",
                 diagnostic.reason, (unsigned long)diagnostic.expected, (unsigned long)diagnostic.actual, io_offset, io_errno);
        ESP_LOGW(tag, "mp3_index invalid/unavailable; sequential seek path=%s", sidecar);
    }
    return index;
}

static mp3_index_owner_t *prepared_index_load(const char *path,djlink_audio_mp3_t *source,esp_err_t *error)
{
    mp3_index_owner_t *index=heap_caps_calloc(1,sizeof(*index),MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    if(!index){*error=ESP_ERR_NO_MEM;return NULL;}
    index->references=1;index->file_bytes=source->file_size;
    void *data=NULL;size_t bytes=0;
    djlink_load_diag_add(LD_MANAGED_ATTEMPTS,1);
    *error=djlink_storage_library_read_index(path,source->file_size,&data,&bytes,&index->token);
    index->data=data;
    if(*error!=ESP_OK || !djlink_mp3_index_parse(index->data,bytes,source->file_size,&index->view)) {
        if(*error==ESP_OK)*error=ESP_ERR_INVALID_STATE;
        index_release(index);return NULL;
    }
    djlink_load_diag_add(LD_MANAGED_OK,1);djlink_load_diag_add(LD_MANAGED_BYTES,(int64_t)bytes);
    return index;
}

static esp_err_t open_source(const char *path, djlink_audio_mp3_t **result,
    mp3_index_owner_t *shared, mp3_analysis_owner_t *analysis, unsigned start_frame, unsigned warm_limit, mp3_index_load_t load_index)
{
    if (!path || !result) return ESP_ERR_INVALID_ARG;
    *result = NULL;
    if(djlink_storage_library_managed() && (!djlink_storage_library_ready() ||
       (shared && !shared->token.generation) || (!shared && load_index!=MP3_INDEX_PREPARED))) return ESP_ERR_INVALID_STATE;
    djlink_audio_mp3_t *source = heap_caps_calloc(1, sizeof(*source), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!source) return ESP_ERR_NO_MEM;
    source->fd = -1;
    if (analysis) {
        analysis->references++;
        source->analysis = analysis;
    }
    if (shared) {
        shared->references++;
        source->index = shared;
    }
    esp_err_t error = ESP_ERR_NO_MEM;
    source->work = heap_caps_calloc(1, sizeof(*source->work), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!source->work) goto fail;
    source->cache = heap_caps_malloc(MP3_CACHE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    source->stopped = xSemaphoreCreateBinary();
    if (!source->cache || !source->stopped) goto fail;
    struct stat info;
    error = ESP_ERR_NOT_FOUND;
    if (stat(path, &info) != 0 || info.st_size <= 0 || (uint64_t)info.st_size > UINT32_MAX) goto fail;
    source->file_size = (unsigned)info.st_size;
    if(shared && shared->token.generation) {
        error=djlink_storage_library_validate(path,source->file_size,&shared->token);
        if(error!=ESP_OK)goto fail;
    }
    error=ESP_ERR_NOT_FOUND;
    source->fd = open(path, O_RDONLY);
    if (source->fd < 0) goto fail;
    int64_t diagnostic_began=djlink_load_diag_now();
    djlink_load_diag_add(LD_OPEN_ATTEMPTS,1);
    if (!source->analysis && load_index) source->analysis = analysis_load(path);
    djlink_load_diag_add(LD_ANALYSIS,djlink_load_diag_now()-diagnostic_began);
    diagnostic_began=djlink_load_diag_now();
    if (load_index == MP3_INDEX_PVBR_FIRST) {
        djlink_load_diag_add(LD_PVBR_ATTEMPTS,1);source->index = pvbr_load(source);
        djlink_load_diag_add(LD_PVBR_OK,source->index!=NULL);
    }
    djlink_load_diag_add(LD_PVBR,djlink_load_diag_now()-diagnostic_began);
    diagnostic_began=djlink_load_diag_now();
    if(load_index==MP3_INDEX_PREPARED) {
        source->index=prepared_index_load(path,source,&error);
        if(!source->index){djlink_load_diag_add(LD_DJI,djlink_load_diag_now()-diagnostic_began);goto fail;}
    } else if (load_index && !source->index) {
        djlink_load_diag_add(LD_DJI_ATTEMPTS,1);source->index = index_load(path, source);
        djlink_load_diag_add(LD_DJI_OK,source->index!=NULL);
    }
    djlink_load_diag_add(LD_DJI,djlink_load_diag_now()-diagnostic_began);
    error=ESP_ERR_INVALID_STATE;
    if (source->index && source->index->file_bytes != source->file_size) goto fail;
    source->frame_cursor = start_frame;
    source->warm_limit = warm_limit;
    source->read_limit = source->index ? source->index->view.end : source->file_size;
    source->file_read = source->index ? index_start(source->index, start_frame) : 0;
    if (source->file_read > source->read_limit) goto fail;
    if (lseek(source->fd, source->file_read, SEEK_SET) < 0) goto fail;
    if (source->index) {
        source->pass_frames = djlink_audio_resample_restart(&source->resample, source->index->view.rate, start_frame * 1152);
        atomic_store(&source->duration, djlink_mp3_index_duration(&source->index->view));
    }
    error = ESP_FAIL;
    if (!registered) {
        esp_audio_err_t registered_result = esp_mp3_dec_register();
        if (registered_result != ESP_AUDIO_ERR_OK) goto fail;
        registered = true;
    }
    esp_audio_simple_dec_cfg_t config = {.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3, .use_frame_dec = source->index != NULL};
    if (esp_audio_simple_dec_open(&config, &source->decoder) != ESP_AUDIO_ERR_OK) goto fail;
    if (xTaskCreatePinnedToCore(cache_reader, "mp3_file", 4096, source, 4, &source->reader, 0) != pdPASS) {
        source->reader = NULL;
        error = ESP_ERR_NO_MEM;
        goto fail;
    }
    const int16_t *samples;
    size_t frames;
    diagnostic_began=djlink_load_diag_now();
    error = djlink_audio_mp3_next(source, &samples, &frames);
    djlink_load_diag_add(LD_PROBE,djlink_load_diag_now()-diagnostic_began);
    if (error != ESP_OK) goto fail;
    source->primed_frames = frames;
    ESP_LOGI(tag, "mp3_open rate=%lu channels=%u bits=%u pcm_out=48000/stereo/s16 cache_bytes=%u decoder=esp_audio_codec_2.6.2_c seek=%s caller_stack_free=%u",
             (unsigned long)source->format.sample_rate, source->format.channel, source->format.bits_per_sample, MP3_CACHE_BYTES,
             source->index ? (source->index->token.generation ? "managed_dji" : source->index->pvbr ? "pvbr" : "dji") : "sequential",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    *result = source;
    return ESP_OK;
fail:
    djlink_audio_mp3_close(source);
    return error;
}

esp_err_t djlink_audio_mp3_open(const char *path, djlink_audio_mp3_t **result)
{
    if(djlink_storage_library_managed()) return open_source(path,result,NULL,NULL,0,0,MP3_INDEX_PREPARED);
    esp_err_t error = open_source(path, result, NULL, NULL, 0, 0, MP3_INDEX_PVBR_FIRST);
    if (error != ESP_OK) {
        ESP_LOGW(tag, "mp3_open failed=%s; retry dji/parser", esp_err_to_name(error));
        error = open_source(path, result, NULL, NULL, 0, 0, MP3_INDEX_DJI_ONLY);
    }
    if (error != ESP_OK) {
        ESP_LOGW(tag, "mp3_open indexed/parser attempt failed=%s; retry parser", esp_err_to_name(error));
        error = open_source(path, result, NULL, NULL, 0, 0, MP3_INDEX_SHARED);
    }
    return error;
}

esp_err_t djlink_audio_mp3_prepare_seek(djlink_audio_mp3_t *current, const char *path,
    uint32_t target, djlink_audio_mp3_t **result)
{
    if (!current || !path || !result) return ESP_ERR_INVALID_ARG;
    *result = NULL;
    if(current->index && current->index->token.generation) {
        esp_err_t checked=djlink_storage_library_validate(path,current->index->file_bytes,&current->index->token);
        if(checked!=ESP_OK)return checked;
    }
    if (current->index) {
        const djlink_mp3_index_t *index = &current->index->view;
        if (target >= djlink_mp3_index_duration(index)) return ESP_ERR_NOT_FOUND;
        unsigned target_frame = djlink_mp3_index_target_frame(index, target);
        unsigned start = target_frame > DJLINK_MP3_PREROLL_FRAMES ? target_frame - DJLINK_MP3_PREROLL_FRAMES : 0;
        if (current->index->pvbr) {
            uint32_t anchor_frame, anchor_offset;
            if (!djlink_mp3_pvbr_anchor(current->index->pvbr, target_frame, &anchor_frame, &anchor_offset)) return ESP_FAIL;
            start = anchor_frame;
        }
        unsigned warm_limit = start && target_frame > 4 ? target_frame - 4 : 0;
        djlink_audio_mp3_t *prepared = NULL;
        esp_err_t error = open_source(path, &prepared, current->index, current->analysis, start, warm_limit, MP3_INDEX_SHARED);
        if (error == ESP_OK) {
            prepared->finite = true;
            for (;;) {
                const int16_t *samples;
                size_t frames;
                error = djlink_audio_mp3_next(prepared, &samples, &frames);
                if (error != ESP_OK) break;
                unsigned origin = prepared->pass_frames - (unsigned)frames;
                if (target >= prepared->pass_frames) continue;
                if (target < origin || (start && prepared->good_frames < 4)) { error = ESP_FAIL; break; }
                unsigned skip = target - origin;
                memmove(prepared->work->stereo, samples + skip * 2, (frames - skip) * 2 * sizeof(int16_t));
                prepared->primed_frames = frames - skip;
                prepared->finite = false;
                ESP_LOGW(tag, "seek_%s target=%u start_frame=%u decoded_frames=%u good_frames=%u",
                    current->index->pvbr ? "pvbr" : "indexed", target, start, prepared->frame_cursor - start, prepared->good_frames);
                *result = prepared;
                return ESP_OK;
            }
        }
        djlink_audio_mp3_close(prepared);
        ESP_LOGW("djlink_pcm", "seek_%s failed result=%s; retry from start/dji",
            current->index->pvbr ? "pvbr" : "indexed", esp_err_to_name(error));
    }
    bool pvbr_failed = current->index && current->index->pvbr;
    esp_err_t error = open_source(path, result, pvbr_failed ? NULL : current->index, current->analysis, 0, 0,
        pvbr_failed ? MP3_INDEX_DJI_ONLY : MP3_INDEX_SHARED);
    if (error == ESP_OK) error = djlink_audio_mp3_seek_fresh(*result, target);
    if (error != ESP_OK) { djlink_audio_mp3_close(*result); *result = NULL; }
    if (error != ESP_OK && pvbr_failed) {
        error = open_source(path, result, NULL, current->analysis, 0, 0, MP3_INDEX_SHARED);
        if (error == ESP_OK) error = djlink_audio_mp3_seek_fresh(*result, target);
        if (error != ESP_OK) { djlink_audio_mp3_close(*result); *result = NULL; }
    }
    if (error == ESP_OK && !atomic_load(&(*result)->duration))
        atomic_store(&(*result)->duration, atomic_load(&current->duration));
    return error;
}

void djlink_audio_mp3_set_finite(djlink_audio_mp3_t *source)
{
    if (source) source->finite = true;
}

bool djlink_audio_mp3_next_position(const djlink_audio_mp3_t *source,uint32_t *position)
{
    if(position) *position=0;
    if(!source || !position || !source->decoder || !source->work || atomic_load(&source->loops) ||
        source->primed_frames>2048 || source->primed_frames>source->pass_frames) return false;
    *position=source->pass_frames-(uint32_t)source->primed_frames;return true;
}

esp_err_t djlink_audio_mp3_open_finite(const char *path, djlink_audio_mp3_t **result)
{
    esp_err_t error = djlink_audio_mp3_open(path, result);
    if (error != ESP_OK) return error;
    djlink_audio_mp3_t *source = *result;
    source->finite = true;
    if (!atomic_load(&source->duration)) {
        int64_t finite_began=djlink_load_diag_now();
        const int16_t *pcm;size_t count;
        do {error = djlink_audio_mp3_next(source, &pcm, &count);} while (error == ESP_OK);
        djlink_load_diag_add(LD_FINITE,djlink_load_diag_now()-finite_began);
        if (error == ESP_ERR_NOT_FOUND && atomic_load(&source->duration) >= 2) {
            djlink_audio_mp3_t *prepared = NULL;
            /* Duration/index metadata survives retirement. Do not overlap the
             * exhausted codec with a new one while rewinding an unindexed file. */
            djlink_audio_mp3_retire_decoder(source);
            error = djlink_audio_mp3_prepare_seek(source, path, 0, &prepared);
            djlink_audio_mp3_close(source);
            *result = source = prepared;
        }
    }
    if (error != ESP_OK || !source || atomic_load(&source->duration) < 2) {
        djlink_audio_mp3_close(source);*result = NULL;
        return error != ESP_OK ? error : ESP_ERR_NOT_SUPPORTED;
    }
    source->finite = true;
    djlink_load_diag_add(LD_ROUTE,source->index ? (source->index->token.generation ? 3 : source->index->pvbr ? 2 : 1) : 0);
    return ESP_OK;
}

static djlink_audio_block_result_t seek_read(void *context, const int16_t **samples, size_t *frames)
{
    esp_err_t result = djlink_audio_mp3_next(context, samples, frames);
    return result == ESP_OK ? DJLINK_AUDIO_BLOCK_OK :
        result == ESP_ERR_NOT_FOUND ? DJLINK_AUDIO_BLOCK_EOF : DJLINK_AUDIO_BLOCK_ERROR;
}

esp_err_t djlink_audio_mp3_seek_fresh(djlink_audio_mp3_t *source, uint32_t target)
{
    if (!source || !source->primed_frames || source->pass_frames != source->primed_frames ||
        atomic_load(&source->loops)) return ESP_ERR_INVALID_STATE;
    source->finite = true;
    const int16_t *samples = NULL;
    size_t frames = 0;
    djlink_audio_block_result_t result = djlink_audio_seek_forward_channels(seek_read, source, target, &samples, &frames, 2);
    source->finite = false;
    if (result != DJLINK_AUDIO_BLOCK_OK)
        return result == DJLINK_AUDIO_BLOCK_EOF ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    memmove(source->work->stereo, samples, frames * 2 * sizeof(int16_t));
    source->primed_frames = frames;
    return ESP_OK;
}

uint32_t djlink_audio_mp3_duration(djlink_audio_mp3_t *source)
{
    return source ? atomic_load(&source->duration) : 0;
}

bool djlink_audio_mp3_indexed(djlink_audio_mp3_t *source)
{
    return source && source->index;
}

esp_err_t djlink_audio_mp3_copy(djlink_audio_mp3_t *source, int16_t *output, size_t frames)
{
    if (!source || (!output && frames)) return ESP_ERR_INVALID_ARG;
    while (frames) {
        const int16_t *samples;
        size_t available;
        esp_err_t result = djlink_audio_mp3_next(source, &samples, &available);
        if (result != ESP_OK) return result;
        if (!available) return ESP_FAIL;
        size_t count = frames < available ? frames : available;
        memcpy(output, samples, count * 2 * sizeof(int16_t));
        output += count * 2;
        frames -= count;
        if (count < available) {
            memmove(source->work->stereo, samples + count * 2, (available - count) * 2 * sizeof(int16_t));
            source->primed_frames = available - count;
        }
    }
    return ESP_OK;
}

void djlink_audio_mp3_stats_snapshot(djlink_audio_mp3_t *source,djlink_audio_mp3_stats_t *stats)
{
    if(!stats) return;
    *stats=(djlink_audio_mp3_stats_t){0};
    if(!source) return;
    *stats=(djlink_audio_mp3_stats_t){.valid=true,.cache_bytes=source->cache?MP3_CACHE_BYTES:0U,
        .read_bytes=atomic_exchange(&source->read_bytes,0),.read_max_us=atomic_exchange(&source->read_max_us,0),
        .decode_max_us=atomic_exchange(&source->decode_max_us,0),.loops=atomic_load(&source->loops),
        .errors=atomic_load(&source->errors),.fault=atomic_load(&source->fault),
        .reader_stack_free=source->reader?(unsigned)uxTaskGetStackHighWaterMark(source->reader):0U};
}
void djlink_audio_mp3_stats_log(const djlink_audio_mp3_stats_t *s)
{
    if(!s || !s->valid) return;
    ESP_LOGI(tag,"mp3_stats,v1,cache_bytes=%u,read_bytes=%u,read_max_us=%u,decode_max_us=%u,loops=%u,errors=%u,fault=%d,reader_stack_free=%u",
        s->cache_bytes,s->read_bytes,s->read_max_us,s->decode_max_us,s->loops,s->errors,s->fault,s->reader_stack_free);
}

void djlink_audio_mp3_retire_decoder(djlink_audio_mp3_t *source)
{
    if (!source) return;
    if (source->reader) {
        atomic_store(&source->stop, true);
        xTaskNotifyGive(source->reader);
        xSemaphoreTake(source->stopped, portMAX_DELAY);
        vTaskDelete(source->reader);
        source->reader = NULL;
    }
    if (source->decoder) esp_audio_simple_dec_close(source->decoder);
    source->decoder = NULL;
    if (source->fd >= 0) close(source->fd);
    source->fd = -1;
    if (source->stopped) vSemaphoreDelete(source->stopped);
    source->stopped = NULL;
    heap_caps_free(source->cache);
    source->cache = NULL;
    heap_caps_free(source->work);
    source->work = NULL;
    source->primed_frames = 0;
}

void djlink_audio_mp3_close(djlink_audio_mp3_t *source)
{
    if (!source) return;
    djlink_audio_mp3_retire_decoder(source);
    heap_caps_free(source->phase_frames);
    index_release(source->index);
    analysis_release(source->analysis);
    heap_caps_free(source);
}

void djlink_audio_mp3_request_stop(djlink_audio_mp3_t *source)
{
    if (!source) return;
    atomic_store(&source->stop, true);
    if (source->reader) xTaskNotifyGive(source->reader);
}
