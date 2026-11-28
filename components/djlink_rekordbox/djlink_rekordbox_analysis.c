#include "djlink_rekordbox_analysis.h"

#include <string.h>
#include <sys/stat.h>

bool djlink_rekordbox_beatgrid_ordered(const anlz_metadata_t *metadata)
{
    if (!metadata || !metadata->beats || !metadata->beat_count) return false;
    for (unsigned entry = 1; entry < metadata->beat_count; entry++) {
        if (metadata->beats[entry].time_ms < metadata->beats[entry - 1].time_ms) return false;
    }
    return true;
}

unsigned djlink_rekordbox_bpm_at(const anlz_metadata_t *metadata, uint32_t time_ms)
{
    if (!metadata || !metadata->beats || !metadata->beat_count) return 0;
    unsigned first = 0, limit = metadata->beat_count;
    while (first < limit) {
        unsigned middle = first + (limit - first) / 2;
        if (metadata->beats[middle].time_ms <= time_ms) first = middle + 1;
        else limit = middle;
    }
    return metadata->beats[first ? first - 1 : 0].bpm_x100;
}

unsigned djlink_rekordbox_hotcue_points(const anlz_metadata_t *metadata, uint32_t time_ms[ANLZ_MAX_CUES])
{
    if (!time_ms) return 0;
    memset(time_ms, 0, ANLZ_MAX_CUES * sizeof(*time_ms));
    if (!metadata || metadata->cue_count > ANLZ_MAX_CUES) return 0;
    unsigned mask = 0, seen = 0, duplicated = 0;
    for (unsigned entry = 0; entry < metadata->cue_count; entry++) {
        const anlz_cue_t *cue = &metadata->cues[entry];
        if (cue->index >= ANLZ_MAX_CUES) continue;
        unsigned bit = 1U << cue->index;
        if (seen & bit) duplicated |= bit;
        seen |= bit;
        if (cue->type != ANLZ_CUE_SINGLE) continue;
        time_ms[cue->index] = cue->start_ms;
        mask |= bit;
    }
    mask &= ~duplicated;
    for (unsigned slot = 0; slot < ANLZ_MAX_CUES; slot++) {
        if (!(mask & (1U << slot))) time_ms[slot] = 0;
    }
    return mask;
}

esp_err_t djlink_rekordbox_analysis_load(const char *base, const char *audio_relative,
    anlz_metadata_t *metadata, esp_err_t *ext_result)
{
    if (!base || !audio_relative || !metadata || !ext_result) return ESP_ERR_INVALID_ARG;
    memset(metadata, 0, sizeof(*metadata));
    *ext_result = ESP_ERR_NOT_FOUND;
    char path[264];
    size_t length = strlen(base);
    if (length >= 4 && (!strcmp(base + length - 4, ".DAT") || !strcmp(base + length - 4, ".dat"))) length -= 4;
    if (!length || length + 5 > sizeof(path)) return ESP_ERR_INVALID_SIZE;
    memcpy(path, base, length);
    memcpy(path + length, ".DAT", 5);
    esp_err_t result = anlz_parse_dat(path, metadata);
    if (result == ESP_OK && strcmp(metadata->audio_path, audio_relative)) result = ESP_ERR_INVALID_ARG;
    if (result != ESP_OK) {
        anlz_free(metadata);
        memset(metadata, 0, sizeof(*metadata));
        return result;
    }
    memcpy(path + length, ".EXT", 5);
    struct stat info;
    if (stat(path, &info) == 0 && S_ISREG(info.st_mode)) *ext_result = anlz_parse_ext(path, metadata);
    return ESP_OK;
}
