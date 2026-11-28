#pragma once
#include "djlink_operation_stream.h"
/* Loader single producer; link single event consumer. No source pointer escapes. */
bool djlink_audio_output_operation(djlink_operation_command_t);
bool djlink_audio_output_operation_event(djlink_operation_event_t *);
djlink_operation_view_t djlink_audio_output_operation_view(uint32_t *active_parent);
void djlink_audio_output_operation_intent(uint32_t parent,uint32_t token);
bool djlink_audio_output_operation_reset(uint32_t current);
