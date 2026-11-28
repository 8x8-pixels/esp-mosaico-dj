#pragma once

#include "esp_err.h"
#include "djlink_ui_jobs.h"

typedef struct djlink_gui_loader djlink_gui_loader_t;

esp_err_t djlink_gui_loader_create(djlink_gui_loader_t **loader);
void djlink_gui_loader_sync_intent(djlink_gui_loader_t *,uint32_t token);
void djlink_gui_loader_destroy(djlink_gui_loader_t *loader);
bool djlink_gui_loader_submit(djlink_gui_loader_t *loader, djlink_ui_load_t request);
bool djlink_gui_loader_poll(djlink_gui_loader_t *loader, djlink_ui_result_t *result);
// Touch publishes only a contact ID; no source/model pointer is shared.
void djlink_gui_loader_cue_contact(djlink_gui_loader_t *loader, uint32_t contact);
unsigned djlink_gui_loader_stack_free(djlink_gui_loader_t *loader);
