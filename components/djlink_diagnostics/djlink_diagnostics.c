#include "djlink_diagnostics.h"

#include <inttypes.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

void djlink_diagnostics_memory(const char *phase)
{
    static const struct {
        const char *name;
        uint32_t caps;
    } regions[] = {
        {"internal_8bit", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT},
        {"internal_dma", MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA},
        {"psram_8bit", MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT},
        {"default_8bit", MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT},
    };
    multi_heap_info_t info[4] = {0};
    size_t totals[4];
    int64_t sampled_us = esp_timer_get_time();
    for (unsigned region = 0; region < 4; region++) {
        heap_caps_get_info(&info[region], regions[region].caps);
        totals[region] = heap_caps_get_total_size(regions[region].caps);
    }
    int64_t capture_us = esp_timer_get_time() - sampled_us;
    const char *label = phase ? phase : "unspecified";
    ESP_LOGW("djlink_memory", "memory_snapshot,v1,phase=%s,sample_us=%" PRId64 ",capture_us=%" PRId64 ",caller_stack_free=%u",
        label, sampled_us, capture_us, (unsigned)uxTaskGetStackHighWaterMark(NULL));
    for (unsigned region = 0; region < 4; region++) {
        ESP_LOGW("djlink_memory", "memory_heap,v1,phase=%s,sample_us=%" PRId64 ",region=%s,total=%zu,allocated=%zu,free=%zu,minimum=%zu,largest=%zu",
            label, sampled_us, regions[region].name, totals[region], info[region].total_allocated_bytes,
            info[region].total_free_bytes, info[region].minimum_free_bytes, info[region].largest_free_block);
    }
}

bool djlink_diagnostics_command(const char *line, size_t length)
{
    if (!line) return false;
    if (length && line[length - 1] == '\r') length--;
#ifdef ESP_PLATFORM
    if (length == 10 && !memcmp(line, "diag cache", 10)) {
        extern void djlink_diagnostics_cache_start(void);
        djlink_diagnostics_cache_start();
        return true;
    }
    if (length == 8 && !memcmp(line, "diag cpu", 8)) {
        extern void djlink_diagnostics_cpu_start(void);
        djlink_diagnostics_cpu_start();
        return true;
    }
#endif
    if (length != 11 || memcmp(line, "diag memory", 11)) return false;
    djlink_diagnostics_memory("console");
    return true;
}
