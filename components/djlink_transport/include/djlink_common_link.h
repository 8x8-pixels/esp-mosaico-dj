#pragma once
#include "esp_err.h"
// GUI connection bring-up only: validation does not start the legacy P3 clock/deck tasks.
esp_err_t djlink_common_link_start(void);
