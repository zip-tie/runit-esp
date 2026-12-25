/**
 * @file sys_ble_channel.c
 * @brief The channels (sys_ble_channel.h): the last message in of each, and a message out checked against the MTU.
 */
#include "sys_ble_channel.h"

#include <string.h>

#include "kconfig/sys_ble.h"
#include "sys_ble_internal.h"
#include "utils.h"

_Static_assert(SYS_BLE_CHANNEL_MAX == BLE_ATT_ATTR_MAX_LEN, "a message is a value of an attribute");
_Static_assert(SYS_BLE_CHANNEL_MAX <= CMD_FRAME_MAX, "a message fits an item of the TX buffer");

/** @brief A channel: its characteristic and the last message in. */
typedef struct {
  uint32_t seq;  /**< The message's number, 0 = none yet */
  uint16_t uuid; /**< The characteristic, 0 = not open */
  uint16_t len;
  uint8_t id;
  uint8_t data[SYS_BLE_CHANNEL_MAX];
} channel_t;

/** @brief Guards the channels. Taken after g_ble_calls (a hook), never with g_ble_lock. */
U_MUTEX_DEFINE(g_ble_channels_lock);
static U_PSRAM_BSS channel_t s_channels[CONFIG_SYS_BLE_CHANNELS_MAX];
/** @brief The number of the last message of any channel: a channel opened again never repeats one a reader has. */
static uint32_t s_seq;

/** @brief The open channel `id`, NULL when there is none. Under g_ble_channels_lock. */
static channel_t* find(uint8_t id) {
  for (uint32_t i = 0; i < CONFIG_SYS_BLE_CHANNELS_MAX; i++) {
    if (s_channels[i].uuid != 0 && s_channels[i].id == id) {
      return &s_channels[i];
    }
  }
  return NULL;
}

err_h sys_ble_channel_open(uint8_t id, uint16_t uuid) {
  U_MUTEX_GUARD(g_ble_channels_lock);
  for (uint32_t i = 0; i < CONFIG_SYS_BLE_CHANNELS_MAX; i++) {
    channel_t* c = &s_channels[i];
    if (c->uuid == 0) {
      c->uuid = uuid;
      c->id = id;
      c->len = 0;
      c->seq = 0;
      return NULL;
    }
  }
  return ERR_NEW(ERR_FULL, .max = CONFIG_SYS_BLE_CHANNELS_MAX);
}

void sys_ble_channel_close(uint8_t id) {
  U_MUTEX_GUARD(g_ble_channels_lock);
  channel_t* c = find(id);
  if (c != NULL) {
    c->uuid = 0;
  }
}

void sys_ble_channel_rx(uint8_t id, const uint8_t* data, uint32_t len) {
  U_MUTEX_GUARD(g_ble_channels_lock);
  channel_t* c = find(id);
  if (c == NULL) {
    return;
  }
  c->len = (uint16_t)(len < SYS_BLE_CHANNEL_MAX ? len : SYS_BLE_CHANNEL_MAX);
  memcpy(c->data, data, c->len);
  s_seq = s_seq == UINT32_MAX ? 1u : s_seq + 1u;
  c->seq = s_seq;
}

err_h sys_ble_channel_send(uint8_t id, cmd_in_t data) {
  uint16_t uuid = 0;
  {
    U_MUTEX_GUARD(g_ble_channels_lock);
    const channel_t* c = find(id);
    uuid = c != NULL ? c->uuid : 0;
  }
  ERR_CHECK(uuid != 0, ERR_BLE_CHANNEL, .id = id);
  const uint32_t max = sys_ble_value_max(uuid);
  ERR_CHECK(max != 0, ERR_BLE_NO_CLIENT, .uuid = uuid);
  ERR_CHECK(data.len <= max, ERR_BLE_TOO_LONG, .uuid = uuid, .len = (uint16_t)data.len, .max = (uint16_t)max);
  return sys_ble_send(uuid, data, (cmd_in_t){0}, CMD_SEND_NOWAIT, 0);
}

bool sys_ble_channel_poll(uint8_t id, uint32_t* seq, uint8_t* buf, size_t max_len, size_t* out_len) {
  U_MUTEX_GUARD(g_ble_channels_lock);
  const channel_t* c = find(id);
  if (c == NULL || c->seq == 0 || c->seq == *seq) {
    return false;
  }
  *out_len = c->len < max_len ? c->len : max_len;
  memcpy(buf, c->data, *out_len);
  *seq = c->seq;
  return true;
}
