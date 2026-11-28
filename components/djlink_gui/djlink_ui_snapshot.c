#include "djlink_ui_snapshot.h"
#include <stdio.h>

const char *djlink_ui_link_text(djlink_ui_link_state_t link, djlink_ui_sync_state_t sync)
{
    switch (link) {
    case DJLINK_UI_LINK_SEARCHING: return "SEARCHING";
    case DJLINK_UI_LINK_CONNECTING: return "CONNECTING";
    case DJLINK_UI_LINK_VERIFYING: return "VERIFYING";
    case DJLINK_UI_LINK_APPROVAL: return "PAIR CONFIRM";
    case DJLINK_UI_LINK_FAILED: return "LINK ERROR";
    case DJLINK_UI_LINK_CONNECTED:
        switch (sync) {
        case DJLINK_UI_SYNC_OFF: return "LINK / NO SYNC";
        case DJLINK_UI_SYNC_WAITING: return "LINK / SYNC WAIT";
        case DJLINK_UI_SYNC_ACQUIRING: return "LINK / SYNCING";
        case DJLINK_UI_SYNC_SYNCED: return "LINK / SYNCED";
        case DJLINK_UI_SYNC_MASTER: return "LINK / MASTER";
        case DJLINK_UI_SYNC_RANGE: return "LINK / RATE LIMIT";
        default: return "LINK / SYNC --";
        }
    default: return "LOCAL / NO SYNC";
    }
}

void djlink_ui_track_details(char *destination, size_t capacity, unsigned bpm_x100, const char *key)
{
    if (!destination || !capacity) return;
    char safe_key[8], formatted[64];
    djlink_ui_text_copy(safe_key, sizeof(safe_key), key);
    if (bpm_x100 && bpm_x100 <= UINT16_MAX)
        snprintf(formatted, sizeof(formatted), "%u.%02u BPM / KEY %s", bpm_x100 / 100, bpm_x100 % 100, safe_key[0] ? safe_key : "--");
    else snprintf(formatted, sizeof(formatted), "--.-- BPM / KEY %s", safe_key[0] ? safe_key : "--");
    djlink_ui_text_copy(destination, capacity, formatted);
}

void djlink_ui_snapshot_init(djlink_ui_snapshot_t *snapshot, const djlink_ui_model_t *model, uint32_t sequence)
{
    if (!snapshot) return;
    *snapshot = (djlink_ui_snapshot_t){0};
    if (model) snapshot->model = *model;
    snapshot->sequence = sequence;
}

bool djlink_ui_snapshot_generation(const djlink_ui_snapshot_t *snapshot, uint32_t generation)
{
    return snapshot && generation && snapshot->model.generation == generation;
}

void djlink_ui_text_copy(char *destination, size_t capacity, const char *source)
{
    if (!destination || !capacity) return;
    size_t written = 0;
    const unsigned char *cursor = (const unsigned char *)source;
    while (cursor && *cursor && written + 1 < capacity) {
        unsigned width = *cursor < 0x80 ? 1 : *cursor >= 0xc2 && *cursor <= 0xdf ? 2 :
            *cursor >= 0xe0 && *cursor <= 0xef ? 3 : *cursor >= 0xf0 && *cursor <= 0xf4 ? 4 : 0;
        bool valid = width != 0;
        for (unsigned index = 1; valid && index < width; index++)
            if (cursor[index] < 0x80 || cursor[index] > 0xbf) valid = false;
        if (valid && width >= 3 && ((*cursor == 0xe0 && cursor[1] < 0xa0) ||
            (*cursor == 0xed && cursor[1] >= 0xa0) || (*cursor == 0xf0 && cursor[1] < 0x90) ||
            (*cursor == 0xf4 && cursor[1] >= 0x90))) valid = false;
        if (!valid) {
            destination[written++] = '?';
            cursor++;
            continue;
        }
        if (written + width >= capacity) break;
        if (width == 1 && (*cursor < 0x20 || *cursor == 0x7f)) {
            destination[written++] = ' ';
            cursor++;
        } else {
            for (unsigned index = 0; index < width; index++) destination[written++] = (char)*cursor++;
        }
    }
    destination[written] = '\0';
}
