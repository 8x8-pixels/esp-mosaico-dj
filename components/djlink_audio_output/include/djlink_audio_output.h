#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include "djlink_audio_grid.h"
#include "djlink_rate_observation.h"
enum { DJLINK_LOCAL_PHASE_OK,DJLINK_LOCAL_PHASE_FUTURE,DJLINK_LOCAL_PHASE_BUSY,DJLINK_LOCAL_PHASE_UNAVAILABLE,
    DJLINK_LOCAL_PHASE_CONTEXT, DJLINK_LOCAL_PHASE_STATE, DJLINK_LOCAL_PHASE_HISTORY, DJLINK_LOCAL_PHASE_GRID,
    DJLINK_LOCAL_PHASE_CLOCK, DJLINK_LOCAL_PHASE_REFERENCE, DJLINK_LOCAL_PHASE_LOCAL_POINT,
    DJLINK_LOCAL_PHASE_PEER_PHASE, DJLINK_LOCAL_PHASE_NOT_PLAYING };
/* Sync queries use copied Audio state and pinned immutable metadata; no lifecycle mutex. */
struct djlink_sync_snapshot;
unsigned djlink_audio_output_sync_observe(unsigned reader,uint32_t app_generation,uint64_t local_us,
    struct djlink_sync_snapshot *scratch,djlink_rate_observation_t *out);
bool djlink_audio_output_sync_source(uint32_t *source_epoch,uint32_t *request_id);
bool djlink_audio_output_sync_bind(uint32_t source_epoch,uint32_t request_id,uint32_t app_generation);

typedef struct {
    bool ready, paused, fault;
    uint32_t phase_blocks,phase_commits,phase_render_max_us; /* Since boot; PRE + ordinary render + POST, excludes gain/I2S. */
    bool phase_resources_ready; /* Candidate storage only, not Phase Seek eligibility or SYNCED. */
    unsigned requested_rate, active_rate, underruns, errors;
    uint32_t requested_rate_ppm, active_rate_ppm;
    unsigned position_frames, duration_frames;
    unsigned native_bpm_x100;
    uint32_t sync_phase_q32;
    uint64_t sync_local_us; // Validated audio block START head time, never GUI read time or DAC time.
    uint32_t sync_sequence,sync_transport_epoch;
    uint32_t sync_source_epoch,sync_fraction_q16;
    uint64_t sync_output_frame;
    bool sync_phase_valid;
    djlink_rate_observation_t rate_observation; /* Shadow END point; Step 4 selects as sync input. */
    djlink_audio_grid_t beatgrid;
    bool beatgrid_checked;
    bool quantize_available;
    bool native_bpm_checked; // false on nonblocking metadata-lock contention
    bool preview_valid;
    bool preview_checked;
    bool preview_zoomable;
    unsigned preview_count;
    unsigned char preview[416];
    unsigned output_backend; // 0 unavailable, 1 Onboard, 2 External
    unsigned hotcue_mask,hotcue_ready_mask;
    unsigned hotcue_positions[8];
    bool hotcue_pending;
    uint32_t hotcue_commits;
    bool scratching;
    int scratch_speed;
} djlink_audio_output_status_t;
uint32_t djlink_audio_output_hotcue_commits(void);
// Nonblocking same-slot repeat of the committed OFF GO, coalesced at audio blocks.
esp_err_t djlink_audio_output_hotcue_repeat(unsigned slot);
uint32_t djlink_audio_output_hotcue_repeat_commits(void);
esp_err_t djlink_audio_output_set_backend(unsigned backend);
esp_err_t djlink_audio_output_set_volume(unsigned percent);

esp_err_t djlink_audio_output_start_external_track(void);
// Streams a 48 kHz stereo PCM 16/24-bit WAV as mono PICOLA -> identical L/R,
// without Deck sync. PICOLA and its PIE search run only in the HP1 audio task.
esp_err_t djlink_audio_output_start_external_stream(const char *path);
// Atomic request, 500..2000 permille (manual fader remains 840..1160) (source/output speed), initially 1000.
// Valid only after successful stream start. No native-BPM inference.
esp_err_t djlink_audio_output_set_stream_rate(unsigned rate_permille);
esp_err_t djlink_audio_output_set_stream_rate_ppm(uint32_t rate_ppm);
/* Serialized control/lifecycle owner, prepares immutable source grid and
 * candidate storage. No audio pause, file I/O or period search. Missing/invalid
 * grid is unsupported; allocation failure preserves ordinary playback. */
esp_err_t djlink_audio_output_prepare_phase_resources(void);
esp_err_t djlink_audio_output_start_external_mp3(const char *path);
esp_err_t djlink_audio_output_select_mp3(const char *path);
// Playing: ACK a next-half-beat reservation, latest direction wins; no backlog.
// Jump distance stays one beat from the firing position.
// Paused: immediate phase-preserving one-beat Jump, Pause retained.
// ESP_OK is acceptance, not PCM/output completion.
esp_err_t djlink_audio_output_beat_jump(int direction);
esp_err_t djlink_audio_output_seek_mp3(unsigned target_frame);
// Pause before preparing the return; failures retain Pause. Does not change Hot Cues.
esp_err_t djlink_audio_output_cue_return(unsigned target_frame);
esp_err_t djlink_audio_output_hotcue_set(unsigned slot);
// Lock-free current nominal source position, for first-contact capture (no metadata/I/O).
bool djlink_audio_output_capture_position(uint32_t *position);
esp_err_t djlink_audio_output_hotcue_set_at(unsigned slot, uint32_t position, unsigned divisor);
esp_err_t djlink_audio_output_hotcue_go(unsigned slot);
// divisor=0 immediate, otherwise next reachable source-grid boundary; timestamp is first read, wrapping ms.
esp_err_t djlink_audio_output_hotcue_go_at(unsigned slot, uint32_t position, unsigned divisor, uint32_t touch_ms);
esp_err_t djlink_audio_output_hotcue_clear(unsigned slot);
esp_err_t djlink_audio_output_pause_stream(bool paused);
// Loader owner: stop all source I/O and release decoder/metadata; retain the muted output engine.
esp_err_t djlink_audio_output_release_storage(void);
esp_err_t djlink_audio_output_scratch_begin(void);
esp_err_t djlink_audio_output_scratch_speed(int speed_permille);
esp_err_t djlink_audio_output_scratch_end(void);
void djlink_audio_output_stream_status(djlink_audio_output_status_t *status);
void djlink_audio_output_window_status(djlink_audio_output_status_t *status, unsigned start, unsigned end, unsigned width);
