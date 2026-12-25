/**
 * @file sys_ble_channel.h
 * @brief Channels: a raw characteristic as a way for whole messages (sys_ble.md). A message out is one notification and a
 * message in is one write, so nothing marks where one ends. The last message in is kept for a reader that polls. A
 * channel goes by the ID its opener gives it: provider_ble opens one for each raw characteristic, with the provider's.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cmd.h"
#include "errors.h"
#include "sys_ble_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The most bytes of a message: the longest value of an attribute, whatever the MTU. */
#define SYS_BLE_CHANNEL_MAX 512u

/**
 * @brief Opens a channel on a characteristic, with no message in it yet.
 * @param id   Its ID, not open yet
 * @param uuid The characteristic: not framed, with a TX buffer
 * @return NULL, or ERR_FULL (CONFIG_SYS_BLE_CHANNELS_MAX).
 */
MUST_USE err_h sys_ble_channel_open(uint8_t id, uint16_t uuid);

/**
 * @brief Closes a channel; one that is not open: nothing. Its sys_ble_channel_rx is not called any more.
 * @param id The channel
 */
void sys_ble_channel_close(uint8_t id);

/**
 * @brief Keeps a message the peer wrote, in place of the last one. From the characteristic's hook.
 * @param id   The channel
 * @param data The message
 * @param len  Its length; what is over SYS_BLE_CHANNEL_MAX is cut
 */
void sys_ble_channel_rx(uint8_t id, const uint8_t* data, uint32_t len);

/**
 * @brief Queues a message for the client as one notification; never waits.
 * @param id   The channel
 * @param data The message, 1.. the MTU less 3 bytes
 * @return NULL, ERR_BLE_CHANNEL (not open), ERR_BLE_NO_CLIENT (no client listens on it), ERR_BLE_TOO_LONG (over the MTU
 *         agreed with the client), ERR_BLE_TX_FULL.
 */
MUST_USE err_h sys_ble_channel_send(uint8_t id, cmd_in_t data);

/**
 * @brief Reads the last message in, when it is newer than the one the reader has.
 * @param id           The channel
 * @param[in,out] seq  The number of the reader's last message, 0 = none; set to the one read
 * @param[out] buf     Takes the message
 * @param      max_len Size of `buf`
 * @param[out] out_len The bytes copied
 * @return true when there was a newer one; false too for a channel that is not open.
 */
bool sys_ble_channel_poll(uint8_t id, uint32_t* seq, uint8_t* buf, size_t max_len, size_t* out_len);

#ifdef __cplusplus
}
#endif
