#pragma once

#include <stdbool.h>
#include <stddef.h>

void djlink_diagnostics_memory(const char *phase);
bool djlink_diagnostics_command(const char *line, size_t length);
