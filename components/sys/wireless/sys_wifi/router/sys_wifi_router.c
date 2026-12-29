/**
 * @file sys_wifi_router.c
 * @brief The Wi-Fi station's router handlers: each op reads or changes sys_wifi, and the table registers them.
 */
#include "sys_wifi_router.h"

#include <string.h>

#include "kconfig/sys_wifi.h"

ROUTER_READ(WIFI, OP_STATUS)
{
  sys_wifi_status_t st;
  memset(&st, 0, sizeof(st));
  st.state = (uint8_t)sys_wifi_get_state();
  st.last_error = sys_wifi_get_last_error();
  ERR_TRY(sys_wifi_get_ip(st.ip, sizeof(st.ip)));
  ERR_TRY(sys_wifi_get_ssid(st.ssid, sizeof(st.ssid)));
  st.scanning = sys_wifi_is_scanning() ? 1u : 0u;
  return cmd_reply(out, &st, sizeof(st));
}

ROUTER_READ(WIFI, OP_CONFIG)
{
  sys_wifi_config_t cfg;
  memset(&cfg, 0, sizeof(cfg));
  ERR_TRY(sys_wifi_get_ssid(cfg.ssid, sizeof(cfg.ssid)));
  return cmd_reply(out, &cfg, sizeof(cfg));
}

ROUTER_WRITE(WIFI, OP_CONFIG)
{
  ERR_CHECK(memchr(args->ssid, '\0', sizeof(args->ssid)) != NULL &&
                memchr(args->password, '\0', sizeof(args->password)) != NULL,
            ERR_WIFI_BAD_ARG);
  return sys_wifi_configure(args->ssid, args->password);
}

ROUTER_WRITE(WIFI, OP_CONNECT)
{
  return sys_wifi_connect();
}

ROUTER_WRITE(WIFI, OP_DISCONNECT)
{
  return sys_wifi_disconnect();
}

ROUTER_WRITE(WIFI, OP_SCAN)
{
  return sys_wifi_scan();
}

ROUTER_READ(WIFI, OP_SCAN_RESULTS)
{
  // Straight into the answer: a network is packed, so any place of it will do, and one answer has room for them all.
  _Static_assert(CONFIG_SYS_WIFI_SCAN_MAX * sizeof(sys_wifi_ap_t) <= CMD_DATA_MAX, "a scan's networks fit an answer");
  const size_t count = sys_wifi_get_scan((sys_wifi_ap_t*)out->data, out->cap / sizeof(sys_wifi_ap_t));
  out->len = (uint32_t)(count * sizeof(sys_wifi_ap_t));
  return NULL;
}

/** @brief The ops of this module and their access sides (R: read, W: write), as the table declares them. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_R(WIFI, OP_STATUS),
    ROUTER_ENTRY(WIFI, OP_CONFIG),
    ROUTER_ENTRY_W(WIFI, OP_CONNECT),
    ROUTER_ENTRY_W(WIFI, OP_DISCONNECT),
    ROUTER_ENTRY_W(WIFI, OP_SCAN),
    ROUTER_ENTRY_R(WIFI, OP_SCAN_RESULTS),
};

ROUTER_MODULE(sys_wifi_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_WIFI, sys_wifi_router)
