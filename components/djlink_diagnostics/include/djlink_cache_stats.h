#pragma once
#include <stdbool.h>
#include <stdint.h>
#define DJLINK_CACHE_FIELDS 5u
typedef struct {
    uint32_t previous[DJLINK_CACHE_FIELDS], valid_mask;
    uint64_t total[DJLINK_CACHE_FIELDS];
    bool started;
} djlink_cache_stats_t;
void djlink_cache_stats_add(djlink_cache_stats_t *stats, const uint32_t values[DJLINK_CACHE_FIELDS], uint32_t valid_mask);
bool djlink_cache_stats_miss_ppm(const djlink_cache_stats_t *stats, uint64_t *ppm);
