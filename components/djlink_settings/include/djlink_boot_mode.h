#pragma once
#include <stdbool.h>
static inline bool djlink_boot_key(char key)
{
    return key == 'm' || key == 's' || key == 'p' || key == 'g' || key == 'd';
}
static inline char djlink_boot_default(char requested)
{
    return djlink_boot_key(requested) ? requested : 'g';
}
