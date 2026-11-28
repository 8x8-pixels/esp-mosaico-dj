#include "djlink_audio_picola_pie.h"
#include "djlink_audio_picola_stream.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc.h"
#include "soc/soc_caps.h"

#if !CONFIG_IDF_TARGET_ESP32S31 || !SOC_CPU_HAS_PIE
#error "PICOLA PIE adapter requires ESP32-S31 HP1"
#endif

_Static_assert(sizeof(djlink_audio_picola_stream_t) == 15728, "Update PICOLA target state budget");
_Static_assert(sizeof(djlink_audio_rate_journal_t) == 288, "Update rate journal budget");
_Static_assert(sizeof(djlink_audio_picola_pie_workspace_t) == 15392, "Update PICOLA PIE SRAM budget");

extern void djlink_audio_picola_sad32_pie(const int32_t *first, const int32_t *second,
                                         uint32_t *sums, size_t count);

bool djlink_audio_picola_pie_memory_valid(const djlink_audio_picola_pie_workspace_t *work)
{
    uintptr_t start = (uintptr_t)work;
    return work && (start & 15U) == 0 && start >= SOC_DIRAM_DRAM_LOW &&
           start < SOC_DIRAM_DRAM_HIGH && sizeof(*work) <= SOC_DIRAM_DRAM_HIGH - start;
}

static void checked_sad(const int32_t *first, const int32_t *second, uint32_t *sums, size_t count)
{
    configASSERT(xPortGetCoreID() == 1);
    djlink_audio_picola_sad32_pie(first, second, sums, count);
}

static void scalar_sad(const int32_t *a,const int32_t *b,uint32_t sums[4],size_t count)
{
    for(unsigned i=0;i<4;i++) sums[i]=0;
    for(size_t i=0;i<count;i++) {int32_t d=a[i]-b[i];sums[i%4]+=(uint32_t)(d<0?-d:d);}
}

static size_t scalar_period(const int16_t *input, unsigned low, unsigned high)
{
    uint32_t best = UINT32_MAX;
    size_t period = low;
    for (size_t lag = low; lag <= high; ++lag) {
        uint32_t error = 0;
        for (size_t i = 0; i < high; ++i) {
            int32_t difference = (int32_t)input[i] - input[i + lag];
            error += (uint32_t)(difference < 0 ? -difference : difference);
        }
        if (error < best) { best = error; period = lag; }
    }
    return period;
}

bool djlink_audio_picola_pie_self_test(djlink_audio_picola_pie_workspace_t *work)
{
    if (xPortGetCoreID() != 1 || !djlink_audio_picola_pie_memory_valid(work)) return false;
    work->search.sad = checked_sad;
    /* Check the actual lane sums before checking the complete search. */
    for (size_t i = 0; i < 960; ++i) {
        work->search.first[i] = i & 1U ? INT16_MIN : INT16_MAX;
        work->search.shifted[i] = -1 - work->search.first[i];
    }
    checked_sad(work->search.first, work->search.shifted, work->search.sums, 960);
    for (size_t i = 0; i < 4; ++i) if (work->search.sums[i] != 240U * 65535U) return false;
    const unsigned presets[][2] = {{120, 739}, {96, 960}, {120, 600}};
    uint32_t random = 12345;
    for (unsigned pattern = 0; pattern < 3; ++pattern) {
        for (size_t i = 0; i < 1920; ++i) {
            random = random * 1664525U + 1013904223U;
            work->probe[i] = pattern == 0 ? 0 : pattern == 1 ? (i & 1U ? INT16_MIN : INT16_MAX) :
                             (int16_t)((int32_t)(random >> 16) - 32768);
        }
        for (size_t p = 0; p < 3; ++p) {
            if (scalar_period(work->probe, presets[p][0], presets[p][1]) !=
                djlink_audio_picola_search_wide(work->probe, presets[p][0], presets[p][1], &work->search)) return false;
            work->search.sad=scalar_sad;
            size_t quick=djlink_audio_picola_search_quick(work->probe,presets[p][0],presets[p][1],&work->search);
            work->search.sad=checked_sad;
            if(quick!=djlink_audio_picola_search_quick(work->probe,presets[p][0],presets[p][1],&work->search)) return false;

        }
    }
    return true;
}
