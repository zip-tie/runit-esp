/**
 * @file link_txq.h
 * @brief The transmit queue of a link (link_txq.md): any task queues a frame with its CMD_SEND_* flags (cmd_types.h),
 * and the link's one writer takes them out, the urgent ones first. The flags mean the same on every link that uses it.
 *
 * The queue copies bytes and knows no format: the CRC, COBS, fragments or packets of a link are its writer's, made from
 * the frame it took. What it is built on stays in link_txq.c: no RTOS type is in this header, and times are in ms.
 *
 * Tasks only, not an ISR. A push that may wait is not made under a lock the writer needs.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cmd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The bytes `count` frames of `len` bytes take in a lane: each is rounded up to 4 and has a header of 8.
 *
 * A lane takes frames up to half of its size (link_txq_max_len), so the least size for frames of `len` bytes is
 * LINK_TXQ_BYTES(2, len).
 */
#define LINK_TXQ_BYTES(count, len) ((uint32_t)(count) * ((((uint32_t)(len) + 3u) & ~3u) + 8u))

/** @brief link_txq_take: sleep until a frame comes or the owner wakes the writer. */
#define LINK_TXQ_FOREVER UINT32_MAX

/** @brief A transmit queue (link_txq_create). */
typedef struct link_txq* link_txq_h;

/** @brief A frame the writer has taken: its bytes stay in the queue, and keep their room, until link_txq_done(). */
typedef struct {
  uint8_t* data; /**< The frame, 4-byte aligned; the writer may change it */
  uint32_t len;  /**< Its bytes */
  uint8_t lane;  /**< The queue's own */
} link_txq_item_t;

/**
 * @brief Makes an empty queue on the heap: its lanes' bytes in PSRAM, the rest in internal RAM.
 * @param[in] bytes        Size of the normal lane, at least LINK_TXQ_BYTES(2, longest frame); rounded up to 4
 * @param[in] urgent_bytes Size of the urgent lane, likewise; 0: none, an urgent frame goes in turn with the others
 * @return The queue, or NULL when the heap has no room.
 */
link_txq_h link_txq_create(uint32_t bytes, uint32_t urgent_bytes);

/**
 * @brief Frees a queue. Nobody pushes, takes or holds a frame any more.
 * @param[in] q The queue; NULL does nothing
 */
void link_txq_free(link_txq_h q);

/**
 * @brief The longest frame a lane takes: a longer one is refused however long it waits.
 * @param[in] q     The queue
 * @param[in] flags The frame's CMD_SEND_*: they choose the lane
 * @return Bytes, `head` and `body` together.
 */
uint32_t link_txq_max_len(link_txq_h q, uint8_t flags);

/**
 * @brief Queues one frame, copied from two parts, and wakes the writer.
 * @param[in] q       The queue
 * @param[in] head    The frame's first bytes, at least one
 * @param[in] body    The bytes after them (a CRC after the frame, a payload after its topic); {0}: none
 * @param[in] flags   CMD_SEND_URGENT: the urgent lane. CMD_SEND_SPARE: refused at once when it would take its lane past
 *                    half (two such pushes at the same time may pass it by one frame). CMD_SEND_NOWAIT: `wait_ms` is 0
 * @param[in] wait_ms How long to wait for room
 * @return false: not queued (no room in time, refused as SPARE, or longer than link_txq_max_len()).
 */
bool link_txq_push(link_txq_h q, cmd_in_t head, cmd_in_t body, uint8_t flags, uint32_t wait_ms);

/**
 * @brief The writer's: takes the next frame, the urgent ones first. Give it back with link_txq_done().
 *
 * The sleep may end early with nothing: after link_txq_wake(), or for a push whose frame is taken already. The writer
 * is a loop and calls again.
 * @param[in]  q       The queue
 * @param[out] item    The frame; written only when one is taken
 * @param[in]  wait_ms How long to sleep when nothing is queued: 0 not at all, LINK_TXQ_FOREVER without an end
 * @return false: nothing queued.
 */
bool link_txq_take(link_txq_h q, link_txq_item_t* item, uint32_t wait_ms);

/**
 * @brief The writer's: gives a taken frame back, once; its room is free for the senders.
 * @param[in] q    The queue it was taken from
 * @param[in] item The frame
 */
void link_txq_done(link_txq_h q, const link_txq_item_t* item);

/**
 * @brief Ends the writer's sleep without a frame, or its next one when it is awake: for an owner that stops its writer.
 * @param[in] q The queue
 */
void link_txq_wake(link_txq_h q);

/**
 * @brief Drops every frame queued, not one the writer holds. Any task.
 * @param[in] q The queue
 */
void link_txq_clear(link_txq_h q);

#ifdef __cplusplus
}
#endif
