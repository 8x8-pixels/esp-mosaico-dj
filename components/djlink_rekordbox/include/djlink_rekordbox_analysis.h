#pragma once

#include "rekordbox_anlz.h"

esp_err_t djlink_rekordbox_analysis_load(const char *base, const char *audio_relative,
    anlz_metadata_t *metadata, esp_err_t *ext_result);
unsigned djlink_rekordbox_hotcue_points(const anlz_metadata_t *metadata, uint32_t time_ms[ANLZ_MAX_CUES]);
bool djlink_rekordbox_beatgrid_ordered(const anlz_metadata_t *metadata);
unsigned djlink_rekordbox_bpm_at(const anlz_metadata_t *metadata, uint32_t time_ms);
