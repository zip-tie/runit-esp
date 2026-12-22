/**
 * @file ble_uuid.h
 * @brief NimBLE's 16-bit UUIDs for sys_ble host tests.
 */
#pragma once

#include <stdint.h>

#define BLE_UUID_TYPE_16 16

typedef struct {
  uint8_t type;
} ble_uuid_t;

typedef struct {
  ble_uuid_t u;
  uint16_t value;
} ble_uuid16_t;

typedef union {
  ble_uuid_t u;
  ble_uuid16_t u16;
} ble_uuid_any_t;

#define BLE_UUID16_INIT(uuid16) {.u = {.type = BLE_UUID_TYPE_16}, .value = (uuid16)}

uint16_t ble_uuid_u16(const ble_uuid_t* uuid);
