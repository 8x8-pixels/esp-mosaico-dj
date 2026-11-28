#pragma once

#include "esp_err.h"
#include "host/ble_hs.h"

esp_err_t djlink_time_link_init(bool central, void (*failure_handler)(const char *, int));
void djlink_time_link_wake(void);
void djlink_time_link_reset(void);
void djlink_time_link_ready(uint16_t connection, uint32_t session, uint32_t generation,
                            uint16_t request_handle, uint16_t response_handle);
int djlink_time_link_request(uint16_t connection, struct os_mbuf *buffer, int64_t t2);
void djlink_time_link_response(uint16_t connection, uint16_t handle, struct os_mbuf *buffer, int64_t t4);
