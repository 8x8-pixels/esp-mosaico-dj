#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define DJLINK_DISCOVERY_SIZE 23
// Payload of AD type 0x21, including the little-endian 128-bit service UUID.
bool djlink_discovery_encode(uint8_t out[DJLINK_DISCOVERY_SIZE], const uint8_t local[6]);
bool djlink_discovery_decode(const uint8_t *data, size_t size, const uint8_t local[6], uint8_t peer[6]);
