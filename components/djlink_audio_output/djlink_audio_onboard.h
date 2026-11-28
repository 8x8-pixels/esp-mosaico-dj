#pragma once
#include "driver/i2s_std.h"
esp_err_t djlink_audio_onboard_open(i2s_chan_handle_t channel);
void djlink_audio_onboard_close(void);
