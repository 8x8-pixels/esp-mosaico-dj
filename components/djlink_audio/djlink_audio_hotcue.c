#include "djlink_audio_hotcue.h"

void djlink_audio_hotcue_repeat_open(djlink_audio_hotcue_repeat_t *state, unsigned slot)
{
    if (slot >= DJLINK_AUDIO_HOTCUE_SLOTS) { djlink_audio_hotcue_repeat_close(state); return; }
    state->generation = (state->generation + 1) & 0x0fffffffU;
    atomic_store(&state->request, 0);
    atomic_store_explicit(&state->gate, (state->generation << 4) | (slot + 1), memory_order_release);
}
void djlink_audio_hotcue_repeat_close(djlink_audio_hotcue_repeat_t *state)
{
    atomic_store_explicit(&state->gate, 0, memory_order_release);
    atomic_store(&state->request, 0);
}
bool djlink_audio_hotcue_repeat_request(djlink_audio_hotcue_repeat_t *state, unsigned slot)
{
    if (slot >= DJLINK_AUDIO_HOTCUE_SLOTS) return false;
    unsigned gate = atomic_load_explicit(&state->gate, memory_order_acquire);
    if ((gate & 15) != slot + 1) return false;
    atomic_store_explicit(&state->request, gate, memory_order_release);
    return true;
}
bool djlink_audio_hotcue_repeat_take(djlink_audio_hotcue_repeat_t *state)
{
    unsigned request = atomic_exchange_explicit(&state->request, 0, memory_order_acquire);
    return request && request == atomic_load_explicit(&state->gate, memory_order_acquire);
}

bool djlink_audio_hotcue_import_position(uint32_t time_ms, unsigned rate, unsigned metadata_frames,
    uint32_t duration, uint32_t *position)
{
    if (!position || !duration || (rate != 44100 && rate != 48000) || metadata_frames > 1) return false;
    uint64_t native = (uint64_t)time_ms * rate / 1000;
    uint64_t skipped = metadata_frames * 1152U;
    native = native > skipped ? native - skipped : 0;
    uint64_t target = (native * 48000 + rate - 1) / rate;
    if (target >= duration) return false;
    *position = (uint32_t)target;
    return true;
}
