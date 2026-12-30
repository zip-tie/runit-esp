/**
 * @file provider_uart.c
 * @brief The UART provider (provider_uart.md): any CONTRACT_UART device as a provider. What the port takes goes onto
 * the UART (OP_SEND_FRAME), what the UART hears goes out of the port (OP_RX_HOOK).
 */

#include "errors.h"
#include "kconfig/provider_uart.h"
#include "sys_data_provider.h"
#include "sys_data_provider_driver.h"
#include "sys_device.h"
#include "sys_device_events.h"
#include "sys_event.h"
#include "sys_uart_contract.h"

_Static_assert(CONFIG_PROVIDER_UART_SEND_WAIT_MS <= SYS_UART_WAIT_MAX_MS, "PROVIDER_UART_SEND_WAIT_MS over the UART's");

/** @brief CREATE cfg: the UART device and how what it hears goes on. */
typedef struct __attribute__((packed)) {
  uint8_t device;         /**< A CONTRACT_UART device ID */
  cmd_send_flag_e flags;  /**< The flags of each message out of the port (CMD_SEND_NOWAIT: the UART's RX never waits) */
} provider_uart_cfg_t;

/** @brief The provider: its base, the device it reads and writes, and the flags of what it hears. */
typedef struct {
  sys_data_provider_t base;
  uint8_t device;         /**< SYS_DEVICE_ID_NONE once the UART is removed */
  cmd_send_flag_e flags;  /**< The flags of each message out of the port */
} provider_uart_t;

/**
 * @brief The UART's reader, on its RX task under the UART's lock: a message out of the port with the cfg's flags
 * (without CMD_SEND_NOWAIT a taker may wait for room, and the UART's RX with it). NULL data, once, when the UART is
 * removed: the provider forgets its device number, so it never sends to a device made again under it, and it is set down.
 * @param ctx  The provider (provider_uart_t*)
 * @param data The message, or NULL when the UART is removed
 * @param len  Its size
 */
static void on_rx(void* ctx, const uint8_t* data, uint32_t len) {
  provider_uart_t* me = ctx;
  if (data == NULL) {
    me->device = SYS_DEVICE_ID_NONE;
    sys_data_provider_set_up(&me->base, false);
    return;
  }
  data_matrix_send(&me->base.port, me->flags, (cmd_in_t){data, len}, (cmd_in_t){0});
}

/**
 * @brief The port's input: the packet onto the UART's queue with its flags (NOWAIT: no room, dropped at once; else it
 * waits for room up to CONFIG_PROVIDER_UART_SEND_WAIT_MS). What the UART does not take is lost.
 * @param self The port
 * @param from The sender's port ID (not used)
 * @param flags CMD_SEND_* of the packet
 * @param head  The packet, or its first part
 * @param body  The rest of a packet in two parts
 */
static void uart_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                    cmd_in_t body) {
  (void)from;
  const provider_uart_t* me = SYS_DATA_PROVIDER_OF(self, provider_uart_t);
  err_free(SYS_DEVICE_SET(me->device, CONTRACT_UART, OP_SEND_FRAME, .frame = head, .body = body,
                          .wait_ms = CONFIG_PROVIDER_UART_SEND_WAIT_MS, .flags = flags));
}

/**
 * @brief Reads the UART's info, sets the provider's device, flags and state (WIRED and UP, and FRAMED for a framed UART),
 * and hooks the UART's RX to the provider.
 * @param p      The provider (provider_uart_t*)
 * @param cfg_in The CREATE cfg (provider_uart_cfg_t)
 * @return NULL, or the error of the device's INFO or RX_HOOK op
 */
static err_h uart_create(sys_data_provider_t* p, const void* cfg_in) {
  const provider_uart_cfg_t* cfg = cfg_in;
  sys_uart_info_t info;
  ERR_TRY(SYS_DEVICE_GET(cfg->device, CONTRACT_UART, OP_INFO, &info));
  provider_uart_t* me = (provider_uart_t*)p;
  me->device = cfg->device;
  me->flags = cfg->flags;
  // A UART is up as long as it exists.
  p->state |= (uint8_t)(SYS_DATA_PROVIDER_STATE_WIRED | SYS_DATA_PROVIDER_STATE_UP |
                        (info.mode == SYS_UART_MODE_FRAMED ? SYS_DATA_PROVIDER_STATE_FRAMED : 0u));
  return SYS_DEVICE_SET(cfg->device, CONTRACT_UART, OP_RX_HOOK, .cb = on_rx, .ctx = p);
}

/**
 * @brief Clears the UART's RX hook, so the UART no longer reaches the provider.
 * @param p The provider (provider_uart_t*)
 */
static void uart_remove(sys_data_provider_t* p) {
  // The UART may be gone already: its hook is then gone with it, and the error of the clear is dropped.
  err_free(SYS_DEVICE_SET(((provider_uart_t*)p)->device, CONTRACT_UART, OP_RX_HOOK, .cb = NULL, .ctx = p));
}

/* ----------------------------------------------------------------------------
 * The provider of a framed UART device: made with the device, taken away with it
 * ------------------------------------------------------------------------- */

#define AUTO_BASE 0x40u  // the provider of UART device `d` is AUTO_BASE + d: below 0x80, so a session can attach it
#define AUTO_MAX  0x40u  // devices 0..AUTO_MAX - 1 have one

/** @brief The generation of the device each auto provider was made for; 0: none. */
static uint8_t s_auto_gen[AUTO_MAX];

/**
 * @brief Makes the provider of a device created as a framed UART (a way to another board), with ID AUTO_BASE + the
 * device and NOWAIT sends. Other devices, and IDs past AUTO_MAX, are ignored. The provider of the ID's last device goes
 * first, when its REMOVED (deferred by a sweep of many devices) is still on its way.
 * @param event The CREATED event (its source is the device)
 * @param ctx   Not used
 * @return NULL, or the provider's create error
 */
static err_h on_device_created(const sys_event_t* event, void* ctx) {
  (void)ctx;
  const uint8_t device = (uint8_t)event->key.source;
  if (device >= AUTO_MAX) {
    return NULL;
  }
  if (s_auto_gen[device] != 0u) {
    s_auto_gen[device] = 0u;
    err_report(sys_data_provider_remove((uint8_t)(AUTO_BASE + device)));
  }
  sys_uart_info_t info;
  err_h not_uart = SYS_DEVICE_GET(device, CONTRACT_UART, OP_INFO, &info);
  if (not_uart != NULL) {
    err_free(not_uart);
    return NULL;
  }
  if (info.mode != SYS_UART_MODE_FRAMED) {
    return NULL;
  }
  const provider_uart_cfg_t cfg = {.device = device, .flags = CMD_SEND_NOWAIT};
  ERR_TRY(sys_data_provider_create((uint8_t)(AUTO_BASE + device), SYS_DATA_PROVIDER_TYPE_UART, false, &cfg, sizeof(cfg)));
  s_auto_gen[device] = ((const evt_data_SYS_DEVICE_EV_CREATED_t*)event->data)->gen;
  return NULL;
}

/**
 * @brief Removes the provider made for the removed generation of a device. A REMOVED may arrive after the next CREATED,
 * so only the provider of that generation goes.
 * @param event The REMOVED event (its source is the device)
 * @param ctx   Not used
 * @return NULL, or the removal error
 */
static err_h on_device_removed(const sys_event_t* event, void* ctx) {
  (void)ctx;
  const uint8_t device = (uint8_t)event->key.source;
  if (device >= AUTO_MAX || s_auto_gen[device] == 0u ||
      s_auto_gen[device] != ((const evt_data_SYS_DEVICE_EV_REMOVED_t*)event->data)->gen) {
    return NULL;
  }
  s_auto_gen[device] = 0u;
  return sys_data_provider_remove((uint8_t)(AUTO_BASE + device));
}

/**
 * @brief Subscribes to the device CREATED and REMOVED events at load time, before app_main. Inline: the provider is
 * there when the CREATE returns, because the next step of a stored record attaches a session to it.
 */
__attribute__((constructor)) static void uart_auto_start(void) {
  sys_event_listen_boot(SYS_EVENT_FILTER(SYS_DEVICE_EV_CREATED), on_device_created, SYS_EVENT_RUN_INLINE);
  sys_event_listen_boot(SYS_EVENT_FILTER(SYS_DEVICE_EV_REMOVED), on_device_removed, SYS_EVENT_RUN_INLINE);
}

SYS_DATA_PROVIDER_TYPE_DEFINE(SYS_DATA_PROVIDER_TYPE_UART, provider_uart_cfg_t, provider_uart_t, uart_create,
                              uart_remove, uart_in, NULL, 0)
