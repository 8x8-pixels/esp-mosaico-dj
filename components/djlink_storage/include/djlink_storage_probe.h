#pragma once

#include "esp_err.h"
#include "djlink_library.h"
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { unsigned phase,done,total;uint32_t bytes;int error; } djlink_storage_library_status_t;
esp_err_t djlink_storage_library_prepare(void);
void djlink_storage_library_status(djlink_storage_library_status_t *);
void djlink_storage_library_cancel(void);
void djlink_storage_library_begin(void);
bool djlink_storage_library_cancelled(void);
bool djlink_storage_library_ready(void);
// Once GUI preparation has begun, loss of READY never enables legacy scanning.
bool djlink_storage_library_managed(void);
// Loader/worker only; preparation and catalog mutation require their drain ACK.
esp_err_t djlink_storage_library_read_index(const char *,uint32_t,void **,size_t *,djlink_library_token_t *);
esp_err_t djlink_storage_library_validate(const char *,uint32_t,const djlink_library_token_t *);
bool djlink_storage_library_readonly(void);
// Internal ownership hooks: loader only, no source/file handles may remain.
bool djlink_storage_library_writable(bool enabled);
bool djlink_storage_library_invalidate(void);
esp_err_t djlink_storage_probe_run(void);
// Loader-only ownership changes. Audio must release all source I/O before msc_run().
esp_err_t djlink_storage_msc_run(void);
esp_err_t djlink_storage_msc_finish(void);
esp_err_t djlink_storage_reload_catalog(void);
// Mounts /dj read-only and keeps SPI3/BDL for loader-controlled MSC ownership transfer.
esp_err_t djlink_storage_mount_for_stream(void);
// First RIFF/WAVE found by the last enumeration, or NULL.
const char *djlink_storage_first_wave_path(void);
const char *djlink_storage_first_mp3_path(void);
size_t djlink_storage_mp3_count(void);
const char *djlink_storage_mp3_path(size_t index);
const char *djlink_storage_mp3_title(size_t index);
unsigned djlink_storage_mp3_bpm_x100(size_t index);
const char *djlink_storage_mp3_key(size_t index);
const char *djlink_storage_mp3_analysis_path(const char *audio_path);

typedef struct {
    uint32_t id;
    bool is_track, is_folder;
    char name[64];
} djlink_storage_playlist_row_t;
size_t djlink_storage_playlist_count(uint32_t node);
const char *djlink_storage_playlist_name(uint32_t node);
bool djlink_storage_playlist_row(uint32_t node, size_t row, djlink_storage_playlist_row_t *out);
bool djlink_storage_playlist_parent(uint32_t node, uint32_t *parent, bool *is_folder);

#ifdef __cplusplus
}
#endif
