#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef struct {
    uint32_t samples, wave_build_us, image_us, submit_us, errors;
} djlink_gui_cost_counters_t;
enum { DJLINK_GUI_COST_BUILD, DJLINK_GUI_COST_IMAGE, DJLINK_GUI_COST_FILL,
       DJLINK_GUI_COST_LABEL, DJLINK_GUI_COST_ARC, DJLINK_GUI_COST_BORDER,
       DJLINK_GUI_COST_SHADOW, DJLINK_GUI_COST_LINE, DJLINK_GUI_COST_EVENT,
       DJLINK_GUI_COST_DISPATCH, DJLINK_GUI_COST_ALLOC, DJLINK_GUI_COST_FLUSH,
       DJLINK_GUI_COST_WAIT, DJLINK_GUI_COST_COUNT };
enum { DJLINK_GUI_EVENT_MAIN, DJLINK_GUI_EVENT_COVER, DJLINK_GUI_EVENT_EDGE,
       DJLINK_GUI_EVENT_POST, DJLINK_GUI_EVENT_SIZE, DJLINK_GUI_EVENT_OTHER, DJLINK_GUI_EVENT_COUNT };
enum { DJLINK_GUI_OBJECT_WAVE, DJLINK_GUI_OBJECT_OVERLAY, DJLINK_GUI_OBJECT_MARKER,
       DJLINK_GUI_OBJECT_JOG, DJLINK_GUI_OBJECT_LABEL, DJLINK_GUI_OBJECT_OTHER, DJLINK_GUI_OBJECT_COUNT };
typedef struct {
    uint64_t us[DJLINK_GUI_COST_COUNT], refresh_us;
    uint32_t calls[DJLINK_GUI_COST_COUNT], samples, errors;
    uint64_t event_us[DJLINK_GUI_EVENT_COUNT], object_us[DJLINK_GUI_OBJECT_COUNT];
    uint32_t event_calls[DJLINK_GUI_EVENT_COUNT], object_calls[DJLINK_GUI_OBJECT_COUNT];
} djlink_gui_cost_t;
void djlink_gui_cost_start(bool sample);
void djlink_gui_cost_finish(void);
void djlink_gui_cost_enter(unsigned kind);
void djlink_gui_cost_leave(void);
bool djlink_gui_cost_active(void);
void djlink_gui_cost_event_enter(unsigned event, unsigned object);
djlink_gui_cost_t djlink_gui_cost_take(void);
void djlink_gui_cost_read_counters(djlink_gui_cost_counters_t *out);
