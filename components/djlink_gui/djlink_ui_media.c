#include "djlink_ui_media.h"

int djlink_media_enter(djlink_media_session_t *session, djlink_media_step_fn step, void *context)
{
    if (!session || !step || session->phase != DJLINK_MEDIA_LOCAL) return -1;
    session->phase = DJLINK_MEDIA_STOPPING;
    int error = step(context, DJLINK_MEDIA_STOP_AUDIO);
    if (error) return error;
    session->phase = DJLINK_MEDIA_USB;
    return step(context, DJLINK_MEDIA_OPEN_USB);
}

int djlink_media_leave(djlink_media_session_t *session, djlink_media_step_fn step, void *context, bool *local_ready)
{
    if (!local_ready) return -1;
    *local_ready = false;
    if (!session || !step || session->phase < DJLINK_MEDIA_STOPPING || session->phase > DJLINK_MEDIA_LOAD) return -1;
    int error;
    if (session->phase == DJLINK_MEDIA_STOPPING) {
        error = step(context, DJLINK_MEDIA_STOP_AUDIO);
        if (error) return error;
        session->phase = DJLINK_MEDIA_USB;
    }
    if (session->phase == DJLINK_MEDIA_USB) {
        error = step(context, DJLINK_MEDIA_CLOSE_USB);
        if (error) return error;
        session->phase = DJLINK_MEDIA_RELOAD;
    }
    if (session->phase == DJLINK_MEDIA_RELOAD) {
        error = step(context, DJLINK_MEDIA_RELOAD_CATALOG);
        if (error) return error;
        session->phase = DJLINK_MEDIA_LOAD;
    }
    error = step(context, DJLINK_MEDIA_LOAD_FIRST);
    if(error) return error;
    session->phase = DJLINK_MEDIA_LOCAL;
    *local_ready = true;
    return error;
}
