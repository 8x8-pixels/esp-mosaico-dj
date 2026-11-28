#pragma once
#include <stdbool.h>

typedef enum { DJLINK_MEDIA_LOCAL, DJLINK_MEDIA_STOPPING, DJLINK_MEDIA_USB,
    DJLINK_MEDIA_RELOAD, DJLINK_MEDIA_LOAD } djlink_media_phase_t;
typedef enum { DJLINK_MEDIA_STOP_AUDIO, DJLINK_MEDIA_OPEN_USB, DJLINK_MEDIA_CLOSE_USB,
    DJLINK_MEDIA_RELOAD_CATALOG, DJLINK_MEDIA_LOAD_FIRST } djlink_media_step_t;
typedef int (*djlink_media_step_fn)(void *context, djlink_media_step_t step);
typedef struct { djlink_media_phase_t phase; } djlink_media_session_t;
int djlink_media_enter(djlink_media_session_t *session, djlink_media_step_fn step, void *context);
int djlink_media_leave(djlink_media_session_t *session, djlink_media_step_fn step, void *context, bool *local_ready);
