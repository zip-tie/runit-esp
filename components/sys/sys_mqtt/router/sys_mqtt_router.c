/**
 * @file sys_mqtt_router.c
 * @brief The MQTT router handlers: each op reads or changes sys_mqtt_link, and the table registers them.
 */
#include "sys_mqtt_router.h"

#include <string.h>

ROUTER_READ(MQTT, OP_STATUS)
{
  value->online = sys_mqtt_link_is_online() ? 1u : 0u;
  uint16_t port = 0u;
  ERR_TRY(sys_mqtt_link_get_broker(value->broker_host, sizeof(value->broker_host), &port));
  value->broker_port = port;
  sys_mqtt_client_state_e state = SYS_MQTT_STATE_DISCONNECTED;
  ERR_TRY(sys_mqtt_link_get_session(&state, value->client_id, sizeof(value->client_id)));
  value->client_state = (uint8_t)state;
  value->enabled = sys_mqtt_link_is_enabled() ? 1u : 0u;

  return NULL;
}

ROUTER_READ(MQTT, OP_CONFIG)
{
  uint16_t port = 0u;
  ERR_TRY(sys_mqtt_link_get_broker(value->broker_host, sizeof(value->broker_host), &port));
  value->broker_port = port;
  uint16_t keepalive = 0u;
  ERR_TRY(sys_mqtt_link_get_login(value->username, sizeof(value->username), &keepalive));
  value->keepalive_sec = keepalive;

  return NULL;
}

ROUTER_WRITE(MQTT, OP_CONFIG)
{
  ERR_CHECK(memchr(args->broker_host, '\0', sizeof(args->broker_host)) != NULL &&
                memchr(args->username, '\0', sizeof(args->username)) != NULL &&
                memchr(args->password, '\0', sizeof(args->password)) != NULL,
            ERR_MQTT_BAD_ARG);

  ERR_TRY(sys_mqtt_link_set_broker(args->broker_host, args->broker_port));
  return sys_mqtt_link_set_login(args->username, args->password, args->keepalive_sec);
}

ROUTER_WRITE(MQTT, OP_CONNECT)
{
  return sys_mqtt_link_connect();
}

ROUTER_WRITE(MQTT, OP_DISCONNECT)
{
  return sys_mqtt_link_disconnect();
}

/** @brief The ops of this module and their access sides (R: read, W: write), as the table declares them. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_R(MQTT, OP_STATUS),
    ROUTER_ENTRY(MQTT, OP_CONFIG),
    ROUTER_ENTRY_W(MQTT, OP_CONNECT),
    ROUTER_ENTRY_W(MQTT, OP_DISCONNECT),
};

ROUTER_MODULE(sys_mqtt_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_MQTT, sys_mqtt_router)
