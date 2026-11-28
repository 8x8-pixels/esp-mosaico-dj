#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

unsigned djlink_gui_mock_command(const char *line, size_t length);

typedef enum {
    DJLINK_GUI_NONE, DJLINK_GUI_SELECT, DJLINK_GUI_PAGE_PREV, DJLINK_GUI_PAGE_NEXT,
    DJLINK_GUI_PLAY_PAUSE, DJLINK_GUI_RATE,
    DJLINK_GUI_SEEK_START, DJLINK_GUI_SEEK_BACK, DJLINK_GUI_SEEK_FORWARD,
    DJLINK_GUI_SCENE, DJLINK_GUI_CUE_SET, DJLINK_GUI_CUE_GO, DJLINK_GUI_CUE_CLEAR,
    DJLINK_GUI_SCRATCH_END,
} djlink_gui_action_t;

typedef struct {
    djlink_gui_action_t action;
    unsigned value;
} djlink_gui_command_t;

typedef struct {
    bool held, dragging;
    djlink_gui_command_t pressed;
    unsigned last_rate;
    unsigned scene;
} djlink_gui_gesture_t;

typedef struct {
    bool tracking;
    float angle;
    uint32_t time_ms;
    uint32_t motion_ms;
    int speed;
} djlink_gui_jog_t;

int djlink_gui_jog_speed(djlink_gui_jog_t *jog, bool down, unsigned point_x, unsigned point_y, uint32_t time_ms);
int djlink_gui_jog_speed_at(djlink_gui_jog_t *jog, bool down, unsigned point_x, unsigned point_y,
    uint32_t time_ms, int center_x, int center_y, int radius);

bool djlink_gui_touch(djlink_gui_gesture_t *gesture, bool down, unsigned point_x, unsigned point_y,
                      djlink_gui_command_t *command);
bool djlink_gui_touch_scene(djlink_gui_gesture_t *gesture, bool down, unsigned point_x, unsigned point_y,
    unsigned scene, djlink_gui_command_t *command);
