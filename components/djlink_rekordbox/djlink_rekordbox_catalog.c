#include "djlink_rekordbox_catalog.h"
#include "rekordbox_pdb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <errno.h>
#ifndef REKORDBOX_PDB_STANDALONE_TEST
#include "djlink_rekordbox_platform.h"
#endif

bool djlink_rekordbox_resolve_path(const char *root, const char *relative, char *output, size_t capacity)
{
    if (!root || !root[0] || !relative || relative[0] != '/' || !relative[1] || !output) return false;
    const char *segment = relative + 1;
    for (const char *current = segment;; ++current) {
        unsigned char character = (unsigned char)*current;
        if (character == '\\' || character == ':' || (character && character < 32) || character == 127) return false;
        if (!character || character == '/') {
            size_t length = (size_t)(current - segment);
            if (!length || (length == 1 && segment[0] == '.') ||
                (length == 2 && segment[0] == '.' && segment[1] == '.') ||
                segment[length - 1] == '.' || segment[length - 1] == ' ') return false;
            if (!character) break;
            segment = current + 1;
        }
    }
    size_t root_length = strlen(root), path_length = strlen(relative);
    while (root_length && root[root_length - 1] == '/') --root_length;
    if (root_length >= capacity || path_length >= capacity - root_length) return false;
    memcpy(output, root, root_length);
    memcpy(output + root_length, relative, path_length + 1);
    return true;
}

void djlink_rekordbox_catalog_free(djlink_rekordbox_catalog_t *catalog)
{
    if (!catalog) return;
    free(catalog->tracks);
    free(catalog->playlists);
    free(catalog->playlist_tracks);
    *catalog = (djlink_rekordbox_catalog_t){0};
}

static void *catalog_calloc(size_t count, size_t size)
{
#ifdef REKORDBOX_PDB_STANDALONE_TEST
    return calloc(count, size);
#else
    return djlink_rekordbox_calloc(count, size);
#endif
}

static int playlist_order(const void *a, const void *b)
{
    const djlink_rekordbox_playlist_t *x = a, *y = b;
    if (x->sort_order != y->sort_order) return x->sort_order < y->sort_order ? -1 : 1;
    return x->id < y->id ? -1 : x->id != y->id;
}

const djlink_rekordbox_playlist_t *djlink_rekordbox_playlist(const djlink_rekordbox_catalog_t *catalog, uint32_t id)
{
    if (catalog) for (size_t index = 0; index < catalog->playlist_count; index++)
        if (catalog->playlists[index].id == id) return &catalog->playlists[index];
    return NULL;
}

size_t djlink_rekordbox_playlist_count(const djlink_rekordbox_catalog_t *catalog, uint32_t node)
{
    if (!catalog) return 0;
    const djlink_rekordbox_playlist_t *parent = djlink_rekordbox_playlist(catalog, node);
    if (node && !parent) return 0;
    if (parent && !parent->is_folder) return parent->count;
    size_t count = 0;
    for (size_t index = 0; index < catalog->playlist_count; index++)
        if (catalog->playlists[index].parent_id == node) count++;
    return count;
}

bool djlink_rekordbox_playlist_row(const djlink_rekordbox_catalog_t *catalog, uint32_t node, size_t row,
    uint32_t *id, bool *is_track, bool *is_folder, const char **name)
{
    if (!catalog || !id || !is_track || !is_folder || !name) return false;
    const djlink_rekordbox_playlist_t *parent = djlink_rekordbox_playlist(catalog, node);
    if (node && !parent) return false;
    if (parent && !parent->is_folder) {
        if (row >= parent->count || parent->first + row >= catalog->playlist_track_count) return false;
        uint32_t track = catalog->playlist_tracks[parent->first + row];
        if (track >= catalog->count) return false;
        *id = track; *is_track = true; *is_folder = false; *name = catalog->tracks[track].title;
        return true;
    }
    for (size_t index = 0; index < catalog->playlist_count; index++) {
        const djlink_rekordbox_playlist_t *item = &catalog->playlists[index];
        if (item->parent_id != node) continue;
        if (row--) continue;
        *id = item->id; *is_track = false; *is_folder = item->is_folder; *name = item->name;
        return true;
    }
    return false;
}

static void load_playlists(pdb_t *database, djlink_rekordbox_catalog_t *catalog)
{
    size_t nodes = (size_t)pdb_playlist_count(database), entries = (size_t)pdb_playlist_entry_count(database);
    if (!nodes) return;
    catalog->playlists = catalog_calloc(nodes, sizeof(*catalog->playlists));
    if (entries) catalog->playlist_tracks = catalog_calloc(entries, sizeof(*catalog->playlist_tracks));
    if (!catalog->playlists || (entries && !catalog->playlist_tracks)) {
        free(catalog->playlists); free(catalog->playlist_tracks);
        catalog->playlists = NULL; catalog->playlist_tracks = NULL;
        catalog->playlists_truncated = true;
        return;
    }
    for (size_t index = 0; index < nodes; index++) {
        pdb_playlist_t node;
        if (pdb_get_playlist(database, (int)index, &node) != ESP_OK) continue;
        djlink_rekordbox_playlist_t *out = &catalog->playlists[catalog->playlist_count++];
        *out = (djlink_rekordbox_playlist_t){.id = node.id, .parent_id = node.parent_id,
            .sort_order = node.sort_order, .is_folder = node.is_folder};
        memcpy(out->name, node.name, sizeof(out->name));
    }
    qsort(catalog->playlists, catalog->playlist_count, sizeof(*catalog->playlists), playlist_order);
    for (size_t index = 0; index < entries; index++) {
        pdb_playlist_entry_t entry;
        if (pdb_get_playlist_entry(database, (int)index, &entry) != ESP_OK) continue;
        for (size_t node = 0; node < catalog->playlist_count; node++) {
            djlink_rekordbox_playlist_t *out = &catalog->playlists[node];
            if (out->id != entry.playlist_id || out->is_folder) continue;
            for (size_t track = 0; track < catalog->count; track++) {
                if (catalog->tracks[track].id != entry.track_id) continue;
                if (!out->count) out->first = (uint32_t)catalog->playlist_track_count;
                catalog->playlist_tracks[catalog->playlist_track_count++] = (uint32_t)track;
                out->count++;
                break;
            }
            break;
        }
#ifndef REKORDBOX_PDB_STANDALONE_TEST
        djlink_rekordbox_cooperate();
#endif
    }
}

bool djlink_rekordbox_catalog_load(const char *root, djlink_rekordbox_catalog_t *catalog)
{
    if (!catalog || catalog->tracks || catalog->count || catalog->playlists || catalog->playlist_tracks) return false;
    char database_path[256];
    if (!djlink_rekordbox_resolve_path(root, "/PIONEER/rekordbox/export.pdb", database_path, sizeof(database_path))) return false;
    pdb_t *database = NULL;
    errno = 0;
    esp_err_t open_result = pdb_open(database_path, &database);
    if (open_result != ESP_OK) {
        PDB_LOGW("rekordbox", "catalog_reject,v1,phase=pdb_open,result=0x%x,errno=%d,path=%s",
            (unsigned)open_result, errno, database_path);
        return false;
    }
    djlink_rekordbox_catalog_t staged = {.source_count = (size_t)pdb_track_count(database)};
    pdb_import_stats_t stats;
    pdb_get_import_stats(database, &stats);
    staged.truncated = stats.tracks_truncated || stats.names_truncated;
    staged.playlists_truncated = stats.playlists_truncated;
    if (staged.source_count) {
#ifdef REKORDBOX_PDB_STANDALONE_TEST
        staged.tracks = calloc(staged.source_count, sizeof(*staged.tracks));
#else
        staged.tracks = djlink_rekordbox_calloc(staged.source_count, sizeof(*staged.tracks));
#endif
        if (!staged.tracks) {
            PDB_LOGW("rekordbox", "catalog_reject,v1,phase=rows_alloc,bytes=%u",
                (unsigned)(staged.source_count * sizeof(*staged.tracks)));
            pdb_close(database);
            return false;
        }
    }
    pdb_track_t *track = malloc(sizeof(*track));
    if (!track) {
        PDB_LOGW("rekordbox", "catalog_reject,v1,phase=scratch_alloc,bytes=%u", (unsigned)sizeof(*track));
        pdb_close(database);
        djlink_rekordbox_catalog_free(&staged);
        return false;
    }
    for (size_t index = 0; index < staged.source_count; ++index) {
        djlink_rekordbox_track_t candidate = {0};
        if (pdb_get_track(database, (int)index, track) != ESP_OK || !track->track_id ||
            strncmp(track->file_path, "/Contents/", 10) ||
            !djlink_rekordbox_resolve_path(root, track->file_path, candidate.path, sizeof(candidate.path))) goto skipped;
        const char *extension = strrchr(candidate.path, '.');
        struct stat file;
        if (!extension || strcasecmp(extension, ".mp3") || stat(candidate.path, &file) != 0 || !S_ISREG(file.st_mode)) goto skipped;
        bool duplicate = false;
        for (size_t prior = 0; prior < staged.count; ++prior)
            if (staged.tracks[prior].id == track->track_id) { duplicate = true; break; }
        if (duplicate) goto skipped;
        candidate.id = track->track_id;
        candidate.duration_ms = (uint32_t)track->duration_s * 1000U;
        candidate.bpm = track->bpm;
        candidate.bpm_x100 = track->bpm_x100;
        memcpy(candidate.key, track->key, sizeof(candidate.key));
        memcpy(candidate.title, track->title, sizeof(candidate.title));
        memcpy(candidate.artist, track->artist, sizeof(candidate.artist));
        if (!strncmp(track->anlz_path, "/PIONEER/USBANLZ/", 17))
            (void)djlink_rekordbox_resolve_path(root, track->anlz_path, candidate.anlz_path, sizeof(candidate.anlz_path));
        staged.tracks[staged.count++] = candidate;
#ifndef REKORDBOX_PDB_STANDALONE_TEST
        djlink_rekordbox_cooperate();
#endif
        continue;
skipped:
        ++staged.skipped;
#ifndef REKORDBOX_PDB_STANDALONE_TEST
        djlink_rekordbox_cooperate();
#endif
    }
    free(track);
    load_playlists(database, &staged);
    pdb_close(database);
    if (!staged.count) { free(staged.tracks); staged.tracks = NULL; }
    *catalog = staged;
    return true;
}
