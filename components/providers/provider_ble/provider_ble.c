/**
 * @file provider_ble.c
 * @brief The BLE provider (provider_ble.md): one characteristic of sys_ble as a provider, both ways. What the port takes
 * goes out on it as notifications (sys_ble_send), what the client writes on it goes out of the port. A side that is not
 * wanted is a link the data matrix does not have.
 */

#include <string.h>

#include "errors.h"
#include "kconfig/provider_ble.h"
#include "provider_ble.h"
#include "sys_ble.h"
#include "sys_ble_channel.h"
#include "sys_data_provider_driver.h"

/** @brief The provider: its base, its characteristic and service, and the hook it holds on the characteristic. */
typedef struct provider_ble {
  sys_data_provider_t base;
  struct provider_ble* next;  /**< In s_made */
  uint16_t svc;
  uint16_t chr;
  bool hooked;                /**< It holds the characteristic's hook */
  cmd_send_flag_e rx_flags;   /**< The flags of what the client writes, out of the port */
  bool own_svc;               /**< A provider made the service, and this one removes it when no other is left in it */
  bool channel;               /**< It is raw: its characteristic is a channel with the provider's ID
                                   (sys_ble_channel.h) */
} provider_ble_t;

/** @brief The providers whose characteristic is made. The registry serializes create and remove, the only users. */
static provider_ble_t* s_made;

/**
 * @brief The characteristic's hook, on the BLE host task. A write is one message (one frame on a framed
 * characteristic) out of the port with the cfg's flags. NULL data is the link's state: up when `len` is not 0.
 * @param ctx  The provider (provider_ble_t*)
 * @param data The written bytes, or NULL for a link state change
 * @param len  Their count; for a link state change, nonzero when the link is up
 */
static void on_ble_rx(void* ctx, const uint8_t* data, uint32_t len) {
  provider_ble_t* me = ctx;
  if (data == NULL) {
    sys_data_provider_set_up(&me->base, len != 0u);
    return;
  }
  if (me->channel) {
    sys_ble_channel_rx((uint8_t)me->base.port.id, data, len);
  }
  data_matrix_send(&me->base.port, me->rx_flags, (cmd_in_t){data, len}, (cmd_in_t){0});
}

/**
 * @brief The port's input: the packet onto the characteristic with its flags (NOWAIT: no room, dropped at once;
 * else CONFIG_PROVIDER_BLE_SEND_WAIT_MS on the sender's task). What the characteristic does not take is lost.
 * @param self The port
 * @param from The sender's port ID (not used)
 * @param flags CMD_SEND_* of the packet
 * @param head  The packet, or its first part
 * @param body  The rest of a packet in two parts
 */
static void ble_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                   cmd_in_t body) {
  (void)from;
  const provider_ble_t* me = SYS_DATA_PROVIDER_OF(self, provider_ble_t);
  err_free(sys_ble_send(me->chr, head, body, flags, CONFIG_PROVIDER_BLE_SEND_WAIT_MS));
}

/** @brief Hands the service to another provider in it, or removes it when there is none. */
static void leave_service(provider_ble_t* me) {
  provider_ble_t* other;
  LL_FOREACH(s_made, other) {
    if (other->svc == me->svc) {
      other->own_svc = true;
      return;
    }
  }
  err_report(sys_ble_service_remove(me->svc));
}

/**
 * @brief Takes out what the provider made: its hook, its characteristic, and its service with the last provider in it.
 * Each failure is reported, and the stack is applied at the end.
 * @param me The provider
 */
static void drop(provider_ble_t* me) {
  if (me->hooked) {
    err_report(sys_ble_hook(me->chr, NULL, me, NULL));
  }
  if (me->channel) {
    sys_ble_channel_close((uint8_t)me->base.port.id);  // after the hook: none of its calls runs any more
  }
  if (me->chr != 0) {
    LL_DELETE(s_made, me);
    err_report(sys_ble_char_remove(me->chr));
  }
  if (me->own_svc) {
    leave_service(me);
  }
  sys_ble_apply();
}

/**
 * @brief Creates the provider's service (joined when it already exists), its characteristic and its hook, then applies
 * the stack. A failed create takes back what it made.
 * @param p      The provider (provider_ble_t*)
 * @param cfg_in The CREATE cfg (provider_ble_cfg_t)
 * @return NULL, ERR_BAD_ARG for a bad cfg, or the BLE error
 */
static err_h ble_create(sys_data_provider_t* p, const void* cfg_in) {
  provider_ble_t* me = (provider_ble_t*)p;
  const provider_ble_cfg_t* cfg = cfg_in;
  ERR_CHECK(cfg->svc != 0 && cfg->chr != 0 && (cfg->flags & ~PROVIDER_BLE_FRAMED) == 0u &&
                memchr(cfg->name, '\0', sizeof(cfg->name)) != NULL,
            ERR_BAD_ARG);
  const uint8_t framed = (cfg->flags & PROVIDER_BLE_FRAMED) != 0u ? SYS_BLE_CHR_FRAMED : 0u;
  me->svc = cfg->svc;
  me->rx_flags = cfg->rx_flags;

  // A service that exists is joined (its characteristic is added), unless it is locked.
  err_h err = sys_ble_service_create(cfg->svc, true);
  me->own_svc = err == NULL;
  (void)err_drop(&err, ERR_BLE_UUID_TAKEN);
  if (err == NULL) {
    err = sys_ble_char_create(cfg->svc, cfg->chr, SYS_BLE_CHR_WRITE | SYS_BLE_CHR_NOTIFY | framed,
                              SYS_BLE_TX_BYTES(CONFIG_PROVIDER_BLE_TX_ITEMS), cfg->name[0] != '\0' ? cfg->name : NULL);
    if (err == NULL) {
      me->chr = cfg->chr;
      LL_APPEND(s_made, me);
    }
  }
  if (err == NULL && framed == 0u) {
    err = sys_ble_channel_open((uint8_t)p->port.id, cfg->chr);
    me->channel = err == NULL;
  }
  if (err == NULL) {
    err = sys_ble_hook(cfg->chr, on_ble_rx, me, NULL);
    me->hooked = err == NULL;
  }
  if (err != NULL) {
    drop(me);  // a failed create is not removed
    return err;
  }
  sys_ble_apply();
  // The stack is applied first, so a client may connect at once; the framed flag is then set atomically.
  (void)__atomic_fetch_or(&p->state, (uint8_t)(framed != 0u ? SYS_DATA_PROVIDER_STATE_FRAMED : 0u), __ATOMIC_RELAXED);
  return NULL;
}

/**
 * @brief The registry's remove: takes the provider's BLE parts out (see drop).
 * @param p The provider (provider_ble_t*)
 */
static void ble_remove(sys_data_provider_t* p) {
  drop((provider_ble_t*)p);
}

SYS_DATA_PROVIDER_TYPE_DEFINE(SYS_DATA_PROVIDER_TYPE_BLE, provider_ble_cfg_t, provider_ble_t, ble_create, ble_remove,
                              ble_in, NULL, 0)
