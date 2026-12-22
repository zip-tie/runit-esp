/**
 * @file provider_ble_central.c
 * @brief Outgoing BLE central provider (SYS_DATA_PROVIDER_TYPE_BLE_CENTRAL): connects to another runIT board over BLE,
 * subscribes to its framed session characteristic and optional raw telemetry characteristic, and exposes the link as a
 * framed, wireless provider of sys_data_provider so sys_session can attach SYS_SESSION_SLAVE over it identically to UART.
 */

#include "provider_ble_central.h"

#include "errors.h"
#include "kconfig/provider_ble.h"
#include "sys_ble.h"
#include "sys_data_provider_driver.h"

/** @brief The provider: its base, the RX flags, and whether the central link is open. */
typedef struct {
  sys_data_provider_t base;
  uint8_t rx_flags;  /**< CMD_SEND_* of each received frame, out of the port */
  bool opened;       /**< The link is open; remove closes it */
} provider_ble_central_t;

/**
 * @brief The link's reader: NULL data is the link's state (up when `len` is not 0); otherwise a received frame goes out
 * of the port with the cfg's flags.
 * @param ctx  The provider (provider_ble_central_t*)
 * @param data The received bytes, or NULL for a link state change
 * @param len  Their count; for a link state change, nonzero when up
 */
static void on_central_rx(void* ctx, const uint8_t* data, uint32_t len) {
  provider_ble_central_t* me = ctx;
  if (data == NULL) {
    sys_data_provider_set_up(&me->base, len != 0u);
    return;
  }
  data_matrix_send(&me->base.port, me->rx_flags, data, len);
}

/**
 * @brief The port's input: the packet goes to the central link with its flags (NOWAIT: no room, dropped at once; else
 * it waits CONFIG_PROVIDER_BLE_SEND_WAIT_MS).
 * @param self  The port (not used)
 * @param from  The sender's port ID (not used)
 * @param flags CMD_SEND_* of the packet
 * @param data  The packet
 * @param len   Its size
 */
static void central_in(data_matrix_port_t* self, data_matrix_port_id_t from, uint8_t flags, const uint8_t* data,
                       uint32_t len) {
  (void)from;
  (void)self;
  err_free(sys_ble_central_send((cmd_in_t){.data = data, .len = len}, flags, CONFIG_PROVIDER_BLE_SEND_WAIT_MS));
}

/**
 * @brief Opens the central link to the cfg's peer (it connects and reconnects by itself) and marks the provider framed.
 * @param p      The provider (provider_ble_central_t*)
 * @param cfg_in The CREATE cfg (provider_ble_central_cfg_t)
 * @return NULL, ERR_BAD_ARG for a zero service or characteristic UUID, or the link's open error
 */
static err_h central_create(sys_data_provider_t* p, const void* cfg_in) {
  provider_ble_central_t* me = (provider_ble_central_t*)p;
  const provider_ble_central_cfg_t* cfg = cfg_in;
  ERR_CHECK(cfg->svc != 0 && cfg->chr != 0, ERR_BAD_ARG);
  me->rx_flags = cfg->rx_flags;
  ERR_TRY(sys_ble_central_open(cfg->addr_type, cfg->addr, cfg->svc, cfg->chr, cfg->telem,
                               SYS_BLE_TX_BYTES(CONFIG_PROVIDER_BLE_TX_ITEMS), on_central_rx, me));
  me->opened = true;
  // Framed, wireless (no STATE_WIRED): sys_session attaches SYS_SESSION_SLAVE, sys_device_remote uses cached watches.
  (void)__atomic_fetch_or(&p->state, SYS_DATA_PROVIDER_STATE_FRAMED, __ATOMIC_RELAXED);
  return NULL;
}

/**
 * @brief Closes the central link, if it was opened.
 * @param p The provider (provider_ble_central_t*)
 */
static void central_remove(sys_data_provider_t* p) {
  provider_ble_central_t* me = (provider_ble_central_t*)p;
  if (me->opened) {
    sys_ble_central_close(me);
    me->opened = false;
  }
}

SYS_DATA_PROVIDER_TYPE_DEFINE(SYS_DATA_PROVIDER_TYPE_BLE_CENTRAL, provider_ble_central_cfg_t, provider_ble_central_t,
                              central_create, central_remove, central_in, NULL, 0)
