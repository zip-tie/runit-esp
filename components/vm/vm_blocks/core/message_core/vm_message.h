/**
 * @file vm_message.h
 * @brief The blocks that send and receive messages (MQTT, Bluetooth): what they share, everything but the way the message goes.
 *
 *           ----------                    ----------
 *  ->EN     |  SEND  | ->ENO     ->EN     |  RECV  | ->ENO
 *  ->VALUE  |        |                    |        | ->MESSAGE
 *           ----------                    ----------
 *
 *  A channel is a provider of the board, by its ID.
 *
 *  SEND, once per rising edge of its enable: a pulse from EDGE, PERIODIC or ON_EVENT sends one message; a block with no
 *  enable sources sends once when the program starts. ENO is on for the pass the message went. VALUE may be:
 *    - a folder / pointer object (VM_OBJ_PTR) or an array of scalars: compact JSON (vm_obj_to_json),
 *    - a text (VM_OBJ_STR): its UTF-8 bytes up to the first NUL,
 *    - one scalar (float / i32 / u32 / u8 / bool): compact ASCII text.
 *
 *  RECV, every enabled pass: when a message newer than the block's last one is there, it goes to MESSAGE and ENO is on for
 *  one pass. Several blocks may read one channel, each with its own place. MESSAGE may be:
 *    - a pointer cell (VM_OBJ_PTR: the block's own output or a Reference variable): the JSON as a dynamic object tree
 *      (vm_obj_from_json), linked into slot 0; the tree before it is freed,
 *    - a text (VM_OBJ_STR): the raw bytes, NUL-padded to the object's size,
 *    - a number or boolean: "true"/"on"/"false"/"off", a whole number (exact) or a decimal one. Any other text is an
 *      error: the variable stays, and ENO is not on.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vm_block.h"

/** @brief The most bytes of a message. A way may take less. */
#define VM_MESSAGE_MAX 512u

/** @brief The state of a SEND block. */
typedef struct __attribute__((aligned(4))) {
  uint8_t channel;  /**< The channel, never 0 */
  uint8_t flags;    /**< The enable of the last pass */
  uint8_t _pad[2];
} vm_message_send_data_t;

_Static_assert(sizeof(vm_message_send_data_t) == 4, "vm_message_send_data_t must be 4 bytes");

/** @brief The state of a RECV block. */
typedef struct __attribute__((aligned(4))) {
  uint8_t channel;    /**< The channel, never 0 */
  uint8_t _pad[3];
  uint32_t last_seq;  /**< The number of the last message this block has seen, 0 = none */
} vm_message_recv_data_t;

_Static_assert(sizeof(vm_message_recv_data_t) == 8, "vm_message_recv_data_t must be 8 bytes");

/**
 * @brief A way out: queues one message, never waits.
 * @param[out] sent Whether it was taken. Not taken with no error: it can't go now (nobody is there, no room).
 * @return NULL, or why it can never go.
 */
typedef err_h (*vm_message_send_f)(uint8_t channel, const uint8_t* data, uint32_t len, bool* sent);

/** @brief A way in: the channel's last message when it is newer than `*seq` (sys_mqtt_link_poll_rx). */
typedef bool (*vm_message_poll_f)(uint8_t channel, uint32_t* seq, uint8_t* buf, size_t max_len, size_t* out_len);

/** @brief Load-time check of both: a channel is set. */
bool vm_message_verify(vm_block_h b);

/** @brief The pass of a SEND block. */
void vm_message_send(vm_block_h b, vm_message_send_f send);

/** @brief The pass of a RECV block. */
void vm_message_recv(vm_block_h b, vm_message_poll_f poll);
