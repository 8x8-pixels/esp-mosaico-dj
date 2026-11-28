#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef struct {
    uint64_t build_us, raster_us;
    uint32_t build_calls, raster_calls, errors;
} djlink_draw_profile_t;
void djlink_draw_profile_read(djlink_draw_profile_t *out);
void djlink_draw_profile_mark(const char *name, bool begin);
djlink_draw_profile_t djlink_draw_profile_take(void);

#if defined(CONFIG_LV_USE_PROFILER) && CONFIG_LV_USE_PROFILER
#undef LV_PROFILER_BEGIN
#undef LV_PROFILER_END
#undef LV_PROFILER_BEGIN_TAG
#undef LV_PROFILER_END_TAG
#define LV_PROFILER_BEGIN djlink_draw_profile_mark(__func__, true)
#define LV_PROFILER_END djlink_draw_profile_mark(__func__, false)
#define LV_PROFILER_BEGIN_TAG(tag) ((void)(tag))
#define LV_PROFILER_END_TAG(tag) ((void)(tag))

#endif
