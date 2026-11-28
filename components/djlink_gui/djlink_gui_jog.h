#pragma once
#include "lvgl.h"

/* Render-task-owned, retained RGB565 background and composition. */
lv_obj_t *djlink_gui_jog_create(lv_obj_t *screen);
void djlink_gui_jog_sync(bool requested);
void djlink_gui_jog_update(bool visible, unsigned angle);

#ifndef ESP_PLATFORM
/* Select the legacy scene at its next rebuild for pixel-reference tests. */
void djlink_gui_jog_enable(bool enabled);
#endif
