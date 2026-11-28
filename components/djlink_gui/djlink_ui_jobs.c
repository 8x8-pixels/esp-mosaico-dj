#include "djlink_ui_jobs.h"

void djlink_ui_jobs_init(djlink_ui_jobs_t *jobs)
{
    if (!jobs) return;
    jobs->request = (djlink_ui_load_t){0};
    jobs->result = (djlink_ui_result_t){0};
    atomic_init(&jobs->state, DJLINK_UI_JOB_IDLE);
}

bool djlink_ui_jobs_submit(djlink_ui_jobs_t *jobs, djlink_ui_load_t request)
{
    if (!jobs || !request.id || !request.generation || request.track == DJLINK_UI_NO_TRACK ||
        request.operation >= DJLINK_UI_WORK_NONE || request.operation < DJLINK_UI_WORK_LOAD ||
        atomic_load_explicit(&jobs->state, memory_order_acquire) != DJLINK_UI_JOB_IDLE) return false;
    jobs->request = request;
    atomic_store_explicit(&jobs->state, DJLINK_UI_JOB_REQUEST, memory_order_release);
    return true;
}

bool djlink_ui_jobs_begin(djlink_ui_jobs_t *jobs, djlink_ui_load_t *request)
{
    if (!jobs || !request || atomic_load_explicit(&jobs->state, memory_order_acquire) != DJLINK_UI_JOB_REQUEST) return false;
    *request = jobs->request;
    atomic_store_explicit(&jobs->state, DJLINK_UI_JOB_RUNNING, memory_order_release);
    return true;
}

bool djlink_ui_jobs_finish(djlink_ui_jobs_t *jobs, djlink_ui_result_t result)
{
    if (!jobs || atomic_load_explicit(&jobs->state, memory_order_acquire) != DJLINK_UI_JOB_RUNNING ||
        !djlink_ui_request_equal(result.request, jobs->request)) return false;
    jobs->result = result;
    atomic_store_explicit(&jobs->state, DJLINK_UI_JOB_COMPLETE, memory_order_release);
    return true;
}

bool djlink_ui_jobs_poll(djlink_ui_jobs_t *jobs, djlink_ui_result_t *result)
{
    if (!jobs || !result || atomic_load_explicit(&jobs->state, memory_order_acquire) != DJLINK_UI_JOB_COMPLETE) return false;
    *result = jobs->result;
    atomic_store_explicit(&jobs->state, DJLINK_UI_JOB_IDLE, memory_order_release);
    return true;
}

bool djlink_ui_jobs_busy(const djlink_ui_jobs_t *jobs)
{
    return jobs && atomic_load_explicit(&jobs->state, memory_order_acquire) != DJLINK_UI_JOB_IDLE;
}
