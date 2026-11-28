#pragma once
#include <stdint.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#ifdef CONFIG_DJLINK_LOAD_DIAGNOSTICS
void djlink_load_diag_begin(uint32_t id, uint32_t generation, uint32_t track, uint32_t submitted_ms);
void djlink_load_diag_end(int result);
uint32_t djlink_load_diag_pcm_ready_ms(void);
int64_t djlink_load_diag_now(void);
void djlink_load_diag_add(unsigned field, int64_t value);
#else
#define djlink_load_diag_begin(...) ((void)0)
#define djlink_load_diag_end(...) ((void)0)
#define djlink_load_diag_now() ((int64_t)0)
#define djlink_load_diag_add(field,value) ((void)(field),(void)(value))
#endif
enum { LD_MUTEX, LD_STOP, LD_RETIRE, LD_OPEN, LD_CUES, LD_INIT, LD_WORKER,
    LD_ANALYSIS, LD_PVBR, LD_DJI, LD_PROBE, LD_OPEN_ATTEMPTS, LD_PVBR_ATTEMPTS,
    LD_PVBR_OK, LD_DJI_ATTEMPTS, LD_DJI_OK, LD_HEADERS, LD_READS, LD_BYTES,
    LD_READ_US, LD_SEEKS, LD_SEEK_US, LD_DELAYS, LD_DELAY_US, LD_OLD_CLEANUP, LD_CRC, LD_FINITE, LD_ROUTE, LD_MANAGED_ATTEMPTS, LD_MANAGED_OK, LD_MANAGED_BYTES, LD_COUNT };
