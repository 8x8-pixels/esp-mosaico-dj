#pragma once
#include <stdint.h>
typedef struct {
    uint32_t session, sequence;
    uint64_t t1, t2, t3, t4;
} djlink_clock_sample_t;
