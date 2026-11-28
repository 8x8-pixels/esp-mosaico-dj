#include "djlink_cache_stats.h"
void djlink_cache_stats_add(djlink_cache_stats_t *stats, const uint32_t values[DJLINK_CACHE_FIELDS], uint32_t valid_mask)
{
    stats->valid_mask = stats->started ? stats->valid_mask & valid_mask : valid_mask;
    for (unsigned i=0; i<DJLINK_CACHE_FIELDS; ++i) {
        if (stats->valid_mask & (1u<<i)) stats->total[i] += (uint32_t)(values[i]-stats->previous[i]);
        stats->previous[i]=values[i];
    }
    stats->started=true;
}
bool djlink_cache_stats_miss_ppm(const djlink_cache_stats_t *stats, uint64_t *ppm)
{
    // Fields0/3 are SDK completed accesses / next-level line fills.
    if ((stats->valid_mask & 9u)!=9u || !stats->total[0]) { *ppm=0; return false; }
    *ppm=stats->total[3]*1000000u/stats->total[0];
    return true;
}
