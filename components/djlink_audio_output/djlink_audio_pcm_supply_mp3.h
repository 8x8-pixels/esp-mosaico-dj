#pragma once
#include "djlink_audio_mp3.h"
#include "djlink_audio_pcm_supply.h"

/* Worker-exclusive codec adapter. Metadata/path binding outlives stop ACK,
 * completion drain and cache retirement. Metadata itself remains caller-owned.
 * An initial live codec in metadata is transferred exclusively to this adapter.
 * One borrowed raw block tail, no new PCM allocation. */
typedef struct {
    djlink_audio_mp3_t *metadata,*decoder;
    const int16_t *pending;
    size_t pending_frames;
    uint32_t position,duration;
    esp_err_t last_error;
    bool position_valid;
    char path[260];
} djlink_audio_pcm_supply_mp3_t;

/* Fresh or previously ops.close'd, with worker/control waiters quiescent.
 * Invalid input leaves adapter/metadata untouched.
 * On successful init the caller must not decode using metadata any more.
 * Even an unused seed must be released with ops.close on startup failure/stop. */
bool djlink_audio_pcm_supply_mp3_init(djlink_audio_pcm_supply_mp3_t *adapter,
    djlink_audio_mp3_t *metadata,const char *path);
djlink_audio_pcm_source_ops_t djlink_audio_pcm_supply_mp3_ops(djlink_audio_pcm_supply_mp3_t *adapter);
