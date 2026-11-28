#pragma once

#include "djlink_ui_snapshot.h"
#include "djlink_gui.h"

esp_err_t djlink_gui_runtime_init(unsigned mock_scene);
void djlink_gui_runtime_destroy(void);
void djlink_gui_runtime_mock(unsigned scene);
void djlink_gui_runtime_leave_msc(void);
void djlink_gui_runtime_control(void);
// Single-contact interpreter. Hardware input must use points() for arbitration.
bool djlink_gui_runtime_touch(bool down, unsigned point_x, unsigned point_y, uint32_t time_ms);
typedef struct { unsigned x, y, id; } djlink_ui_point_t;
bool djlink_gui_runtime_points(const djlink_ui_point_t *points, unsigned count, uint32_t time_ms);
void djlink_gui_runtime_cancel_touch(void);
void djlink_gui_runtime_read_counters(djlink_gui_counters_t *out);
bool djlink_gui_runtime_view(djlink_ui_snapshot_t *snapshot);
void djlink_gui_runtime_visible(const djlink_ui_snapshot_t *snapshot);
