#pragma once
#include "djlink_ui_model.h"
#include "djlink_recapture.h"
static inline unsigned djlink_gui_operation_reason(djlink_ui_load_t r)
{
    switch(r.operation) {
    case DJLINK_UI_WORK_LOAD:case DJLINK_UI_WORK_PREPARE:case DJLINK_UI_WORK_USB_EXIT:return DJLINK_OP_LOAD;
    case DJLINK_UI_WORK_PAUSE:return r.argument?DJLINK_OP_PAUSE:DJLINK_OP_PLAY;
    case DJLINK_UI_WORK_CUE_GO:return DJLINK_OP_HOTCUE;
    case DJLINK_UI_WORK_JOG_BEGIN:case DJLINK_UI_WORK_JOG_END:return DJLINK_OP_SCRATCH;
    case DJLINK_UI_WORK_SEEK:return DJLINK_OP_SEEK;
    case DJLINK_UI_WORK_BEAT_JUMP:return DJLINK_OP_BEAT_JUMP;
    case DJLINK_UI_WORK_NORMAL_RETURN:case DJLINK_UI_WORK_NORMAL_PREVIEW:
    case DJLINK_UI_WORK_MSC:return DJLINK_OP_OTHER;
    default:return DJLINK_OP_NONE;
    }
}
