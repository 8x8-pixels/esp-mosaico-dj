#pragma once

#include "lvgl.h"

#define DJLINK_GUI_DRAW_ROWS 96u
#define DJLINK_GUI_DRAW_PIXELS (480u * DJLINK_GUI_DRAW_ROWS)
#define DJLINK_GUI_DRAW_BYTES (DJLINK_GUI_DRAW_PIXELS * 2u)

static inline void djlink_gui_align_area(lv_event_t *event)
{
    lv_area_t *area = lv_event_get_param(event);
    // CO5300 CASET/RASET require even start and extent. Keep the BSP 4-column rounding.
    area->x1 &= ~3;
    area->x2 |= 3;
    if (area->x1 < 0) area->x1 = 0;
    if (area->x2 > 479) area->x2 = 479;
    area->y1 &= ~1;
    area->y2 |= 1;
    if (area->y1 < 0) area->y1 = 0;
    if (area->y2 > 479) area->y2 = 479;
}
