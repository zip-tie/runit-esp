/**
 * @file sys_mqtt_router.h
 * @brief The MQTT router ops (MODULE_ID_MQTT): the STATUS and CONFIG records, their wire layouts and the command table.
 */
#pragma once

#include <stdint.h>

#include "router_table.h"
#include "sys_mqtt_link.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Ops under the root key MODULE_ID_MQTT = 0x39, packed, little-endian; contract_mqtt.json names them.
 * Never renumber. The router registers itself (ROUTER_MODULE_REGISTER). */

/** @brief STATUS answer (101 B): the link's state, the broker, the client session state, and whether it is wanted. */
typedef struct __attribute__((packed)) {
  uint8_t online;                                  /**< 1 = Wi-Fi + TCP + MQTT session active */
  uint8_t client_state;                            /**< sys_mqtt_client_state_t */
  uint16_t broker_port;                            /**< Configured TCP broker port */
  char broker_host[SYS_MQTT_LINK_HOST_MAX];        /**< Configured broker host/IP, NUL-padded */
  char client_id[SYS_MQTT_CLIENT_ID_MAX];          /**< Configured MQTT client ID, NUL-padded */
  uint8_t enabled;                                 /**< 1 = wanted: from CONNECT to DISCONNECT (off at boot) */
} sys_mqtt_status_t;

_Static_assert(sizeof(sys_mqtt_status_t) == 101u, "sys_mqtt_status_t wire size");

/** @brief CONFIG mirror (164 B): broker endpoint, its credentials, and keep-alive interval. The client ID is the board's name. */
typedef struct __attribute__((packed)) {
  char broker_host[SYS_MQTT_LINK_HOST_MAX];        /**< Broker hostname or IPv4 (1..63 chars, NUL-terminated) */
  uint16_t broker_port;                            /**< Broker TCP port (1..65535) */
  char username[SYS_MQTT_CLIENT_USER_MAX];         /**< Broker user name (0..31 chars; empty: no authentication) */
  char password[SYS_MQTT_CLIENT_PASS_MAX];         /**< Broker password (0..63 chars; a read answers it empty) */
  uint16_t keepalive_sec;                          /**< Keep-Alive interval in seconds (0 = no PINGREQ is sent) */
} sys_mqtt_config_t;

_Static_assert(sizeof(sys_mqtt_config_t) == 164u, "sys_mqtt_config_t wire size");

/**
 * @brief MQTT router command table: X(P, OP_NAME, op code, key_t, value_t, flags) (cmd_table.h).
 * Sides: STATUS R, CONFIG R/W (mirror), CONNECT W, DISCONNECT W.
 */
#define MQTT_OPERATIONS(X, P)                                          \
  X(P, OP_STATUS,     0x01, cmd_none_t, sys_mqtt_status_t, 0)          \
  X(P, OP_CONFIG,     0x02, cmd_none_t, sys_mqtt_config_t, 0)          \
  X(P, OP_CONNECT,    0x03, cmd_none_t, cmd_none_t,        0)          \
  X(P, OP_DISCONNECT, 0x04, cmd_none_t, cmd_none_t,        0)

CMD_TABLE_DECLARE(MQTT)

/** @brief MQTT broker configuration and session control router under MODULE_ID_MQTT. */
ROUTER_MODULE_DECLARE(sys_mqtt_router);

#ifdef __cplusplus
}
#endif
