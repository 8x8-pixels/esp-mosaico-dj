#pragma once

#include <stdbool.h>
#include <stdint.h>

#define DJLINK_AUDIO_GRID_POINTS 64u

typedef struct {
    uint32_t frames[DJLINK_AUDIO_GRID_POINTS];
    uint8_t phases[DJLINK_AUDIO_GRID_POINTS];
    unsigned count;
    bool valid;
} djlink_audio_grid_t;

struct anlz_metadata;
// Move one beat preserving fractional beat phase; false preserves position (no edge clamping).
bool djlink_audio_grid_jump(const struct anlz_metadata *metadata, bool ordered,
    unsigned rate, unsigned metadata_frames, uint32_t duration, uint32_t position, int direction, uint32_t *target);
// ordered must come from validation at analysis load, not a scan on every status query.
// Overflow rejects the entire window. Success with count=0 means no beats in range.
bool djlink_audio_grid_window(const struct anlz_metadata *metadata, bool ordered,
    unsigned rate, unsigned metadata_frames, uint32_t duration, uint32_t first, uint32_t last,
    djlink_audio_grid_t *grid);
// Nearest beat/sub-beat in source-frame coordinates. False leaves target at position.
bool djlink_audio_grid_quantize(const struct anlz_metadata *metadata, bool ordered,
    unsigned rate, unsigned metadata_frames, uint32_t duration, uint32_t position,
    unsigned divisor, uint32_t *target);

// First valid grid point at or after position; false means immediate fallback.
bool djlink_audio_grid_after(const struct anlz_metadata *metadata, bool ordered,
    unsigned rate, unsigned metadata_frames, uint32_t duration, uint32_t position,
    unsigned divisor, uint32_t *target);
