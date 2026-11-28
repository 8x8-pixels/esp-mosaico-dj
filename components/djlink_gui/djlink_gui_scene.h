#pragma once

#include "lvgl.h"
#include "djlink_ui_snapshot.h"

void djlink_gui_scene_update(lv_obj_t *screen, const djlink_ui_snapshot_t *view);
unsigned djlink_gui_scene_cost_object(const lv_obj_t *object);
