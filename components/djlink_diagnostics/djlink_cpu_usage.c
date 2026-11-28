#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "sdkconfig.h"
#include "djlink_gui.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
static atomic_bool sampling;

#define TASK_CAPACITY 64
static TaskStatus_t task_before[TASK_CAPACITY], task_after[TASK_CAPACITY];
static char task_names[TASK_CAPACITY][configMAX_TASK_NAME_LEN];

static UBaseType_t task_snapshot(TaskStatus_t *tasks, uint64_t *clock, uint64_t *cost)
{
    int64_t began = esp_timer_get_time();
    configRUN_TIME_COUNTER_TYPE total = 0;
    UBaseType_t count = uxTaskGetSystemState(tasks, TASK_CAPACITY, &total);
    *clock = total;
    *cost = (uint64_t)(esp_timer_get_time() - began);
    return count;
}

static void report_tasks(UBaseType_t before_count, UBaseType_t after_count, uint64_t elapsed)
{
    unsigned matched = 0, created = 0;
    for (unsigned i = 0; i < before_count; ++i) {
        TaskStatus_t *a = &task_before[i];
        TaskStatus_t *b = NULL;
        for (unsigned j = 0; j < after_count; ++j)
            if (task_after[j].xTaskNumber == a->xTaskNumber && task_after[j].xHandle == a->xHandle) {
                b = &task_after[j]; break;
            }
        if (!b) continue;
        ++matched;
        if (b->ulRunTimeCounter < a->ulRunTimeCounter) {
            ESP_LOGW("djlink_cpu", "cpu task counter invalid id=%u", (unsigned)a->xTaskNumber);
            continue;
        }
        uint64_t runtime = b->ulRunTimeCounter - a->ulRunTimeCounter;
        int core = a->xCoreID == tskNO_AFFINITY ? -1 : (int)a->xCoreID;
        ESP_LOGI("djlink_cpu", "cpu_task,v1,id=%u,name=%s,affinity=%d,priority=%u,runtime_us=%" PRIu64 ",usage_x100=%" PRIu64,
            (unsigned)a->xTaskNumber, task_names[i], core, (unsigned)b->uxCurrentPriority,
            runtime, runtime * 10000 / elapsed);
    }
    created = after_count - matched;
    ESP_LOGI("djlink_cpu", "cpu_tasks,v1,matched=%u,created=%u,removed=%u",
        matched, created, (unsigned)before_count - matched);
}

static bool snapshot(uint64_t *clock, uint64_t idle[portNUM_PROCESSORS])
{
    for (unsigned core = 0; core < portNUM_PROCESSORS; ++core) {
        TaskHandle_t handle = xTaskGetIdleTaskHandleForCore(core);
        if (!handle) return false;
        TaskStatus_t status;
        // SDK takes its kernel lock; skip stack scan and state lookup (state is unused).
        vTaskGetInfo(handle, &status, pdFALSE, eRunning);
        idle[core] = status.ulRunTimeCounter;
    }
    *clock = (uint64_t)esp_timer_get_time();
    return true;
}

static void report_gui(const djlink_gui_counters_t *before, const djlink_gui_counters_t *after,
                       uint64_t elapsed)
{
    uint32_t frames = after->frames - before->frames;
    ESP_LOGI("djlink_cpu", "cpu_gui,v1,elapsed_us=%" PRIu64 ",frames=%" PRIu32 ",fps_x100=%" PRIu64
        ",published=%" PRIu32 ",received=%" PRIu32 ",receive_timeouts=%" PRIu32 ",receive_us=%" PRIu32
        ",updates=%" PRIu32 ",pixels=%" PRIu32 ",bands=%" PRIu32 ",transfer_wait_us=%" PRIu32,
        elapsed, frames, (uint64_t)frames * 100000000 / elapsed,
        after->published - before->published, after->received - before->received,
        after->receive_timeouts - before->receive_timeouts, after->receive_us - before->receive_us,
        after->updates - before->updates, after->pixels - before->pixels,
        after->bands - before->bands, after->transfer_wait_us - before->transfer_wait_us);
    ESP_LOGI("djlink_cpu", "cpu_gui_stages,v1,updates=%" PRIu32 ",scene_us=%" PRIu32
        ",refresh_us=%" PRIu32 ",timer_calls=%" PRIu32 ",timer_us=%" PRIu32,
        after->updates - before->updates, after->scene_us - before->scene_us,
        after->refresh_us - before->refresh_us, after->timer_calls - before->timer_calls,
        after->timer_us - before->timer_us);
    ESP_LOGI("djlink_cpu", "cpu_gui_draw,v1,build_us=%" PRIu32 ",raster_us=%" PRIu32
        ",build_calls=%" PRIu32 ",raster_calls=%" PRIu32 ",errors=%" PRIu32,
        after->build_us - before->build_us, after->raster_us - before->raster_us,
        after->build_calls - before->build_calls, after->raster_calls - before->raster_calls,
        after->draw_errors - before->draw_errors);
    uint32_t samples = after->cost.samples - before->cost.samples;
    if (samples) {
        ESP_LOGI("djlink_cpu", "cpu_gui_cost,v1,samples=%" PRIu32 ",wave_build_us=%" PRIu32
            ",image_us=%" PRIu32 ",submit_us=%" PRIu32 ",errors=%" PRIu32,
            samples, after->cost.wave_build_us - before->cost.wave_build_us, after->cost.image_us - before->cost.image_us,
            after->cost.submit_us - before->cost.submit_us, after->cost.errors - before->cost.errors);
    }
}

static void sample_task(void *argument)
{
    (void)argument;
    uint64_t start, finish, before[portNUM_PROCESSORS], after[portNUM_PROCESSORS];
    uint64_t task_start, task_finish, cost_before, cost_after;
    UBaseType_t count_before = task_snapshot(task_before, &task_start, &cost_before);
    // Capture names only at start; later task matching never dereferences old TCBs.
    for (unsigned i = 0; i < count_before; ++i) {
        strncpy(task_names[i], task_before[i].pcTaskName, configMAX_TASK_NAME_LEN - 1);
        task_names[i][configMAX_TASK_NAME_LEN - 1] = 0;
    }
    bool valid = snapshot(&start, before);
    if (valid) {
        djlink_gui_counters_t gui_before, gui_after;
        bool gui_valid = djlink_gui_read_counters(&gui_before);
        vTaskDelay(pdMS_TO_TICKS(10000));
        gui_valid = gui_valid && djlink_gui_read_counters(&gui_after);
        valid = snapshot(&finish, after) && finish > start;
        UBaseType_t count_after = task_snapshot(task_after, &task_finish, &cost_after);
        ESP_LOGI("djlink_cpu", "cpu_capture,v1,before_us=%" PRIu64 ",after_us=%" PRIu64 ",elapsed_us=%" PRIu64,
            cost_before, cost_after, task_finish > task_start ? task_finish - task_start : 0);
        if (gui_valid && valid) report_gui(&gui_before, &gui_after, finish - start);
        if (count_before && count_after && task_finish > task_start) {
            report_tasks(count_before, count_after, task_finish - task_start);
        } else ESP_LOGE("djlink_cpu", "task sample invalid or exceeds capacity=%u", TASK_CAPACITY);
    }
    if (valid) {
        uint64_t elapsed = finish - start;
        for (unsigned core = 0; core < portNUM_PROCESSORS; ++core)
            if (after[core] < before[core] || after[core] - before[core] > elapsed) valid = false;
        if (valid) {
            for (unsigned core = 0; core < portNUM_PROCESSORS; ++core) {
                uint64_t idle = after[core] - before[core];
                uint64_t idle_x100 = idle * 10000 / elapsed;
                ESP_LOGI("djlink_cpu", "cpu_usage,v1,core=HP%u,elapsed_us=%" PRIu64 ",idle_us=%" PRIu64 ",usage_x100=%" PRIu64,
                    core, elapsed, idle, 10000 - idle_x100);
            }
        }
    }
    if (!valid) ESP_LOGE("djlink_cpu", "cpu sample failed: missing idle or invalid runtime counters");
    atomic_store(&sampling, false);
    vTaskDelete(NULL);
}
#endif

void djlink_diagnostics_cpu_start(void)
{
    // Boot lowers all tags to WARN; an explicit diagnostic must show its result.
    esp_log_level_set("djlink_cpu", ESP_LOG_INFO);
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    if (atomic_exchange(&sampling, true)) {
        ESP_LOGW("djlink_cpu", "cpu sample already running");
        return;
    }
    if (xTaskCreate(sample_task, "cpu_sample", 4096, NULL, 1, NULL) != pdPASS) {
        atomic_store(&sampling, false);
        ESP_LOGE("djlink_cpu", "cpu sample task allocation failed");
        return;
    }
    ESP_LOGI("djlink_cpu", "sampling HP usage for 10 seconds");
#else
    ESP_LOGW("djlink_cpu", "cpu sampling unavailable: runtime statistics disabled");
#endif
}
