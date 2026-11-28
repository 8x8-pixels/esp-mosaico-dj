#pragma once

#include <stdatomic.h>
#include "djlink_ui_model.h"

typedef struct {
    djlink_ui_load_t request;
    int error;
    uint32_t elapsed_us;
    uint32_t sync_source_epoch,sync_request_id;
    bool media_ready; // USB exit restored local mount/catalog, even if loading audio failed
} djlink_ui_result_t;

typedef enum {
    DJLINK_UI_JOB_IDLE, DJLINK_UI_JOB_REQUEST, DJLINK_UI_JOB_RUNNING, DJLINK_UI_JOB_COMPLETE,
} djlink_ui_job_state_t;

typedef struct {
    atomic_uint state;
    djlink_ui_load_t request;
    djlink_ui_result_t result;
} djlink_ui_jobs_t;

void djlink_ui_jobs_init(djlink_ui_jobs_t *jobs);
bool djlink_ui_jobs_submit(djlink_ui_jobs_t *jobs, djlink_ui_load_t request);
bool djlink_ui_jobs_begin(djlink_ui_jobs_t *jobs, djlink_ui_load_t *request);
bool djlink_ui_jobs_finish(djlink_ui_jobs_t *jobs, djlink_ui_result_t result);
bool djlink_ui_jobs_poll(djlink_ui_jobs_t *jobs, djlink_ui_result_t *result);
bool djlink_ui_jobs_busy(const djlink_ui_jobs_t *jobs);
