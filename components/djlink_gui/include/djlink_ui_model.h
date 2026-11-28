#pragma once

#include <stdbool.h>
#include <stdint.h>
unsigned djlink_ui_bpm_x100_ppm(unsigned native_bpm_x100, uint32_t rate_ppm);

#define DJLINK_UI_NO_TRACK UINT32_MAX
#define DJLINK_UI_SCROLL_SECONDS 6u
#define DJLINK_UI_REFRESH_Q3_US 50000ULL /* 1/3 us units: exactly 60 periods/s */
#define DJLINK_UI_JOG_REV_FRAMES 86400u
#define DJLINK_UI_WAVE_TOP 20u
#define DJLINK_UI_WAVE_HEIGHT 66u
#define DJLINK_UI_WAVE_TOUCH_HEIGHT 76u
#define DJLINK_UI_WAVE_DECK_WIDTH 328u
#define DJLINK_UI_WAVE_CUE_WIDTH 416u

typedef struct { bool visible; unsigned top, height; } djlink_ui_scroll_indicator_t;
djlink_ui_scroll_indicator_t djlink_ui_scroll_indicator(uint32_t total, uint32_t first);
unsigned djlink_ui_bpm_x100(unsigned native_bpm_x100, unsigned requested_rate);
unsigned djlink_ui_jog_angle(uint32_t position);
unsigned djlink_ui_refresh_wait_ms(uint64_t now_q3, uint64_t next_publish_q3);
uint64_t djlink_ui_refresh_next(uint64_t now_q3, uint64_t next_publish_q3);

typedef enum { DJLINK_UI_DECK, DJLINK_UI_BROWSER, DJLINK_UI_CUES, DJLINK_UI_USB, DJLINK_UI_LIBRARY } djlink_ui_screen_t;
typedef enum { DJLINK_UI_TRACKS, DJLINK_UI_PLAYLIST, DJLINK_UI_SETTINGS } djlink_ui_category_t;
typedef enum {
    DJLINK_UI_NONE, DJLINK_UI_OPEN_BROWSER, DJLINK_UI_RETURN_DECK, DJLINK_UI_OPEN_CUES,
    DJLINK_UI_SELECT, DJLINK_UI_SCROLL, DJLINK_UI_CATEGORY, DJLINK_UI_LOAD,
    DJLINK_UI_CONFIRM, DJLINK_UI_CANCEL, DJLINK_UI_PLAY, DJLINK_UI_CUE, DJLINK_UI_SYNC,
    DJLINK_UI_RATE, DJLINK_UI_JOG_BEGIN, DJLINK_UI_JOG_END, DJLINK_UI_PAD, DJLINK_UI_PAD_EDIT, DJLINK_UI_OUTPUT,
    DJLINK_UI_SEEK_PREVIEW, DJLINK_UI_SEEK, DJLINK_UI_ZOOM_IN, DJLINK_UI_ZOOM_OUT,
    DJLINK_UI_VOLUME, DJLINK_UI_BRIGHTNESS, DJLINK_UI_SAVE_SETTINGS,
    DJLINK_UI_MSC, DJLINK_UI_USB_EXIT,
    DJLINK_UI_SETTINGS_PAGE, DJLINK_UI_QUANTIZE, DJLINK_UI_TOGGLE_CUE_EDIT, DJLINK_UI_SNAP, DJLINK_UI_SETTINGS_SCROLL, DJLINK_UI_BEAT_JUMP,
} djlink_ui_action_t;

typedef struct { djlink_ui_action_t action; int value; } djlink_ui_event_t;
typedef enum {
    DJLINK_UI_WORK_LOAD, DJLINK_UI_WORK_PAUSE, DJLINK_UI_WORK_CUE_GO,
    DJLINK_UI_WORK_JOG_BEGIN, DJLINK_UI_WORK_JOG_END, DJLINK_UI_WORK_OUTPUT, DJLINK_UI_WORK_SEEK, DJLINK_UI_WORK_CUE_SET, DJLINK_UI_WORK_CUE_CLEAR, DJLINK_UI_WORK_NORMAL_RETURN, DJLINK_UI_WORK_NORMAL_PREVIEW,
    DJLINK_UI_WORK_VOLUME, DJLINK_UI_WORK_BRIGHTNESS, DJLINK_UI_WORK_SAVE_SETTINGS,
    DJLINK_UI_WORK_MSC, DJLINK_UI_WORK_USB_EXIT, DJLINK_UI_WORK_QUANTIZE, DJLINK_UI_WORK_SNAP, DJLINK_UI_WORK_BEAT_JUMP, DJLINK_UI_WORK_PREPARE, DJLINK_UI_WORK_NONE,
} djlink_ui_work_t;
typedef struct {
    uint32_t id, generation, track;
    djlink_ui_work_t operation;
    unsigned argument;
    uint32_t position;
    unsigned quantize_divisor;
    uint32_t touch_ms;
} djlink_ui_load_t;
typedef struct {
    djlink_ui_screen_t screen;
    djlink_ui_category_t category;
    uint32_t total, selected, loaded, scroll, generation, revision, serial;
    bool pair_confirming;
    uint32_t playlist_node, playlist_total, tracks_scroll, playlist_scroll;
    uint32_t tracks_selected, playlist_selected;
    bool playlist_tracks;
    uint32_t wave_start, wave_end;
    unsigned wave_bpm_x100; // Native source BPM; Deck scroll spans eight beats; Cues spans twelve.
    bool wave_scroll;
    bool confirming, loading;
    bool msc_confirming;
    unsigned settings_page;
    unsigned settings_scroll;
    bool cue_edit;
    djlink_ui_load_t request;
} djlink_ui_model_t;

typedef struct {
    struct { bool valid; uint32_t ms, revision; unsigned x, y; } rate_tap;
    bool held, moved, emitted;
    unsigned start_x, start_y, last_y, last_rate;
    uint32_t revision, start_ms;
    djlink_ui_event_t owner;
} djlink_ui_contact_t;
bool djlink_ui_follow_head(djlink_ui_model_t *model, uint32_t position, uint32_t duration);
unsigned djlink_ui_wave_width(const djlink_ui_model_t *model);
bool djlink_ui_wave_x(uint32_t position, uint32_t duration, uint32_t start, uint32_t end,
    unsigned width, unsigned *offset);
bool djlink_ui_wave_mode(djlink_ui_model_t *model, bool scroll, uint32_t position, uint32_t duration);
bool djlink_ui_playhead_x(const djlink_ui_model_t *model,uint32_t position,uint32_t duration,
    unsigned width,bool preview,unsigned *offset);

void djlink_ui_init(djlink_ui_model_t *model, uint32_t total, uint32_t loaded);
bool djlink_ui_navigate(djlink_ui_model_t *model, djlink_ui_screen_t screen);
bool djlink_ui_select(djlink_ui_model_t *model, uint32_t track);
void djlink_ui_scroll(djlink_ui_model_t *model, int rows);
uint32_t djlink_ui_browser_count(const djlink_ui_model_t *model);
void djlink_ui_category(djlink_ui_model_t *model, djlink_ui_category_t category);
bool djlink_ui_load(djlink_ui_model_t *model, bool playing, djlink_ui_load_t *request);
bool djlink_ui_confirm(djlink_ui_model_t *model, bool accept, djlink_ui_load_t *request);
bool djlink_ui_complete(djlink_ui_model_t *model, djlink_ui_load_t request, bool success);
bool djlink_ui_touch(djlink_ui_contact_t *contact, const djlink_ui_model_t *model,
    bool down, unsigned point_x, unsigned point_y, uint32_t time_ms, djlink_ui_event_t *event);
bool djlink_ui_cancel_contact(djlink_ui_contact_t *contact, djlink_ui_event_t *event);

typedef struct {
    djlink_ui_event_t event;
    uint32_t generation, revision, epoch, contact;
    uint32_t position;
    unsigned quantize_divisor;
    unsigned snap_divisor;
    uint32_t touch_ms;
    bool position_valid;
} djlink_ui_input_t;

bool djlink_ui_input_current(const djlink_ui_model_t *model, uint32_t epoch, const djlink_ui_input_t *input);
bool djlink_ui_request_equal(djlink_ui_load_t first, djlink_ui_load_t second);

typedef struct { uint32_t contact, retry_ms; bool retry_pending; } djlink_ui_jog_owner_t;
djlink_ui_work_t djlink_ui_jog_release_work(djlink_ui_jog_owner_t *owner, uint32_t wanted,
    uint32_t updated_ms, uint32_t now_ms, bool scratching, bool busy);
