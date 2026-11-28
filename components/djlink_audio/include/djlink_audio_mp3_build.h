#pragma once
#include "djlink_audio_mp3_pvbr.h"

/* Caller-owned output; no codec, SDK, heap or filesystem. read_at may reject
 * cancellation. On failure output is incomplete and must never be published. */
bool djlink_mp3_index_build(djlink_mp3_read_at_t read_at, void *context,
    uint32_t file_bytes, uint8_t *output, size_t capacity, size_t *written);

/* scratch must be disjoint from output and remain owned by this call. Storage
 * supplies its PSRAM workspace so nested filesystem reads do not consume stack. */
bool djlink_mp3_index_build_with_scratch(djlink_mp3_read_at_t read_at, void *context,
    uint32_t file_bytes, uint8_t *output, size_t capacity, size_t *written,
    void *scratch, size_t scratch_bytes);
