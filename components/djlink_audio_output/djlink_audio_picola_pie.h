#pragma once

#include <stdbool.h>
#include "djlink_audio_picola_search.h"

typedef struct {
    djlink_audio_picola_search_workspace_t search;
    int16_t probe[1920]; // startup self-test, then audio-owned stereo period-search guide
} djlink_audio_picola_pie_workspace_t;

bool djlink_audio_picola_pie_memory_valid(const djlink_audio_picola_pie_workspace_t *work);
/* Must run on HP1 before attaching this workspace to the stream state. */
bool djlink_audio_picola_pie_self_test(djlink_audio_picola_pie_workspace_t *work);
