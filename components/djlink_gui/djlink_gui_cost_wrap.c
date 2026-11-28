#include "djlink_gui_cost.h"
#include "djlink_gui_scene.h"
#include "src/draw/sw/lv_draw_sw.h"
#define WRAP(name,type,kind) \
    void __real_##name(lv_draw_task_t *t, type *dsc, const lv_area_t *area); \
    void __wrap_##name(lv_draw_task_t *t, type *dsc, const lv_area_t *area) { \
        djlink_gui_cost_enter(kind); \
        __real_##name(t,dsc,area); \
        djlink_gui_cost_leave(); \
    }
WRAP(lv_draw_sw_image, const lv_draw_image_dsc_t, DJLINK_GUI_COST_IMAGE)
WRAP(lv_draw_sw_fill, lv_draw_fill_dsc_t, DJLINK_GUI_COST_FILL)
WRAP(lv_draw_sw_label, const lv_draw_label_dsc_t, DJLINK_GUI_COST_LABEL)
WRAP(lv_draw_sw_arc, const lv_draw_arc_dsc_t, DJLINK_GUI_COST_ARC)
WRAP(lv_draw_sw_border, const lv_draw_border_dsc_t, DJLINK_GUI_COST_BORDER)
WRAP(lv_draw_sw_box_shadow, const lv_draw_box_shadow_dsc_t, DJLINK_GUI_COST_SHADOW)

void __real_lv_draw_line_iterate(lv_draw_task_t *t, lv_draw_line_dsc_t *dsc,
    void (*callback)(lv_draw_task_t *, const lv_draw_line_dsc_t *));
void __wrap_lv_draw_line_iterate(lv_draw_task_t *t, lv_draw_line_dsc_t *dsc,
    void (*callback)(lv_draw_task_t *, const lv_draw_line_dsc_t *))
{
    djlink_gui_cost_enter(DJLINK_GUI_COST_LINE);
    __real_lv_draw_line_iterate(t,dsc,callback);
    djlink_gui_cost_leave();
}
void __real_lv_draw_dispatch(void);
void __wrap_lv_draw_dispatch(void)
{
    djlink_gui_cost_enter(DJLINK_GUI_COST_DISPATCH);
    __real_lv_draw_dispatch();
    djlink_gui_cost_leave();
}
lv_result_t __real_lv_obj_send_event(lv_obj_t *obj, lv_event_code_t code, void *param);
lv_result_t __wrap_lv_obj_send_event(lv_obj_t *obj, lv_event_code_t code, void *param)
{
    if (!djlink_gui_cost_active()) return __real_lv_obj_send_event(obj,code,param);
    unsigned kind=DJLINK_GUI_EVENT_OTHER;
    switch (code) {
    case LV_EVENT_DRAW_MAIN: kind=DJLINK_GUI_EVENT_MAIN; break;
    case LV_EVENT_COVER_CHECK: kind=DJLINK_GUI_EVENT_COVER; break;
    case LV_EVENT_DRAW_MAIN_BEGIN: case LV_EVENT_DRAW_MAIN_END: kind=DJLINK_GUI_EVENT_EDGE; break;
    case LV_EVENT_DRAW_POST_BEGIN: case LV_EVENT_DRAW_POST: case LV_EVENT_DRAW_POST_END:
        kind=DJLINK_GUI_EVENT_POST; break;
    case LV_EVENT_GET_SELF_SIZE: case LV_EVENT_REFR_EXT_DRAW_SIZE: kind=DJLINK_GUI_EVENT_SIZE; break;
    default: break;
    }
    djlink_gui_cost_event_enter(kind, djlink_gui_scene_cost_object(obj));
    lv_result_t result=__real_lv_obj_send_event(obj,code,param);
    djlink_gui_cost_leave();
    return result;
}
#define ALLOC_WRAP(name) \
    void *__real_##name(size_t size); \
    void *__wrap_##name(size_t size) { \
        djlink_gui_cost_enter(DJLINK_GUI_COST_ALLOC); \
        void *result=__real_##name(size); \
        djlink_gui_cost_leave(); return result; \
    }
ALLOC_WRAP(lv_malloc)
ALLOC_WRAP(lv_malloc_zeroed)
void *__real_lv_realloc(void *data, size_t size);
void *__wrap_lv_realloc(void *data, size_t size)
{
    djlink_gui_cost_enter(DJLINK_GUI_COST_ALLOC);
    void *result=__real_lv_realloc(data,size);
    djlink_gui_cost_leave(); return result;
}
void __real_lv_free(void *data);
void __wrap_lv_free(void *data)
{
    djlink_gui_cost_enter(DJLINK_GUI_COST_ALLOC);
    __real_lv_free(data);
    djlink_gui_cost_leave();
}
