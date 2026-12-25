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
 *  SEND, by its mode:
 *    - VM_SEND_ON_RUN: once per rising edge of its enable. A pulse from EDGE, PERIODIC or ON_EVENT sends one message; a
 *      block with no enable sources sends once when the program starts. A message that can't go now is lost.
 *    - VM_SEND_ON_CHANGE: while enabled, VALUE goes at once when the enable turns on, then each time its message is not the
 *      one sent last, at most every `gap_ms` of program time: changes in between go as one, the newest. A message that
 *      can't go now is tried again after `gap_ms`, with the value of then. One that can never go (too long) is an
 *      error of the block once, and waits for the next change.
 *  ENO is on for the pass the message went. VALUE may be:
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

/** @brief When a SEND block sends (its state's `mode`). Wire format: never renumber. */
typedef enum vm_send_mode_e {
  VM_SEND_ON_RUN    = 0, /**< On each rising enable */
  VM_SEND_ON_CHANGE = 1, /**< While enabled, each time the message is another one */
} vm_send_mode_e;

/** @brief The state of a SEND block. The app writes the channel, the mode and the gap; the rest is the block's own. */
typedef struct __attribute__((aligned(4))) {
  uint8_t channel;   /**< The channel, never 0 */
  uint8_t flags;     /**< The enable of the last pass, and whether a message is due */
  uint8_t mode;      /**< vm_send_mode_e */
  uint8_t _pad;
  uint32_t gap_ms;   /**< ON_CHANGE: the least time between two messages, 0 = every pass */
  uint32_t from;     /**< ON_CHANGE: the window the value was last looked at (vm_obj_changed_since) */
  uint32_t seen;     /**< ON_CHANGE: where the value was then: a wire with an index may pick another one */
  uint32_t sum;      /**< ON_CHANGE: the checksum of the message that went, or was refused, last */
  uint32_t last_ms;  /**< ON_CHANGE: the program time of the last try to send */
} vm_message_send_data_t;

_Static_assert(sizeof(vm_message_send_data_t) == 24, "vm_message_send_data_t must be 24 bytes");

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

/** @brief Load-time check of a SEND block: a channel is set, the mode is known. */
bool vm_message_send_verify(vm_block_h b);

/** @brief Load-time check of a RECV block: a channel is set. */
bool vm_message_recv_verify(vm_block_h b);

/** @brief The pass of a SEND block. */
void vm_message_send(vm_block_h b, vm_message_send_f send);

/** @brief The pass of a RECV block. */
void vm_message_recv(vm_block_h b, vm_message_poll_f poll);
