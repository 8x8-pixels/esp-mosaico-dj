#include "djlink_gui_model.h"

#include <string.h>
#include <math.h>

unsigned djlink_gui_mock_command(const char *line, size_t length)
{
    if (!line) return 0;
    if (length && line[length - 1] == '\r') length--;
    const char *commands[] = {"gui mock deck", "gui mock browser", "gui mock cues"};
    for (unsigned scene = 0; scene < 3; scene++) {
        size_t expected = strlen(commands[scene]);
        if (length == expected && !memcmp(line, commands[scene], expected)) return scene + 1;
    }
    return 0;
}

int djlink_gui_jog_speed(djlink_gui_jog_t *jog, bool down, unsigned point_x, unsigned point_y, uint32_t time_ms)
{
    return djlink_gui_jog_speed_at(jog, down, point_x, point_y, time_ms, 240, 230, 140);
}

int djlink_gui_jog_speed_at(djlink_gui_jog_t *jog, bool down, unsigned point_x, unsigned point_y,
    uint32_t time_ms, int center_x, int center_y, int radius)
{
    if (!jog) return 0;
    if (!down || point_x > 479 || point_y > 479) { *jog = (djlink_gui_jog_t){0}; return 0; }
    if (center_x < 0 || center_x > 479 || center_y < 0 || center_y > 479 || radius < 45 || radius > 480) {
        *jog = (djlink_gui_jog_t){0};
        return 0;
    }
    int delta_x = (int)point_x - center_x, delta_y = (int)point_y - center_y;
    int radius_squared = delta_x * delta_x + delta_y * delta_y;
    if (radius_squared < 45 * 45 || radius_squared > radius * radius) { *jog = (djlink_gui_jog_t){0}; return 0; }
    float angle = atan2f((float)delta_y, (float)delta_x);
    uint32_t elapsed = time_ms - jog->time_ms;
    float delta = angle - jog->angle;
    if (delta > 3.14159265f) delta -= 6.2831853f;
    if (delta < -3.14159265f) delta += 6.2831853f;
    if (jog->tracking && !elapsed) return jog->speed;
    bool valid = jog->tracking && elapsed <= 80 && fabsf(delta) <= 1.5707964f;
    jog->tracking = true;
    jog->angle = angle;
    jog->time_ms = time_ms;
    if (!valid) { jog->motion_ms = time_ms; jog->speed = 0; return 0; }
    uint32_t motion_elapsed = time_ms - jog->motion_ms;
    if (delta == 0.0f) {
        if (motion_elapsed >= 80) {
            jog->speed = 0;
            jog->motion_ms = time_ms;
        }
        return jog->speed;
    }
    if (!jog->speed && motion_elapsed > 80) motion_elapsed = elapsed;
    float speed = delta * 286478.9f / (float)motion_elapsed;
    jog->motion_ms = time_ms;
    jog->speed = speed > 6000 ? 6000 : speed < -6000 ? -6000 : (int)speed;
    return jog->speed;
}

static djlink_gui_command_t hit(unsigned point_x, unsigned point_y, unsigned scene)
{
    if (scene == 4) return point_x >= 360 && point_x < 456 && point_y >= 12 && point_y < 44 ?
        (djlink_gui_command_t){DJLINK_GUI_SCRATCH_END, 0} : (djlink_gui_command_t){0};
    if (point_x >= 220 && point_x < 348 && point_y >= 12 && point_y < 44)
        return (djlink_gui_command_t){DJLINK_GUI_SCENE, scene ? 0 : 1};
    if (point_x >= 360 && point_x < 456 && point_y >= 12 && point_y < 44)
        return (djlink_gui_command_t){DJLINK_GUI_SEEK_START, 0};
    if (!scene && point_x >= 24 && point_x < 456 && point_y >= 92 && point_y < 292 && (point_y - 92) % 40 < 36)
        return (djlink_gui_command_t){DJLINK_GUI_SELECT, (point_y - 92) / 40};
    if (scene && point_y >= 100 && point_y < 284 && (point_y - 100) % 48 < 40 &&
        ((point_x >= 24 && point_x < 232) || (point_x >= 248 && point_x < 456))) {
        unsigned slot = ((point_y - 100) / 48) * 2 + (point_x >= 248 ? 1 : 0);
        return (djlink_gui_command_t){scene == 2 ? DJLINK_GUI_CUE_SET : scene == 3 ? DJLINK_GUI_CUE_CLEAR : DJLINK_GUI_CUE_GO, slot};
    }
    if (point_y >= 296 && point_y < 332) {
        if (point_x >= 24 && point_x < 144) return scene ? (djlink_gui_command_t){DJLINK_GUI_SCENE, scene == 2 ? 1 : 2} :
            (djlink_gui_command_t){DJLINK_GUI_PAGE_PREV, 0};
        if (point_x >= 336 && point_x < 456) return scene ? (djlink_gui_command_t){DJLINK_GUI_SCENE, scene == 3 ? 1 : 3} :
            (djlink_gui_command_t){DJLINK_GUI_PAGE_NEXT, 0};
        if (point_x >= 152 && point_x < 236) return (djlink_gui_command_t){DJLINK_GUI_SEEK_BACK, 0};
        if (point_x >= 244 && point_x < 328) return (djlink_gui_command_t){DJLINK_GUI_SEEK_FORWARD, 0};
    }
    if (point_y >= 344 && point_y < 388) {
        if (point_x >= 24 && point_x < 224) return (djlink_gui_command_t){DJLINK_GUI_PLAY_PAUSE, 0};
        if (point_x >= 256 && point_x < 456) return (djlink_gui_command_t){DJLINK_GUI_RATE, 1000};
    }
    return (djlink_gui_command_t){0};
}

static unsigned rate_at(unsigned point_x)
{
    if (point_x < 32) point_x = 32;
    if (point_x > 448) point_x = 448;
    return 840 + ((point_x - 32) * 320 + 208) / 416;
}

bool djlink_gui_touch_scene(djlink_gui_gesture_t *gesture, bool down, unsigned point_x, unsigned point_y,
    unsigned scene, djlink_gui_command_t *command)
{
    if (!gesture || !command || scene > 4) return false;
    if (!down) {
        bool activate = gesture->held && !gesture->dragging;
        djlink_gui_command_t released = hit(point_x, point_y, scene);
        activate = activate && released.action == gesture->pressed.action &&
                   released.value == gesture->pressed.value && released.action != DJLINK_GUI_NONE && scene == gesture->scene;
        *command = gesture->pressed;
        *gesture = (djlink_gui_gesture_t){0};
        return activate;
    }
    if (!gesture->held) {
        gesture->held = true;
        gesture->scene = scene;
        gesture->dragging = scene != 4 && point_x >= 24 && point_x < 456 && point_y >= 404 && point_y < 440;
        gesture->pressed = hit(point_x, point_y, scene);
        gesture->last_rate = 0;
    }
    if (scene != gesture->scene) {
        gesture->pressed = (djlink_gui_command_t){0};
        gesture->dragging = false;
        return false;
    }
    if (gesture->dragging) {
        unsigned rate = rate_at(point_x);
        if (rate == gesture->last_rate) return false;
        gesture->last_rate = rate;
        *command = (djlink_gui_command_t){DJLINK_GUI_RATE, rate};
        return true;
    }
    return false;
}

bool djlink_gui_touch(djlink_gui_gesture_t *gesture, bool down, unsigned point_x, unsigned point_y,
                      djlink_gui_command_t *command)
{
    return djlink_gui_touch_scene(gesture, down, point_x, point_y, 0, command);
}
