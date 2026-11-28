#include <inttypes.h>
#include <stdatomic.h>
#include "djlink_cache_stats.h"
#include "esp_cache_cnt.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define CACHE_UNITS 8u
static atomic_bool sampling;

static void sample_task(void *argument)
{
    (void)argument;
    djlink_cache_stats_t stats[CACHE_UNITS]={0};
    size_t count=esp_cache_cnt_num_units();
    esp_err_t result=esp_cache_cnt_start();
    bool started=result==ESP_OK;
    int64_t began=esp_timer_get_time(), last=began, ended=began;
    TickType_t wake=xTaskGetTickCount();
    for (unsigned poll=0; started && result==ESP_OK && poll<10; ++poll) {
        xTaskDelayUntil(&wake, pdMS_TO_TICKS(1000));
        ended=esp_timer_get_time();
        if (ended-last>2000000) { result=ESP_ERR_TIMEOUT; break; }
        last=ended;
        if (poll==9) { result=esp_cache_cnt_stop(); started=false; }
        for (size_t unit=0; result==ESP_OK && unit<count; ++unit) {
            esp_cache_cnt_data_t data;
            result=esp_cache_cnt_get(unit,&data);
            if (result!=ESP_OK) break;
            uint32_t values[DJLINK_CACHE_FIELDS]={data.accesses,data.stall_events,data.conflicts,data.line_fills,data.writebacks};
            djlink_cache_stats_add(&stats[unit],values,data.valid_mask);
        }
    }
    if (started) {
        esp_err_t stopped=esp_cache_cnt_stop();
        if (result==ESP_OK) result=stopped;
    }
    if (result==ESP_OK && ended>began) {
        for (size_t unit=0; unit<count; ++unit) {
            esp_cache_cnt_unit_info_t info;
            if (esp_cache_cnt_get_unit_info(unit,&info)!=ESP_OK) continue;
            uint64_t ppm=0;
            bool valid=djlink_cache_stats_miss_ppm(&stats[unit],&ppm);
            const char *traffic=info.traffic_type==CACHE_PROFILE_TRAFFIC_INST ? "inst" :
                info.traffic_type==CACHE_PROFILE_TRAFFIC_DATA ? "data" : "unified";
            ESP_LOGI("djlink_cache", "cache_stats,v1,unit=%s,core=%d,traffic=%s,level=%u,elapsed_us=%" PRId64 ",accesses=%" PRIu64 ",line_fills=%" PRIu64 ",stall_events=%" PRIu64 ",conflicts=%" PRIu64 ",writebacks=%" PRIu64 ",valid_mask=%lu,miss_ppm_valid=%u,miss_ppm=%" PRIu64,
                info.name, info.core_id, traffic, info.cache_level, ended-began,
                stats[unit].total[0],stats[unit].total[3],stats[unit].total[1],stats[unit].total[2],stats[unit].total[4],
                (unsigned long)stats[unit].valid_mask,valid,ppm);
        }
    } else ESP_LOGE("djlink_cache", "cache sampling failed: %s", esp_err_to_name(result));
    atomic_store(&sampling,false);
    vTaskDelete(NULL);
}
void djlink_diagnostics_cache_start(void)
{
    esp_log_level_set("djlink_cache", ESP_LOG_INFO);
    size_t count=esp_cache_cnt_num_units();
    if (!count || count>CACHE_UNITS) {
        ESP_LOGW("djlink_cache", "cache sampling unavailable units=%u",(unsigned)count);
        return;
    }
    if (atomic_exchange(&sampling,true)) {
        ESP_LOGW("djlink_cache", "cache sample already running"); return;
    }
    ESP_LOGI("djlink_cache", "sampling cache counters for 10 seconds");
    if (xTaskCreate(sample_task,"cache_sample",4096,NULL,1,NULL)!=pdPASS) {
        atomic_store(&sampling,false);
        ESP_LOGE("djlink_cache", "cache sample task allocation failed");
    }
}
