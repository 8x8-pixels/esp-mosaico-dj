#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "djlink_deck_app.h"
#include "esp_err.h"

esp_err_t djlink_transport_start(bool central);
void djlink_transport_set_console_handler(bool (*handler)(const char *line, size_t length));
bool djlink_deck_link_app_view(djlink_deck_app_view_t *view);
bool djlink_deck_link_app_request(const djlink_deck_app_request_t *request, uint32_t *token);
bool djlink_deck_link_app_result(djlink_deck_app_result_t *result);
