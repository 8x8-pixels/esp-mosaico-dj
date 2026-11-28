#include "djlink_rate.h"
#include "djlink_ui_model.h"

unsigned djlink_ui_bpm_x100(unsigned native_bpm_x100, unsigned requested_rate)
{
    if (!native_bpm_x100 || native_bpm_x100 > UINT16_MAX) return 0;
    if (!requested_rate) requested_rate = 1000;
    if (requested_rate < DJLINK_ENGINE_RATE_MIN) requested_rate = DJLINK_ENGINE_RATE_MIN;
    if (requested_rate > DJLINK_ENGINE_RATE_MAX) requested_rate = DJLINK_ENGINE_RATE_MAX;
    return (unsigned)(((uint64_t)native_bpm_x100 * requested_rate + 500) / 1000);
}
unsigned djlink_ui_bpm_x100_ppm(unsigned native_bpm_x100,uint32_t rate_ppm)
{
    if (!native_bpm_x100 || native_bpm_x100>UINT16_MAX) return 0;
    if (!rate_ppm) rate_ppm=DJLINK_RATE_UNITY_PPM;
    if (rate_ppm<DJLINK_ENGINE_RATE_MIN_PPM) rate_ppm=DJLINK_ENGINE_RATE_MIN_PPM;
    if (rate_ppm>DJLINK_ENGINE_RATE_MAX_PPM) rate_ppm=DJLINK_ENGINE_RATE_MAX_PPM;
    return (unsigned)(((uint64_t)native_bpm_x100*rate_ppm+500000)/1000000);
}

unsigned djlink_ui_wave_width(const djlink_ui_model_t *model)
{
    return model && model->screen == DJLINK_UI_CUES ? DJLINK_UI_WAVE_CUE_WIDTH : DJLINK_UI_WAVE_DECK_WIDTH;
}

djlink_ui_scroll_indicator_t djlink_ui_scroll_indicator(uint32_t total, uint32_t first)
{
    if (total <= 4) return (djlink_ui_scroll_indicator_t){0};
    unsigned height = (unsigned)(272ULL * 4 / total);
    if (height < 16) height = 16;
    uint32_t last = total - 4;
    if (first > last) first = last;
    return (djlink_ui_scroll_indicator_t){
        .visible = true, .top = (unsigned)((uint64_t)first * (272 - height) / last), .height = height,
    };
}

static bool rectangle(unsigned point_x, unsigned point_y, unsigned left, unsigned top, unsigned width, unsigned height)
{
    return point_x >= left && point_x < left + width && point_y >= top && point_y < top + height;
}

void djlink_ui_init(djlink_ui_model_t *model, uint32_t total, uint32_t loaded)
{
    if (!model) return;
    *model = (djlink_ui_model_t){.total = total, .selected = total ? 0 : DJLINK_UI_NO_TRACK,
        .loaded = loaded < total ? loaded : DJLINK_UI_NO_TRACK, .generation = 1, .revision = 1, .wave_end = 10000,
        .tracks_selected = total ? 0 : DJLINK_UI_NO_TRACK, .playlist_selected = DJLINK_UI_NO_TRACK};
}

bool djlink_ui_follow_head(djlink_ui_model_t *model, uint32_t position, uint32_t duration)
{
    if (!model || !model->wave_scroll || duration < 2) return false;
    if (position >= duration) position = duration - 1;
    unsigned center = (unsigned)((uint64_t)position * 10000 / (duration - 1));
    uint64_t window_frames = (uint64_t)DJLINK_UI_SCROLL_SECONDS * 48000;
    if (model->wave_bpm_x100 && model->wave_bpm_x100 <= UINT16_MAX)
        window_frames = (model->screen == DJLINK_UI_CUES ? 12ULL : 8ULL) * 60 * 48000 * 100 / model->wave_bpm_x100;
    uint64_t span64 = window_frames * 10000 / (duration - 1);
    unsigned span = span64 > 10000 ? 10000 : span64 ? (unsigned)span64 : 1;
    unsigned start = center > span / 2 ? center - span / 2 : 0;
    if (start > 10000 - span) start = 10000 - span;
    if (model->wave_start == start && model->wave_end == start + span) return false;
    model->wave_start = start; model->wave_end = start + span;
    return true;
}

bool djlink_ui_wave_mode(djlink_ui_model_t *model, bool scroll, uint32_t position, uint32_t duration)
{
    if (!model || model->revision == UINT32_MAX || model->wave_scroll == scroll || (scroll && duration < 2)) return false;
    djlink_ui_model_t next = *model;
    next.wave_scroll = scroll;
    if (scroll) djlink_ui_follow_head(&next, position, duration);
    else { next.wave_start = 0; next.wave_end = 10000; }
    next.revision++;
    *model = next;
    return true;
}
bool djlink_ui_playhead_x(const djlink_ui_model_t *model,uint32_t position,uint32_t duration,
    unsigned width,bool preview,unsigned *offset)
{
    if(!model || !djlink_ui_wave_x(position,duration,model->wave_start,model->wave_end,width,offset)) return false;
    if(model->wave_scroll && !preview && model->wave_start>0 && model->wave_end<10000)
        *offset=(width-2)/2;
    return true;
}

bool djlink_ui_navigate(djlink_ui_model_t *model, djlink_ui_screen_t screen)
{
    if (!model || screen > DJLINK_UI_CUES || screen < DJLINK_UI_DECK) return false;
    model->screen = screen;
    model->cue_edit = false;
    model->confirming = false;
    model->msc_confirming = false;
    model->revision++;
    return true;
}

bool djlink_ui_select(djlink_ui_model_t *model, uint32_t track)
{
    if (!model || model->screen != DJLINK_UI_BROWSER ||
        (model->category != DJLINK_UI_TRACKS && !(model->category == DJLINK_UI_PLAYLIST && model->playlist_tracks)) ||
        model->confirming || track >= model->total) return false;
    model->selected = track;
    return true;
}

uint32_t djlink_ui_browser_count(const djlink_ui_model_t *model)
{
    return !model ? 0 : model->category == DJLINK_UI_TRACKS ? model->total :
        model->category == DJLINK_UI_PLAYLIST ? model->playlist_total : 0;
}

void djlink_ui_scroll(djlink_ui_model_t *model, int rows)
{
    if (!model || model->screen != DJLINK_UI_BROWSER || model->category == DJLINK_UI_SETTINGS || model->confirming) return;
    int64_t next = (int64_t)model->scroll + rows;
    uint32_t total = djlink_ui_browser_count(model);
    uint32_t maximum = total > 4 ? total - 4 : 0;
    model->scroll = next < 0 ? 0 : next > maximum ? maximum : (uint32_t)next;
}

void djlink_ui_category(djlink_ui_model_t *model, djlink_ui_category_t category)
{
    if (!model || model->screen != DJLINK_UI_BROWSER || model->confirming ||
        category < DJLINK_UI_TRACKS || category > DJLINK_UI_SETTINGS) return;
    if (model->category != category) {
        if (model->category == DJLINK_UI_TRACKS) { model->tracks_scroll = model->scroll; model->tracks_selected = model->selected; }
        if (model->category == DJLINK_UI_PLAYLIST) { model->playlist_scroll = model->scroll; model->playlist_selected = model->selected; }
        model->category = category;
        model->scroll = category == DJLINK_UI_TRACKS ? model->tracks_scroll :
            category == DJLINK_UI_PLAYLIST ? model->playlist_scroll : 0;
        model->selected = category == DJLINK_UI_TRACKS ? model->tracks_selected :
            category == DJLINK_UI_PLAYLIST ? model->playlist_selected : DJLINK_UI_NO_TRACK;
        model->revision++;
    }
}

static bool begin_load(djlink_ui_model_t *model, djlink_ui_load_t *request)
{
    if (!request || model->serial == UINT32_MAX || model->generation == UINT32_MAX) return false;
    model->request.id = ++model->serial;
    model->request.generation = model->generation;
    model->loading = true;
    model->wave_start = 0;
    model->wave_end = 10000;
    model->wave_scroll = false;
    model->confirming = false;
    model->revision++;
    *request = model->request;
    return true;
}

bool djlink_ui_load(djlink_ui_model_t *model, bool playing, djlink_ui_load_t *request)
{
    if (!model || !request || model->loading || model->confirming || model->screen != DJLINK_UI_BROWSER ||
        (model->category != DJLINK_UI_TRACKS && !(model->category == DJLINK_UI_PLAYLIST && model->playlist_tracks)) || model->selected >= model->total ||
        model->serial == UINT32_MAX || model->generation == UINT32_MAX) return false;
    *request = (djlink_ui_load_t){0};
    model->request = (djlink_ui_load_t){.generation = model->generation, .track = model->selected};
    if (playing) {
        model->confirming = true;
        model->revision++;
        return false;
    }
    return begin_load(model, request);
}

bool djlink_ui_confirm(djlink_ui_model_t *model, bool accept, djlink_ui_load_t *request)
{
    if (!model || !model->confirming || model->loading) return false;
    if (!accept) {
        model->confirming = false;
        model->revision++;
        return false;
    }
    return begin_load(model, request);
}

bool djlink_ui_complete(djlink_ui_model_t *model, djlink_ui_load_t request, bool success)
{
    if (!model || !model->loading || request.id != model->request.id || request.generation != model->generation ||
        !djlink_ui_request_equal(request, model->request)) return false;
    model->loading = false;
    if (success) {
        model->loaded = request.track;
        model->generation++;
    }
    model->revision++;
    return true;
}

static djlink_ui_event_t hit(const djlink_ui_model_t *model, unsigned point_x, unsigned point_y)
{
    if(model->screen==DJLINK_UI_LIBRARY) {
        if(point_x>=32 && point_x<448 && point_y>=320 && point_y<380) return (djlink_ui_event_t){DJLINK_UI_LOAD,0};
        if(point_x>=32 && point_x<448 && point_y>=400 && point_y<460) return (djlink_ui_event_t){DJLINK_UI_MSC,0};
        return (djlink_ui_event_t){DJLINK_UI_NONE,0};
    }
    if (model->screen == DJLINK_UI_USB)
        return rectangle(point_x, point_y, 32, 336, 416, 64) ?
            (djlink_ui_event_t){DJLINK_UI_USB_EXIT, 0} : (djlink_ui_event_t){0};
    if (model->confirming || model->pair_confirming) {
        if (model->screen == DJLINK_UI_BROWSER && rectangle(point_x, point_y, 16, 424, 112, 48))
            return (djlink_ui_event_t){DJLINK_UI_RETURN_DECK, 0};
        if (rectangle(point_x, point_y, 32, 288, 192, 64)) return (djlink_ui_event_t){DJLINK_UI_CANCEL, 0};
        if (rectangle(point_x, point_y, 256, 288, 192, 64)) return (djlink_ui_event_t){DJLINK_UI_CONFIRM, 0};
        return (djlink_ui_event_t){0};
    }
    if (model->screen != DJLINK_UI_BROWSER && rectangle(point_x, point_y, 24, DJLINK_UI_WAVE_TOP,
        djlink_ui_wave_width(model), DJLINK_UI_WAVE_TOUCH_HEIGHT))
        return model->wave_scroll ? (djlink_ui_event_t){DJLINK_UI_BEAT_JUMP,
            point_x < 24+djlink_ui_wave_width(model)/2 ? -1 : 1} :
            (djlink_ui_event_t){DJLINK_UI_SEEK_PREVIEW, 0};
    if (model->screen == DJLINK_UI_BROWSER) {
        if (rectangle(point_x, point_y, 16, 424, 112, 48)) return (djlink_ui_event_t){DJLINK_UI_RETURN_DECK, 0};
        if (rectangle(point_x, point_y, model->category == DJLINK_UI_SETTINGS ? 328 : 360, 424,
            model->category == DJLINK_UI_SETTINGS ? 136 : 104, 48))
            return (djlink_ui_event_t){model->category == DJLINK_UI_SETTINGS ? DJLINK_UI_SAVE_SETTINGS : DJLINK_UI_LOAD, 0};
        if (model->category == DJLINK_UI_SETTINGS) {
            if (rectangle(point_x, point_y, 16, 128, 448, 48))
                return (djlink_ui_event_t){DJLINK_UI_SETTINGS_PAGE, (int)((point_x - 16) / 152)};
            if (model->settings_page == 0) {
                if (rectangle(point_x, point_y, 16, 212, 216, 48)) return (djlink_ui_event_t){DJLINK_UI_OUTPUT, 1};
                if (rectangle(point_x, point_y, 248, 212, 216, 48)) return (djlink_ui_event_t){DJLINK_UI_OUTPUT, 2};
                if (rectangle(point_x, point_y, 248, 280, 56, 48) || rectangle(point_x, point_y, 408, 280, 56, 48))
                    return (djlink_ui_event_t){DJLINK_UI_VOLUME, point_x < 304 ? -10 : 10};
                if (rectangle(point_x, point_y, 248, 344, 56, 48) || rectangle(point_x, point_y, 408, 344, 56, 48))
                    return (djlink_ui_event_t){DJLINK_UI_BRIGHTNESS, point_x < 304 ? -10 : 10};
            } else if (model->settings_page == 1 && rectangle(point_x, point_y, 16, 184, 448, 224)) {
                unsigned content_y = point_y - 184 + model->settings_scroll;
                unsigned section = content_y / 184;
                unsigned y = content_y % 184;
                djlink_ui_action_t action = section ? DJLINK_UI_QUANTIZE : DJLINK_UI_SNAP;
                if (rectangle(point_x, y, 16, 28, 216, 48)) return (djlink_ui_event_t){action, 16};
                if (rectangle(point_x, y, 248, 28, 216, 48)) return (djlink_ui_event_t){action, 32};
                if (rectangle(point_x, y, 16, 118, 448, 48)) {
                    unsigned index = (point_x - 16) / 114;
                    if (index < 4 && (point_x - 16) % 114 < 106) return (djlink_ui_event_t){action, 1 << index};
                }
            } else if (rectangle(point_x, point_y, 16, 354, 448, 48)) return (djlink_ui_event_t){DJLINK_UI_MSC, 0};
        }
        if (rectangle(point_x, point_y, 16, 48, 448, 80))
            return (djlink_ui_event_t){DJLINK_UI_CATEGORY, (int)((point_x - 16) * 3 / 448)};
        if (model->category != DJLINK_UI_SETTINGS && rectangle(point_x, point_y, 16, 128, 448, 280)) {
            uint32_t track = model->scroll + (point_y - 128) / 70;
            if (track < djlink_ui_browser_count(model)) return (djlink_ui_event_t){DJLINK_UI_SELECT, (int)track};
        }
    } else if (model->screen == DJLINK_UI_CUES) {
        if (rectangle(point_x, point_y, 16, 416, 288, 48)) return (djlink_ui_event_t){DJLINK_UI_RETURN_DECK, 0};
        if (rectangle(point_x, point_y, 320, 416, 144, 48)) return (djlink_ui_event_t){DJLINK_UI_TOGGLE_CUE_EDIT, 0};
        if (point_y >= 112 && point_y < 400 && (point_y - 112) % 96 < 80 &&
            (rectangle(point_x, point_y, 16, 112, 216, 288) || rectangle(point_x, point_y, 248, 112, 216, 288)))
            return (djlink_ui_event_t){model->cue_edit ? DJLINK_UI_PAD_EDIT : DJLINK_UI_PAD, (int)((point_y - 112) / 96 * 2 + (point_x >= 248))};
    } else {
        if (rectangle(point_x, point_y, 376, 8, 96, 96)) return (djlink_ui_event_t){DJLINK_UI_OPEN_BROWSER, 0};
        if (rectangle(point_x, point_y, 376, 152, 96, 280)) return (djlink_ui_event_t){DJLINK_UI_RATE, 0};
        int delta_x = (int)point_x - 188, delta_y = (int)point_y - 292;
        int squared = delta_x * delta_x + delta_y * delta_y;
        if (squared < 162 * 162) return (djlink_ui_event_t){DJLINK_UI_JOG_BEGIN, 0};
        if (squared >= 171 * 171 && rectangle(point_x, point_y, 20, 124, 336, 336)) {
            if (point_y < 292) return (djlink_ui_event_t){point_x < 188 ? DJLINK_UI_OPEN_CUES : DJLINK_UI_SYNC, 0};
            return (djlink_ui_event_t){point_x < 188 ? DJLINK_UI_CUE : DJLINK_UI_PLAY, 0};
        }
    }
    return (djlink_ui_event_t){0};
}

bool djlink_ui_cancel_contact(djlink_ui_contact_t *contact, djlink_ui_event_t *event)
{
    if (!contact || !event) return false;
    bool stop = contact->held && contact->owner.action == DJLINK_UI_JOG_BEGIN;
    *contact = (djlink_ui_contact_t){0};
    *event = (djlink_ui_event_t){stop ? DJLINK_UI_JOG_END : DJLINK_UI_NONE, 0};
    return stop;
}

unsigned djlink_ui_refresh_wait_ms(uint64_t now_q3, uint64_t next_publish_q3)
{
    if (now_q3 >= next_publish_q3) return 0;
    uint64_t remaining_ms = (next_publish_q3 - now_q3) / 3000;
    return remaining_ms < 20 ? (unsigned)remaining_ms : 20;
}

uint64_t djlink_ui_refresh_next(uint64_t now_q3, uint64_t next_publish_q3)
{
    if (now_q3 < next_publish_q3) return next_publish_q3;
    uint64_t late = now_q3 - next_publish_q3;
    return next_publish_q3 + (late / DJLINK_UI_REFRESH_Q3_US + 1) * DJLINK_UI_REFRESH_Q3_US;
}

unsigned djlink_ui_jog_angle(uint32_t position)
{
    return (unsigned)((position % DJLINK_UI_JOG_REV_FRAMES) * 360u / DJLINK_UI_JOG_REV_FRAMES);
}

bool djlink_ui_wave_x(uint32_t position, uint32_t duration, uint32_t start, uint32_t end,
    unsigned width, unsigned *offset)
{
    if (!offset || !duration || position >= duration || start >= end || end > 10000 || width < 2) return false;
    uint32_t first = (uint32_t)((uint64_t)(duration - 1) * start / 10000);
    uint32_t last = (uint32_t)((uint64_t)(duration - 1) * end / 10000);
    if (position < first || position > last) return false;
    *offset = last > first ? (unsigned)((uint64_t)(position - first) * (width - 2) / (last - first)) : 0;
    return true;
}

static unsigned magnitude(int value) { return (unsigned)(value < 0 ? -value : value); }

bool djlink_ui_touch(djlink_ui_contact_t *contact, const djlink_ui_model_t *model,
    bool down, unsigned point_x, unsigned point_y, uint32_t time_ms, djlink_ui_event_t *event)
{
    if (!contact || !model || !event) return false;
    *event = (djlink_ui_event_t){0};
    if (point_x >= 480 || point_y >= 480) {
        bool stop = djlink_ui_cancel_contact(contact, event);
        contact->held = down;
        contact->revision = model->revision;
        return stop;
    }
    if (contact->held && contact->revision != model->revision) {
        bool stop = djlink_ui_cancel_contact(contact, event);
        contact->held = down;
        contact->revision = model->revision;
        return stop;
    }
    if (!down) {
        if (!contact->held) return false; /* Idle polls must preserve tap history. */
        if (contact->owner.action == DJLINK_UI_RATE) {
            bool tap = !contact->moved && (uint32_t)(time_ms - contact->start_ms) <= 200 &&
                magnitude((int)point_x - (int)contact->start_x) <= 8 &&
                magnitude((int)point_y - (int)contact->start_y) <= 8 &&
                hit(model, point_x, point_y).action == DJLINK_UI_RATE;
            bool reset = tap && contact->rate_tap.valid && contact->rate_tap.revision == model->revision &&
                (uint32_t)(contact->start_ms - contact->rate_tap.ms) <= 300 &&
                magnitude((int)point_x - (int)contact->rate_tap.x) <= 24 &&
                magnitude((int)point_y - (int)contact->rate_tap.y) <= 24;
            *contact = (djlink_ui_contact_t){0};
            if (tap && !reset) {
                contact->rate_tap.valid = true;
                contact->rate_tap.ms = time_ms;
                contact->rate_tap.revision = model->revision;
                contact->rate_tap.x = point_x; contact->rate_tap.y = point_y;
            }
            if (reset) *event = (djlink_ui_event_t){DJLINK_UI_RATE, 1000};
            return reset;
        }
        if (contact->held && contact->owner.action == DJLINK_UI_SEEK_PREVIEW) {
            unsigned width = djlink_ui_wave_width(model);
            unsigned x = point_x < 24 ? 0 : point_x - 24;
            if (x >= width) x = width - 1;
            *contact = (djlink_ui_contact_t){0};
            *event = (djlink_ui_event_t){DJLINK_UI_SEEK, (int)(x * 10000 / (width - 1))};
            return true;
        }
        if (contact->owner.action == DJLINK_UI_JOG_BEGIN) return djlink_ui_cancel_contact(contact, event);
        djlink_ui_event_t released = hit(model, point_x, point_y);
        bool activate = contact->held && !contact->moved && !contact->emitted &&
            magnitude((int)point_x - (int)contact->start_x) <= 8 &&
            magnitude((int)point_y - (int)contact->start_y) <= 8 &&
            released.action == contact->owner.action && released.value == contact->owner.value;
        *event = activate ? released : (djlink_ui_event_t){0};
        *contact = (djlink_ui_contact_t){0};
        return event->action != DJLINK_UI_NONE;
    }
    if (!contact->held) {
        djlink_ui_contact_t previous = *contact;
        *contact = (djlink_ui_contact_t){.held = true, .start_x = point_x, .start_y = point_y,
            .last_y = point_y, .start_ms = time_ms, .revision = model->revision, .owner = hit(model, point_x, point_y)};
        if (contact->owner.action == DJLINK_UI_RATE) contact->rate_tap = previous.rate_tap;
        if (contact->owner.action == DJLINK_UI_JOG_BEGIN || contact->owner.action == DJLINK_UI_CUE ||
            contact->owner.action == DJLINK_UI_PAD || contact->owner.action == DJLINK_UI_PAD_EDIT) {
            contact->emitted = true;
            *event = contact->owner;
            return true;
        }
    }
    int delta_x = (int)point_x - (int)contact->start_x;
    if (contact->owner.action == DJLINK_UI_SEEK_PREVIEW) {
        unsigned width = djlink_ui_wave_width(model);
        unsigned x = point_x < 24 ? 0 : point_x - 24;
        if (x >= width) x = width - 1;
        *event = (djlink_ui_event_t){DJLINK_UI_SEEK_PREVIEW, (int)(x * 10000 / (width - 1))};
        return true;
    }
    int delta_y = (int)point_y - (int)contact->start_y;
    if (magnitude(delta_x) > 8 || magnitude(delta_y) > 8) contact->moved = true;
    if (contact->owner.action == DJLINK_UI_RATE) {
        unsigned clamped_y = point_y < 166 ? 166 : point_y > 418 ? 418 : point_y;
        unsigned rate = 1160 - (clamped_y - 166) * 320 / 252;
        if (contact->emitted && contact->last_rate == rate) return false;
        contact->last_rate = rate;
        *event = (djlink_ui_event_t){DJLINK_UI_RATE, (int)rate};
        contact->emitted = true;
        return true;
    }
    if (contact->owner.action == DJLINK_UI_CATEGORY && !contact->emitted && magnitude(delta_x) >= 24 &&
        magnitude(delta_x) * 2 >= magnitude(delta_y) * 3) {
        int category = (int)model->category + (delta_x < 0 ? 1 : -1);
        if (category < 0) category = 0;
        if (category > 2) category = 2;
        *event = (djlink_ui_event_t){DJLINK_UI_CATEGORY, category};
        contact->emitted = true;
        return true;
    }
    if (model->screen == DJLINK_UI_BROWSER && model->category == DJLINK_UI_SETTINGS && model->settings_page == 1 &&
        contact->start_y >= 184 && contact->start_y < 408 &&
        (contact->owner.action == DJLINK_UI_SETTINGS_SCROLL || (magnitude(delta_y) >= 12 && magnitude(delta_y) >= magnitude(delta_x)))) {
        int pixels = (int)contact->last_y - (int)point_y;
        contact->last_y = point_y; contact->moved = true;
        contact->owner.action = DJLINK_UI_SETTINGS_SCROLL;
        if (pixels) { *event = (djlink_ui_event_t){DJLINK_UI_SETTINGS_SCROLL, pixels}; return true; }
    }
    if (contact->owner.action == DJLINK_UI_SELECT &&
        (contact->emitted || (magnitude(delta_y) >= 12 && magnitude(delta_y) >= magnitude(delta_x)))) {
        int rows = ((int)contact->start_y - (int)point_y) / 70;
        int previous_rows = ((int)contact->start_y - (int)contact->last_y) / 70;
        if (rows != previous_rows) {
            contact->last_y = point_y;
            contact->emitted = true;
            *event = (djlink_ui_event_t){DJLINK_UI_SCROLL, rows - previous_rows};
            return true;
        }
    }
    return false;
}

bool djlink_ui_input_current(const djlink_ui_model_t *model, uint32_t epoch, const djlink_ui_input_t *input)
{
    return model && input && input->generation == model->generation && input->revision == model->revision && input->epoch == epoch;
}

bool djlink_ui_request_equal(djlink_ui_load_t first, djlink_ui_load_t second)
{
    return first.id == second.id && first.generation == second.generation && first.track == second.track &&
        first.operation == second.operation && first.argument == second.argument && first.position == second.position &&
        first.quantize_divisor == second.quantize_divisor && first.touch_ms == second.touch_ms;
}

djlink_ui_work_t djlink_ui_jog_release_work(djlink_ui_jog_owner_t *owner, uint32_t wanted,
    uint32_t updated_ms, uint32_t now_ms, bool scratching, bool busy)
{
    if (!owner || !scratching || busy) return DJLINK_UI_WORK_NONE;
    bool stale = (uint32_t)(now_ms - updated_ms) > 80;
    if (owner->contact && wanted == owner->contact && !stale) return DJLINK_UI_WORK_NONE;
    if (owner->retry_pending && (int32_t)(now_ms - owner->retry_ms) < 0) return DJLINK_UI_WORK_NONE;
    owner->retry_ms = now_ms + 500;
    owner->retry_pending = true;
    return DJLINK_UI_WORK_JOG_END;
}
