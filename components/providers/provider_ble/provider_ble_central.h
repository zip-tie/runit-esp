/**
 * @file provider_ble_central.h
 * @brief The CREATE config of provider_ble_central (provider_ble.md): an outgoing BLE central connection to another
 * runIT board (SYS_DATA_PROVIDER_TYPE_BLE_CENTRAL). Connects and reconnects automatically; framed session on `chr`.
 */
#pragma once

#include <stdint.h>

#include "cmd_types.h"

/** @brief CREATE cfg, 12 B: peer BLE address and target GATT UUIDs. */
typedef struct __attribute__((packed)) {
  uint8_t addr_type;         /**< NimBLE address type (0 = public, 1 = random) */
  uint8_t addr[6];           /**< Peer BLE MAC address (little-endian, as BLE SCAN reports) */
  uint16_t svc;              /**< Target runIT service UUID (e.g. 0xFFE0) */
  uint16_t chr;              /**< Framed session characteristic UUID (e.g. 0xFFE1) */
  cmd_send_flag_e rx_flags;  /**< The flags of each received frame out of the port (CMD_SEND_NOWAIT) */
} provider_ble_central_cfg_t;

_Static_assert(sizeof(provider_ble_central_cfg_t) == 12u, "provider_ble_central CREATE cfg");
