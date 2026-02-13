#pragma once

#include "esp_err.h"
#include <stdint.h>

#define WOL_PACKET_LEN 102

/** Build a WoL magic packet into buf (must be >= 102 bytes) */
void wol_build_packet(uint8_t *buf, const uint8_t mac[6]);

/** Send a WoL magic packet via UDP broadcast to 255.255.255.255:9 */
esp_err_t wol_send(const uint8_t mac[6]);
