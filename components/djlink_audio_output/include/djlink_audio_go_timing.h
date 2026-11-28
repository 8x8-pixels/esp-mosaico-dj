#pragma once
#include <stdint.h>
static inline unsigned djlink_audio_go_offset_ppm(uint32_t position,uint32_t trigger,uint32_t rate_ppm,unsigned frames)
{
    if (trigger<=position) return 0;
    if (!rate_ppm) return frames;
    uint64_t offset=((uint64_t)(trigger-position)*1000000+rate_ppm-1)/rate_ppm;
    return offset<frames?(unsigned)offset:frames;
}
// Source-frame deadline to output offset, rounded up; frames means not in this block.
static inline unsigned djlink_audio_go_offset(uint32_t position, uint32_t trigger, unsigned rate, unsigned frames)
{
    if (trigger <= position) return 0;
    if (!rate) return frames;
    uint64_t offset = ((uint64_t)(trigger - position) * 1000 + rate - 1) / rate;
    return offset < frames ? (unsigned)offset : frames;
}
