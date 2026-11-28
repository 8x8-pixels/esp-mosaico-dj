#include "djlink_gui_cost.h"
#include "esp_timer.h"
#include <stdatomic.h>
static djlink_gui_cost_t totals;
static bool active;
static unsigned depth, stack[16];
static unsigned event_stack[16], object_stack[16];
static int64_t began, last;
static uint32_t build_before, image_before, submit_before, errors_before;
static atomic_uint cost_samples, wave_build_us, image_us, submit_us, cost_errors;

void djlink_gui_cost_read_counters(djlink_gui_cost_counters_t *out)
{
    out->samples = atomic_load_explicit(&cost_samples, memory_order_relaxed);
    out->wave_build_us = atomic_load_explicit(&wave_build_us, memory_order_relaxed);
    out->image_us = atomic_load_explicit(&image_us, memory_order_relaxed);
    out->submit_us = atomic_load_explicit(&submit_us, memory_order_relaxed);
    out->errors = atomic_load_explicit(&cost_errors, memory_order_relaxed);
}
static void charge(int64_t now)
{
    if (depth && depth<=16) {
        uint64_t elapsed=(uint64_t)(now-last);
        totals.us[stack[depth-1]] += elapsed;
        if (stack[depth-1]==DJLINK_GUI_COST_EVENT) {
            totals.event_us[event_stack[depth-1]] += elapsed;
            totals.object_us[object_stack[depth-1]] += elapsed;
        }
    }
    last=now;
}
void djlink_gui_cost_start(bool sample)
{
    if (active || depth) ++totals.errors;
    active=sample; depth=0;
    if (active) {
        build_before = (uint32_t)totals.us[DJLINK_GUI_COST_BUILD];
        image_before = (uint32_t)totals.us[DJLINK_GUI_COST_IMAGE];
        submit_before = (uint32_t)totals.us[DJLINK_GUI_COST_FLUSH];
        errors_before = totals.errors;
        began=last=esp_timer_get_time();
    }
}
void djlink_gui_cost_finish(void)
{
    if (!active) return;
    int64_t now=esp_timer_get_time();
    charge(now);
    if (depth) ++totals.errors;
    totals.refresh_us += (uint64_t)(now-began); ++totals.samples;
    atomic_fetch_add_explicit(&wave_build_us, (uint32_t)totals.us[DJLINK_GUI_COST_BUILD] - build_before, memory_order_relaxed);
    atomic_fetch_add_explicit(&image_us, (uint32_t)totals.us[DJLINK_GUI_COST_IMAGE] - image_before, memory_order_relaxed);
    atomic_fetch_add_explicit(&submit_us, (uint32_t)totals.us[DJLINK_GUI_COST_FLUSH] - submit_before, memory_order_relaxed);
    atomic_fetch_add_explicit(&cost_errors, totals.errors - errors_before, memory_order_relaxed);
    atomic_fetch_add_explicit(&cost_samples, 1, memory_order_relaxed);
    active=false; depth=0;
}
void djlink_gui_cost_enter(unsigned kind)
{
    if (!active) return;
    charge(esp_timer_get_time());
    if (kind>=DJLINK_GUI_COST_COUNT) { ++totals.errors; return; }
    if (depth<16) {
        stack[depth]=kind;
        event_stack[depth]=DJLINK_GUI_EVENT_OTHER;
        object_stack[depth]=DJLINK_GUI_OBJECT_OTHER;
    }
    else ++totals.errors;
    ++depth; ++totals.calls[kind];
}
bool djlink_gui_cost_active(void) { return active; }
void djlink_gui_cost_event_enter(unsigned event, unsigned object)
{
    djlink_gui_cost_enter(DJLINK_GUI_COST_EVENT);
    if (!active || !depth || depth>16) return;
    if (event>=DJLINK_GUI_EVENT_COUNT || object>=DJLINK_GUI_OBJECT_COUNT) {
        ++totals.errors; event=DJLINK_GUI_EVENT_OTHER; object=DJLINK_GUI_OBJECT_OTHER;
    }
    event_stack[depth-1]=event; object_stack[depth-1]=object;
    ++totals.event_calls[event]; ++totals.object_calls[object];
}
void djlink_gui_cost_leave(void)
{
    if (!active) return;
    charge(esp_timer_get_time());
    if (depth) --depth;
    else ++totals.errors;
}
djlink_gui_cost_t djlink_gui_cost_take(void)
{
    djlink_gui_cost_t result=totals;
    if (active || depth) ++result.errors;
    totals=(djlink_gui_cost_t){0}; active=false; depth=0;
    return result;
}
