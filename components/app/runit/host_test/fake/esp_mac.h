/**
 * @file esp_mac.h
 * @brief ESP-IDF's `esp_mac.h` for the test of the board's wiring: only the read of an address (test_ways.c).
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"

typedef enum { ESP_MAC_BT } esp_mac_type_t;

esp_err_t esp_read_mac(uint8_t* mac, esp_mac_type_t type);
