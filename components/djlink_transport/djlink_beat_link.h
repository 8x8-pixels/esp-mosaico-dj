#pragma once

#include "djlink_clock.h"
#include "esp_err.h"
#include "host/ble_hs.h"

esp_err_t djlink_beat_link_init(bool master, void (*failure)(const char *, int));
void djlink_beat_link_reset(void);
void djlink_beat_link_ready(uint16_t connection, uint16_t handle, uint32_t session, uint32_t generation);
void djlink_beat_link_publish(const djlink_clock_t *clock, uint32_t generation);
void djlink_beat_link_tick(void);
int djlink_beat_link_receive(uint16_t connection, struct os_mbuf *buffer, uint64_t received_us);
