#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t id, duration_ms;
    uint16_t bpm;
    uint16_t bpm_x100;
    char key[8];
    char path[256], anlz_path[256], title[128], artist[128];
} djlink_rekordbox_track_t;

typedef struct {
    uint32_t id, parent_id, sort_order, first, count;
    bool is_folder;
    char name[64];
} djlink_rekordbox_playlist_t;

typedef struct {
    djlink_rekordbox_track_t *tracks;
    size_t count, source_count, skipped;
    bool truncated;
    djlink_rekordbox_playlist_t *playlists;
    uint32_t *playlist_tracks;
    size_t playlist_count, playlist_track_count;
    bool playlists_truncated;
} djlink_rekordbox_catalog_t;

bool djlink_rekordbox_resolve_path(const char *root, const char *relative, char *output, size_t capacity);
bool djlink_rekordbox_catalog_load(const char *root, djlink_rekordbox_catalog_t *catalog);
void djlink_rekordbox_catalog_free(djlink_rekordbox_catalog_t *catalog);
const djlink_rekordbox_playlist_t *djlink_rekordbox_playlist(const djlink_rekordbox_catalog_t *catalog, uint32_t id);
size_t djlink_rekordbox_playlist_count(const djlink_rekordbox_catalog_t *catalog, uint32_t node);
bool djlink_rekordbox_playlist_row(const djlink_rekordbox_catalog_t *catalog, uint32_t node, size_t row,
    uint32_t *id, bool *is_track, bool *is_folder, const char **name);
