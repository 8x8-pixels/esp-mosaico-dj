#pragma once
#include "djlink_phase_mailbox.h"
bool djlink_audio_output_phase_submit_detail(const djlink_sync_v3_t *,const djlink_phase_detail_t *);
bool djlink_audio_output_phase_result_detail(djlink_sync_v3_t *,djlink_phase_detail_t *);
#include "djlink_sync_v3.h"
bool djlink_audio_output_phase_submit(const djlink_sync_v3_t *);
void djlink_audio_output_phase_cancel(void);
bool djlink_audio_output_phase_result(djlink_sync_v3_t *);
