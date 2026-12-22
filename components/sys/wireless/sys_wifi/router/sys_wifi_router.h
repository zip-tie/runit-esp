/**
 * @file sys_wifi_router.h
 * @brief The Wi-Fi station's router ops (MODULE_ID_WIFI): the STATUS, CONFIG, CONNECT, DISCONNECT, SCAN and SCAN_RESULTS
 * records, their wire layouts and the command table.
 */
#pragma once

#include <stdint.h>

#include "router_table.h"
#include "sys_wifi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Ops under the root key MODULE_ID_WIFI = 0x38, packed, little-endian; contract_wifi.json names them.
 * Never renumber. The router registers itself (ROUTER_MODULE_REGISTER). */

/** @brief STATUS answer (55 B): the state, the last error, the IPv4 address, the SSID and whether a scan runs. */
typedef struct __attribute__((packed)) {
  uint8_t state;                    /**< sys_wifi_state_t */
  int32_t last_error;               /**< sys_wifi_get_last_error: the reason of the last drop, 0 once joined */
  char ip[SYS_WIFI_IP_MAX];         /**< IPv4 address, NUL-padded, "" when not connected */
  char ssid[SYS_WIFI_SSID_MAX];     /**< The set SSID, NUL-padded */
  uint8_t scanning;                 /**< 1 while a scan (SCAN) runs */
} sys_wifi_status_t;

_Static_assert(sizeof(sys_wifi_status_t) == 55u, "sys_wifi_status_t wire size");
_Static_assert(sizeof(sys_wifi_ap_t) == 35u, "sys_wifi_ap_t wire size");

/** @brief CONFIG mirror (98 B): Wi-Fi credentials; read returns SSID with password zeroed. */
typedef struct __attribute__((packed)) {
  char ssid[SYS_WIFI_SSID_MAX];         /**< Wi-Fi SSID, NUL-terminated (1..32 chars) */
  char password[SYS_WIFI_PASSWORD_MAX]; /**< Wi-Fi password, NUL-terminated (0..64 chars) */
} sys_wifi_config_t;

_Static_assert(sizeof(sys_wifi_config_t) == 98u, "sys_wifi_config_t wire size");

/**
 * @brief Wi-Fi router command table: X(P, OP_NAME, op code, key_t, value_t, flags) (cmd_table.h).
 * Sides: STATUS R, CONFIG R/W (mirror), CONNECT W (returns at once, kept joined), DISCONNECT W, SCAN W (starts a
 * scan, returns at once; STATUS scanning until done), SCAN_RESULTS R (an array of sys_wifi_ap_t, strongest first).
 */
#define WIFI_OPERATIONS(X, P)                                          \
  X(P, OP_STATUS,       0x01, cmd_none_t, sys_wifi_status_t, 0)        \
  X(P, OP_CONFIG,       0x02, cmd_none_t, sys_wifi_config_t, 0)        \
  X(P, OP_CONNECT,      0x03, cmd_none_t, cmd_none_t,        0)        \
  X(P, OP_DISCONNECT,   0x04, cmd_none_t, cmd_none_t,        0)        \
  X(P, OP_SCAN,         0x05, cmd_none_t, cmd_none_t,        0)        \
  X(P, OP_SCAN_RESULTS, 0x06, cmd_none_t, sys_wifi_ap_t,     0)

CMD_TABLE_DECLARE(WIFI)

/** @brief Wi-Fi configuration and status router under MODULE_ID_WIFI. */
ROUTER_MODULE_DECLARE(sys_wifi_router);

#ifdef __cplusplus
}
#endif
