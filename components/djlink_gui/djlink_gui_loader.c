#include "djlink_gui_loader.h"
#include "djlink_gui.h"
#include "djlink_settings.h"
#include "djlink_ui_media.h"

#include "djlink_audio_output.h"
#ifdef ESP_PLATFORM
#include "djlink_load_diag.h"
#include "djlink_gui_operation.h"
#include "djlink_audio_operation.h"
#else
#define djlink_load_diag_begin(...) ((void)0)
#define djlink_load_diag_end(...) ((void)0)
#endif
#include "djlink_storage_probe.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

struct djlink_gui_loader {
    djlink_ui_jobs_t jobs;
    atomic_bool stopping;
    atomic_uint cue_contact;
    atomic_uint sync_note;
    TaskHandle_t task;
    SemaphoreHandle_t stopped;
    djlink_media_session_t media;
};

static esp_err_t prepare_library(void)
{
    esp_err_t error=djlink_audio_output_release_storage();
    if(error!=ESP_OK) return error;
    error=djlink_storage_library_prepare();
    if(error!=ESP_OK || djlink_storage_library_cancelled()) return error==ESP_OK?ESP_ERR_INVALID_STATE:error;
    const char *path=djlink_storage_first_mp3_path();
    if(!path) return ESP_OK;
    error=djlink_audio_output_select_mp3(path);
    if(error==ESP_OK && djlink_settings_get().backend==1) error=djlink_audio_output_set_backend(1);
    return error;
}

static int media_step(void *context, djlink_media_step_t step)
{
    (void)context;
    switch (step) {
    case DJLINK_MEDIA_STOP_AUDIO: return djlink_audio_output_release_storage();
    case DJLINK_MEDIA_OPEN_USB: return djlink_storage_msc_run();
    case DJLINK_MEDIA_CLOSE_USB: return djlink_storage_msc_finish();
    case DJLINK_MEDIA_RELOAD_CATALOG: return djlink_storage_reload_catalog();
    case DJLINK_MEDIA_LOAD_FIRST: {
        return prepare_library();
    }
    }
    return ESP_ERR_INVALID_ARG;
}

static void loader_task(void *argument)
{
    djlink_gui_loader_t *loader = argument;
#ifdef ESP_PLATFORM
    static uint32_t operation_parent,scratch_parent;
#endif
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (atomic_load_explicit(&loader->stopping, memory_order_acquire)) break;
#ifdef ESP_PLATFORM
        uint32_t note=atomic_exchange_explicit(&loader->sync_note,0,memory_order_acquire);
        if(note && operation_parent<UINT32_MAX-1) {
            uint32_t parent=++operation_parent;
            djlink_audio_output_operation_intent(parent,note);
            if(djlink_audio_output_operation((djlink_operation_command_t){parent,DJLINK_OP_SYNC,DJLINK_OP_BEGIN}))
                (void)djlink_audio_output_operation((djlink_operation_command_t){parent,DJLINK_OP_SYNC,DJLINK_OP_COMPLETE});
        }
#endif
        djlink_ui_load_t request;
        if (!djlink_ui_jobs_begin(&loader->jobs, &request)) continue;
        int64_t began = esp_timer_get_time();
        if(request.operation==DJLINK_UI_WORK_LOAD)
            djlink_load_diag_begin(request.id,request.generation,request.track,request.touch_ms);
        esp_err_t error = ESP_ERR_INVALID_ARG;
        bool media_ready = false;
#ifdef ESP_PLATFORM
        unsigned reason=djlink_gui_operation_reason(request);
        uint32_t parent=0;
        bool operation_ok=true;
        if(reason) {
            if(request.operation==DJLINK_UI_WORK_JOG_END) {
                parent=scratch_parent;
                if(!parent) reason=DJLINK_OP_NONE; /* Cleanup an untracked/late start without inventing capture authority. */
            }
            else if(operation_parent<UINT32_MAX-1) parent=++operation_parent;
            if(!parent && reason) operation_ok=false;
            else if(request.operation!=DJLINK_UI_WORK_JOG_END)
                operation_ok=djlink_audio_output_operation((djlink_operation_command_t){parent,(uint16_t)reason,DJLINK_OP_BEGIN});
            if(request.operation==DJLINK_UI_WORK_JOG_BEGIN && operation_ok) scratch_parent=parent;
        }
        if(!operation_ok) error=ESP_ERR_INVALID_STATE;
        else
#endif
        switch (request.operation) {
        case DJLINK_UI_WORK_PREPARE: error=prepare_library();break;
        case DJLINK_UI_WORK_LOAD: {
            if(!djlink_storage_library_ready()) {error=ESP_ERR_INVALID_STATE;break;}
            const char *path = djlink_storage_mp3_path(request.track);
            error = path ? djlink_audio_output_select_mp3(path) : ESP_ERR_NOT_FOUND;
            break;
        }
        case DJLINK_UI_WORK_PAUSE:
            if (request.argument <= 1) error = djlink_audio_output_pause_stream(request.argument != 0);
            break;
        case DJLINK_UI_WORK_CUE_GO:
            if (request.argument < 8) error = djlink_audio_output_hotcue_go_at(request.argument, request.position, request.quantize_divisor, request.touch_ms);
            break;
        case DJLINK_UI_WORK_CUE_SET:
            if (request.argument < 8) error = djlink_audio_output_hotcue_set_at(request.argument, request.position, request.quantize_divisor);
            break;
        case DJLINK_UI_WORK_CUE_CLEAR:
            if (request.argument < 8) error = djlink_audio_output_hotcue_clear(request.argument);
            break;
        case DJLINK_UI_WORK_JOG_BEGIN: error = djlink_audio_output_scratch_begin(); break;
        case DJLINK_UI_WORK_JOG_END: error = djlink_audio_output_scratch_end(); break;
        case DJLINK_UI_WORK_OUTPUT: error = djlink_audio_output_set_backend(request.argument); break;
        case DJLINK_UI_WORK_VOLUME: error = djlink_audio_output_set_volume(request.argument); break;
        case DJLINK_UI_WORK_BRIGHTNESS: error = djlink_gui_set_brightness(request.argument); break;
        case DJLINK_UI_WORK_SAVE_SETTINGS: error = djlink_settings_save(); break;
        case DJLINK_UI_WORK_QUANTIZE:
            error = request.argument <= 255 && djlink_settings_set_quantize((request.argument & 128) != 0, request.argument & 127) ?
                ESP_OK : ESP_ERR_INVALID_ARG;
            break;
        case DJLINK_UI_WORK_SNAP:
            error = request.argument <= 255 && djlink_settings_set_snap((request.argument & 128) != 0, request.argument & 127) ?
                ESP_OK : ESP_ERR_INVALID_ARG;
            break;
        case DJLINK_UI_WORK_MSC:
            if(loader->media.phase==DJLINK_MEDIA_LOAD || loader->media.phase==DJLINK_MEDIA_RELOAD) loader->media.phase=DJLINK_MEDIA_LOCAL;
            if(loader->media.phase==DJLINK_MEDIA_USB || loader->media.phase==DJLINK_MEDIA_STOPPING) {error=ESP_OK;break;}
            error = djlink_media_enter(&loader->media, media_step, NULL);
            break;
        case DJLINK_UI_WORK_USB_EXIT:
            if (loader->media.phase == DJLINK_MEDIA_LOCAL) loader->media.phase = DJLINK_MEDIA_USB; // UART m boot
            error = djlink_media_leave(&loader->media, media_step, NULL, &media_ready);
            break;
        case DJLINK_UI_WORK_SEEK: error = djlink_audio_output_seek_mp3(request.argument); break;
        case DJLINK_UI_WORK_BEAT_JUMP:
            error=request.argument<=1?djlink_audio_output_beat_jump(request.argument?1:-1):ESP_ERR_INVALID_ARG;break;
        case DJLINK_UI_WORK_NORMAL_RETURN: error = djlink_audio_output_cue_return(request.argument); break;
        case DJLINK_UI_WORK_NORMAL_PREVIEW:
            error = request.argument && atomic_load_explicit(&loader->cue_contact, memory_order_acquire) == request.argument
                ? djlink_audio_output_pause_stream(false) : ESP_ERR_INVALID_STATE;
            break;
        case DJLINK_UI_WORK_NONE: break;
        }
#ifdef ESP_PLATFORM
        if(reason && parent && operation_ok) {
            if(request.operation==DJLINK_UI_WORK_JOG_BEGIN && error==ESP_OK) scratch_parent=parent;
            else if(request.operation==DJLINK_UI_WORK_JOG_END && error!=ESP_OK) {
                /* GUI retries END after timeout. Preserve its parent and keep
                 * the operation active until Audio confirms completion. */
            }
            else {
                (void)djlink_audio_output_operation((djlink_operation_command_t){parent,(uint16_t)reason,
                    error==ESP_OK?DJLINK_OP_COMPLETE:DJLINK_OP_ABORT});
                if(request.operation==DJLINK_UI_WORK_JOG_END && error==ESP_OK) scratch_parent=0;
            }
        }
#endif
        if (error == ESP_OK) {
            djlink_settings_t settings = djlink_settings_get();
            if (request.operation == DJLINK_UI_WORK_OUTPUT) settings.backend = request.argument;
            if (request.operation == DJLINK_UI_WORK_VOLUME) settings.volume = request.argument;
            if (request.operation == DJLINK_UI_WORK_BRIGHTNESS) settings.brightness = request.argument;
            djlink_settings_set(settings.backend, settings.volume, settings.brightness);
        }
        int64_t elapsed = esp_timer_get_time() - began;
        djlink_ui_result_t result = {.request = request, .error = error,
            .media_ready = media_ready,
            .elapsed_us = elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed};
        if(request.operation==DJLINK_UI_WORK_LOAD || request.operation==DJLINK_UI_WORK_PREPARE || request.operation==DJLINK_UI_WORK_USB_EXIT)
            (void)djlink_audio_output_sync_source(&result.sync_source_epoch,&result.sync_request_id);
        djlink_ui_jobs_finish(&loader->jobs, result);
        if(request.operation==DJLINK_UI_WORK_LOAD) djlink_load_diag_end(error);
        ESP_LOGI("djlink_gui", "loader_done,v2,id=%lu,generation=%lu,track=%lu,operation=%u,elapsed_us=%lu,result=%s,stack_free=%u",
            (unsigned long)request.id, (unsigned long)request.generation, (unsigned long)request.track,
            (unsigned)request.operation, (unsigned long)result.elapsed_us, esp_err_to_name(error), (unsigned)uxTaskGetStackHighWaterMark(NULL));
    }
    xSemaphoreGive(loader->stopped);
    vTaskSuspend(NULL);
}

esp_err_t djlink_gui_loader_create(djlink_gui_loader_t **result)
{
    if (!result) return ESP_ERR_INVALID_ARG;
    *result = NULL;
    djlink_gui_loader_t *loader = heap_caps_calloc(1, sizeof(*loader), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!loader) return ESP_ERR_NO_MEM;
    djlink_ui_jobs_init(&loader->jobs);
    atomic_init(&loader->stopping, false);
    atomic_init(&loader->cue_contact, 0);
    atomic_init(&loader->sync_note,0);
    loader->stopped = xSemaphoreCreateBinary();
    if (!loader->stopped) {
        heap_caps_free(loader);
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(loader_task, "gui_loader", 6144, loader, 3, &loader->task, 0) != pdPASS) {
        vSemaphoreDelete(loader->stopped);
        heap_caps_free(loader);
        return ESP_ERR_NO_MEM;
    }
    *result = loader;
    return ESP_OK;
}

void djlink_gui_loader_destroy(djlink_gui_loader_t *loader)
{
    if (!loader) return;
    djlink_storage_library_cancel();
    atomic_store_explicit(&loader->stopping, true, memory_order_release);
    xTaskNotifyGive(loader->task);
    xSemaphoreTake(loader->stopped, portMAX_DELAY);
    vTaskDelete(loader->task);
    vSemaphoreDelete(loader->stopped);
    heap_caps_free(loader);
}

bool djlink_gui_loader_submit(djlink_gui_loader_t *loader, djlink_ui_load_t request)
{
    if (!loader || atomic_load_explicit(&loader->stopping, memory_order_acquire)) return false;
    if(djlink_ui_jobs_busy(&loader->jobs)) return false;
    if(request.operation==DJLINK_UI_WORK_PREPARE || request.operation==DJLINK_UI_WORK_USB_EXIT) djlink_storage_library_begin();
    if(!djlink_ui_jobs_submit(&loader->jobs, request)) return false;
    xTaskNotifyGive(loader->task);
    return true;
}

bool djlink_gui_loader_poll(djlink_gui_loader_t *loader, djlink_ui_result_t *result)
{
    return loader && djlink_ui_jobs_poll(&loader->jobs, result);
}

void djlink_gui_loader_sync_intent(djlink_gui_loader_t *loader,uint32_t token)
{
    if(!loader || !token) return;
    atomic_store_explicit(&loader->sync_note,token,memory_order_release);
    xTaskNotifyGive(loader->task);
}
void djlink_gui_loader_cue_contact(djlink_gui_loader_t *loader, uint32_t contact)
{
    if (loader) atomic_store_explicit(&loader->cue_contact, contact, memory_order_release);
}

unsigned djlink_gui_loader_stack_free(djlink_gui_loader_t *loader)
{
    return loader ? (unsigned)uxTaskGetStackHighWaterMark(loader->task) : 0;
}
