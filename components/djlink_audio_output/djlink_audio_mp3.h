#pragma once


#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "djlink_audio_hotcue.h"
#include "djlink_audio_grid.h"
#include "djlink_audio_phase_seek.h"
#include "djlink_audio_sync_store.h"

typedef struct djlink_audio_mp3 djlink_audio_mp3_t;
bool djlink_audio_mp3_preview(const djlink_audio_mp3_t *source, unsigned width, unsigned char columns[416], unsigned *count);
bool djlink_audio_mp3_zoomable(const djlink_audio_mp3_t *source);
bool djlink_audio_mp3_window(djlink_audio_mp3_t *source, unsigned start, unsigned end, unsigned width, unsigned char columns[416], unsigned *count);

void djlink_audio_mp3_grid(const djlink_audio_mp3_t *source, djlink_audio_grid_t *grid);
bool djlink_audio_mp3_quantize_available(const djlink_audio_mp3_t *source);
bool djlink_audio_mp3_quantize(const djlink_audio_mp3_t *source, uint32_t position, unsigned divisor, uint32_t *target);
// Quiet metadata-only lookup for periodic sync snapshots (no Quantize diagnostic).
bool djlink_audio_mp3_nearest_beat(const djlink_audio_mp3_t *source, uint32_t position, uint32_t *target);
/* UI/legacy lifecycle-owned lookup. Sync readers use their independent copy. */
bool djlink_audio_mp3_observation_phase(const djlink_audio_mp3_t *,djlink_rate_observation_t *);
/* Lifecycle owner, decoder/reader already retired. No I/O or decoder creation.
 * View remains valid until main source close, AFTER audio retirement. Local
 * PCM generation/epoch are supplied by the caller, not inferred from ANLZ. */
esp_err_t djlink_audio_mp3_prepare_phase_grid(djlink_audio_mp3_t *,uint32_t generation,
    uint32_t transport_epoch,djlink_audio_phase_grid_t *);

esp_err_t djlink_audio_mp3_open(const char *path, djlink_audio_mp3_t **source);
/* Finite queue source. Without an index, resolve duration by a finite pass at load.
 * This may be slow, but never manufactures an infinite/wrapping queue range. */
esp_err_t djlink_audio_mp3_open_finite(const char *path, djlink_audio_mp3_t **source);
void djlink_audio_mp3_set_finite(djlink_audio_mp3_t *source);
/* Decoder owner/quiescent only, before borrowing raw next() output. Readonly
 * absolute 48kHz coordinate of primed/next PCM. False after decoder retirement
 * or a wrapped/inconsistent stream. Does not include an external borrowed tail. */
bool djlink_audio_mp3_next_position(const djlink_audio_mp3_t *source,uint32_t *position);
/* PCM is always interleaved 48kHz stereo s16; mono files duplicate L/R. Counts/seek positions remain frames. */
esp_err_t djlink_audio_mp3_next(djlink_audio_mp3_t *source, const int16_t **samples, size_t *frames);
esp_err_t djlink_audio_mp3_seek_fresh(djlink_audio_mp3_t *source, uint32_t target);
esp_err_t djlink_audio_mp3_prepare_seek(djlink_audio_mp3_t *current, const char *path,
    uint32_t target, djlink_audio_mp3_t **result);
uint32_t djlink_audio_mp3_duration(djlink_audio_mp3_t *source);
unsigned djlink_audio_mp3_bpm_at(const djlink_audio_mp3_t *source, uint32_t position);
bool djlink_audio_mp3_indexed(djlink_audio_mp3_t *source);
unsigned djlink_audio_mp3_imported_hotcues(const djlink_audio_mp3_t *source,
    uint32_t positions[DJLINK_AUDIO_HOTCUE_SLOTS]);
esp_err_t djlink_audio_mp3_copy(djlink_audio_mp3_t *source, int16_t *output, size_t frames);
typedef struct {
    bool valid, fault;
    unsigned cache_bytes, read_bytes, read_max_us, decode_max_us, loops, errors, reader_stack_free;
} djlink_audio_mp3_stats_t;
// Caller protects source/task lifetime. Copy/reset counters only; never logs.
void djlink_audio_mp3_stats_snapshot(djlink_audio_mp3_t *source, djlink_audio_mp3_stats_t *stats);
// Value-only; may run after source retirement, outside lifecycle lock.
void djlink_audio_mp3_stats_log(const djlink_audio_mp3_stats_t *stats);
/* Reader/lifecycle only, no concurrent decoder use. Irreversibly release file,
 * cache, work and codec while retaining metadata/index for prepare_seek/UI.
 * Idempotent; final close still releases the metadata handle. */
void djlink_audio_mp3_retire_decoder(djlink_audio_mp3_t *source);
void djlink_audio_mp3_close(djlink_audio_mp3_t *source);
void djlink_audio_mp3_request_stop(djlink_audio_mp3_t *source);

bool djlink_audio_mp3_grid_after(const djlink_audio_mp3_t *source, uint32_t position, unsigned divisor, uint32_t *target);
bool djlink_audio_mp3_beat_jump(const djlink_audio_mp3_t *source, uint32_t position, int direction, uint32_t *target);

/* Lifecycle/loader owner. Independent PSRAM copy; caller owns/free on retirement. */
djlink_sync_metadata_t *djlink_audio_mp3_sync_metadata(const djlink_audio_mp3_t *,uint32_t id,uint32_t source_epoch);
