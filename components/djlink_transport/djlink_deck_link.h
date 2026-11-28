#pragma once

#include "djlink_clock.h"
#include "esp_err.h"
#include "host/ble_hs.h"

esp_err_t djlink_deck_link_init(bool central, void (*failure)(const char *, int));
void djlink_deck_link_ready(uint16_t connection, uint16_t handle, uint32_t session, uint32_t generation);
void djlink_deck_link_reset(void);
int djlink_deck_link_receive(uint16_t connection, struct os_mbuf *buffer);
void djlink_deck_link_clock_service(const djlink_clock_t *clock, uint32_t generation);
