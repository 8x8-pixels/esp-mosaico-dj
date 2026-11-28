#include "djlink_draw_profile.h"
#include <string.h>
#include <stdatomic.h>
#include "esp_timer.h"

static djlink_draw_profile_t totals;
static unsigned build_depth, raster_depth;
static int64_t last;
static atomic_uint build_us, raster_us, build_calls, raster_calls, errors;

void djlink_draw_profile_read(djlink_draw_profile_t *out)
{
    *out = (djlink_draw_profile_t){
        .build_us = atomic_load_explicit(&build_us, memory_order_relaxed),
        .raster_us = atomic_load_explicit(&raster_us, memory_order_relaxed),
        .build_calls = atomic_load_explicit(&build_calls, memory_order_relaxed),
        .raster_calls = atomic_load_explicit(&raster_calls, memory_order_relaxed),
        .errors = atomic_load_explicit(&errors, memory_order_relaxed),
    };
}

void djlink_draw_profile_mark(const char *name, bool begin)
{
    bool raster = !strcmp(name, "execute_drawing");
    bool build = !strcmp(name, "lv_draw_rect") || !strcmp(name, "lv_draw_line") ||
                 !strcmp(name, "lv_draw_label") || !strcmp(name, "app_draw");
    if (!raster && !build) return;
    int64_t now = esp_timer_get_time();
    uint32_t elapsed = (uint32_t)(now - last);
    if (raster_depth) {
        totals.raster_us += elapsed;
        atomic_fetch_add_explicit(&raster_us, elapsed, memory_order_relaxed);
    } else if (build_depth) {
        totals.build_us += elapsed;
        atomic_fetch_add_explicit(&build_us, elapsed, memory_order_relaxed);
    }
    unsigned *depth = raster ? &raster_depth : &build_depth;
    if (begin) {
        ++*depth;
        if (raster) {
            ++totals.raster_calls;
            atomic_fetch_add_explicit(&raster_calls, 1, memory_order_relaxed);
        } else {
            ++totals.build_calls;
            atomic_fetch_add_explicit(&build_calls, 1, memory_order_relaxed);
        }
    } else if (*depth) --*depth;
    else {
        ++totals.errors;
        atomic_fetch_add_explicit(&errors, 1, memory_order_relaxed);
    }
    last = now;
}

djlink_draw_profile_t djlink_draw_profile_take(void)
{
    djlink_draw_profile_t result = totals;
    if (build_depth || raster_depth) ++result.errors;
    totals = (djlink_draw_profile_t){0};
    build_depth = raster_depth = 0;
    return result;
}
