#include "djlink_gui_mock.h"

#include <stdio.h>

static lv_obj_t *rectangle(lv_obj_t *parent, int left, int top, int width, int height, unsigned color, int radius)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(object, left, top);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(object, radius, 0);
    return object;
}

static lv_obj_t *text(lv_obj_t *parent, int left, int top, int width, const char *value, bool centered)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_pos(label, left, top);
    lv_obj_set_width(label, width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_label_set_text(label, value);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(0xedf4fa), 0);
    lv_obj_set_style_text_align(label, centered ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    return label;
}

static void deck_label(lv_obj_t *screen, int left, int top, int width, const char *value)
{
    lv_obj_t *label = text(screen, left, top, width, value, true);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_18, 0);
}

static void button(lv_obj_t *parent, int left, int top, int width, int height, const char *value, unsigned color)
{
    lv_obj_t *object = rectangle(parent, left, top, width, height, color, 7);
    text(object, 0, (height - 24) / 2, width, value, true);
}

static void bpm(lv_obj_t *screen, int left, int top)
{
    const unsigned masks[] = {0x06, 0x7f, 0x3f, 0x3f, 0x3f};
    const int segments[7][4] = {{4, 0, 16, 4}, {20, 4, 4, 18}, {20, 26, 4, 18},
        {4, 44, 16, 4}, {0, 26, 4, 18}, {0, 4, 4, 18}, {4, 22, 16, 4}};
    for (unsigned digit = 0; digit < 5; digit++) {
        if (digit == 3) {
            rectangle(screen, left, top + 42, 5, 5, 0xedf4fa, 1);
            left += 10;
        }
        for (unsigned segment = 0; segment < 7; segment++) {
            if (!(masks[digit] & (1U << segment))) continue;
            rectangle(screen, left + segments[segment][0], top + segments[segment][1],
                segments[segment][2], segments[segment][3], 0xedf4fa, 1);
        }
        left += 28;
    }
}

static void deck(lv_obj_t *screen)
{
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x101720), 0);
    rectangle(screen, 8, 8, 360, 96, 0x192635, 6);
    for (unsigned grid = 0; grid < 5; grid++) rectangle(screen, 64 + (int)grid * 60, 12, 1, 88, 0x31515e, 0);
    for (unsigned bar = 0; bar < 25; bar++) {
        int height = 12 + (int)(bar * 29 % 73);
        rectangle(screen, 14 + (int)bar * 14, 56 - height / 2, 3, height, 0x61d9c4, 0);
    }
    rectangle(screen, 187, 10, 2, 92, 0xffbe68, 0);
    rectangle(screen, 376, 8, 96, 96, 0x284c56, 12);
    deck_label(screen, 376, 46, 96, "BROWSE");
    rectangle(screen, 20, 124, 168, 168, 0x805d31, 0);
    rectangle(screen, 188, 124, 168, 168, 0x243e4d, 0);
    rectangle(screen, 20, 292, 168, 168, 0x304253, 0);
    rectangle(screen, 188, 292, 168, 168, 0x296252, 0);
    rectangle(screen, 17, 121, 342, 342, 0x101720, LV_RADIUS_CIRCLE);
    lv_obj_t *wheel = rectangle(screen, 26, 130, 324, 324, 0x10222d, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(wheel, 2, 0);
    lv_obj_set_style_border_color(wheel, lv_color_hex(0x61d9c4), 0);
    lv_obj_t *ring = rectangle(screen, 46, 150, 284, 284, 0x10222d, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(0x31515e), 0);
    rectangle(screen, 186, 133, 5, 23, 0xffbe68, 0);
    deck_label(screen, 20, 124, 60, "HOT");
    deck_label(screen, 20, 144, 60, "CUE");
    deck_label(screen, 286, 134, 76, "SYNC");
    deck_label(screen, 16, 427, 70, "CUE");
    deck_label(screen, 298, 413, 64, "PLAY");
    deck_label(screen, 284, 435, 80, "/PAUSE");
    text(screen, 98, 235, 180, "BPM", true);
    bpm(screen, 114, 260);
    deck_label(screen, 88, 326, 200, "PLAYING / INT");
    deck_label(screen, 88, 356, 200, "01:24 / 03:52");
    rectangle(screen, 376, 112, 96, 360, 0x233747, 10);
    deck_label(screen, 376, 124, 96, "TEMPO");
    rectangle(screen, 420, 166, 8, 252, 0x0b1821, 4);
    for (unsigned tick = 0; tick < 7; tick++) rectangle(screen, 395, 166 + (int)tick * 42, 10, 2, 0x7896a8, 0);
    rectangle(screen, 392, 291, 64, 2, 0x7896a8, 0);
    rectangle(screen, 390, 278, 68, 28, 0x61d9c4, 5);
    rectangle(screen, 398, 291, 52, 2, 0x163038, 0);
    deck_label(screen, 376, 436, 96, "+0.00%");
}

static void browser(lv_obj_t *screen)
{
    text(screen, 16, 10, 240, "LIBRARY / MOCK", false);
    text(screen, 282, 10, 182, "PLAYING", true);
    button(screen, 16, 48, 448, 56, "Tracks   |   Playlist   |   Settings", 0x263a4c);
    const char *titles[] = {"Unwelcome School", "Funky Road", "Shady Girls", "Let me think about it"};
    for (unsigned row = 0; row < 4; row++) {
        rectangle(screen, 16, 104 + (int)row * 64, 448, 64, row == 1 ? 0x314c60 : 0x1b2c3b, 0);
        text(screen, 28, 108 + (int)row * 64, 424, titles[row], false);
        text(screen, 28, 137 + (int)row * 64, 424, row ? "KARUT / 103 BPM" : "Mitsukiyo / 180 BPM", false);
    }
    text(screen, 16, 362, 320, "Selected: Funky Road", false);
    button(screen, 344, 360, 120, 48, "LOAD", 0x805d31);
    rectangle(screen, 0, 416, 480, 64, 0x12232c, 0);
    button(screen, 16, 424, 112, 48, "DECK", 0x284c56);
    text(screen, 144, 420, 200, "Unwelcome School", false);
    text(screen, 144, 448, 200, "01:24 / 03:52", false);
    button(screen, 360, 424, 104, 48, "PAUSE", 0x296252);
}

static void cues(lv_obj_t *screen)
{
    rectangle(screen, 16, 16, 448, 80, 0x101b26, 5);
    for (unsigned bar = 0; bar < 22; bar++) {
        int height = 12 + (int)(bar * 29 % 57);
        rectangle(screen, 22 + (int)bar * 20, 56 - height / 2, 3, height, 0x61d9c4, 0);
    }
    rectangle(screen, 239, 18, 2, 76, 0xffbe68, 0);
    const char *times[] = {"00:10.55", "00:32.00", "01:04.00"};
    for (unsigned slot = 0; slot < 6; slot++) {
        char value[24];
        snprintf(value, sizeof(value), "%c   %s", 'A' + slot, slot < 3 ? times[slot] : "--");
        button(screen, slot % 2 ? 248 : 16, 112 + (int)(slot / 2) * 96, 216, 80, value,
            slot < 3 ? 0x805d31 : 0x304253);
    }
    button(screen, 16, 416, 448, 48, "RETURN TO JOG", 0x284c56);
}

void djlink_gui_mock_draw(lv_obj_t *screen, unsigned scene)
{
    if (scene == 1) deck(screen);
    else if (scene == 2) browser(screen);
    else cues(screen);
}
