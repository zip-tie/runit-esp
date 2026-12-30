/**
 * @file link_txq.c
 * @brief The transmit queue of a link (link_txq.h) on ESP-IDF's no-split ring buffers, one per lane, and a semaphore
 * the writer sleeps on: it waits for two rings at once.
 */

#include "link_txq.h"

#include "board_mem.h"
#include "utils.h"

#define LANE_NORMAL 0u
#define LANE_URGENT 1u
#define LANES       2u

/** @brief A queue. In internal RAM: it holds FreeRTOS objects. The lanes' bytes are in PSRAM: only tasks touch them. */
struct link_txq {
  RingbufHandle_t rb[LANES];        /**< The lanes; no urgent one: NULL */
  uint32_t cap[LANES];              /**< Their sizes in bytes */
  uint8_t* bytes[LANES];            /**< Their bytes */
  StaticRingbuffer_t rb_mem[LANES]; /**< Their control data */
  SemaphoreHandle_t wake;           /**< Given by every push and by link_txq_wake() */
  StaticSemaphore_t wake_mem;       /**< Its memory */
};

/**
 * @brief The lane a frame goes to.
 * @param q     The queue
 * @param flags The frame's CMD_SEND_*
 * @return LANE_URGENT for an urgent frame when the queue has that lane, else LANE_NORMAL
 */
static uint32_t lane_of(link_txq_h q, cmd_send_flag_e flags) {
  return (flags & CMD_SEND_URGENT) && q->rb[LANE_URGENT] != NULL ? LANE_URGENT : LANE_NORMAL;
}

/**
 * @brief Bytes in use in a ring: the frames queued, the one the writer holds, and what a wrap left unused at the end.
 * xRingbufferGetCurFreeSize() alone does not tell: it is the longest frame that fits, at most half of the ring.
 * @param rb  The ring
 * @param cap Its size in bytes
 * @return The bytes in use
 */
static uint32_t ring_used(RingbufHandle_t rb, uint32_t cap) {
  UBaseType_t free_at = 0;
  UBaseType_t next_at = 0;
  vRingbufferGetInfo(rb, &free_at, NULL, NULL, &next_at, NULL);
  if (next_at == free_at) {  // empty or full
    return xRingbufferGetCurFreeSize(rb) == 0 ? cap : 0;
  }
  return next_at > free_at ? (uint32_t)(next_at - free_at) : cap - (uint32_t)(free_at - next_at);
}

/**
 * @brief Takes the next frame without waiting, from the urgent lane first.
 * @param[in]  q    The queue
 * @param[out] item The frame; written only when one is taken
 * @return false: nothing queued
 */
static bool take_now(link_txq_h q, link_txq_item_t* item) {
  for (uint32_t lane = LANES; lane-- > 0;) {
    size_t len = 0;
    uint8_t* data = q->rb[lane] != NULL ? xRingbufferReceive(q->rb[lane], &len, NO_WAIT) : NULL;
    if (data != NULL) {
      *item = (link_txq_item_t){.data = data, .len = (uint32_t)len, .lane = (uint8_t)lane};
      return true;
    }
  }
  return false;
}

link_txq_h link_txq_create(uint32_t bytes, uint32_t urgent_bytes) {
  link_txq_h q = board_mem_calloc(sizeof(*q), BOARD_MEM_INTERNAL);
  if (q == NULL) {
    return NULL;
  }
  q->wake = xSemaphoreCreateBinaryStatic(&q->wake_mem);
  q->cap[LANE_NORMAL] = (bytes + 3u) & ~3u;
  q->cap[LANE_URGENT] = (urgent_bytes + 3u) & ~3u;
  for (uint32_t lane = 0; lane < LANES; lane++) {
    if (q->cap[lane] == 0) {
      continue;
    }
    q->bytes[lane] = board_mem_alloc(q->cap[lane], BOARD_MEM_SPIRAM);
    if (q->bytes[lane] == NULL) {
      link_txq_free(q);
      return NULL;
    }
    q->rb[lane] = xRingbufferCreateStatic(q->cap[lane], RINGBUF_TYPE_NOSPLIT, q->bytes[lane], &q->rb_mem[lane]);
  }
  return q;
}

void link_txq_free(link_txq_h q) {
  if (q == NULL) {
    return;
  }
  for (uint32_t lane = 0; lane < LANES; lane++) {
    if (q->rb[lane] != NULL) {
      vRingbufferDelete(q->rb[lane]);
    }
    board_mem_free(q->bytes[lane]);
  }
  vSemaphoreDelete(q->wake);
  board_mem_free(q);
}

uint32_t link_txq_max_len(link_txq_h q, cmd_send_flag_e flags) {
  return (uint32_t)xRingbufferGetMaxItemSize(q->rb[lane_of(q, flags)]);
}

bool link_txq_push(link_txq_h q, const cmd_in_t* parts, uint32_t count, cmd_send_flag_e flags, uint32_t wait_ms) {
  const uint32_t lane = lane_of(q, flags);
  RingbufHandle_t rb = q->rb[lane];
  uint32_t len = 0;
  for (uint32_t i = 0; i < count; i++) {
    len += parts[i].len;
  }
  if ((flags & CMD_SEND_SPARE) && ring_used(rb, q->cap[lane]) + LINK_TXQ_BYTES(1, len) > q->cap[lane] / 2u) {
    return false;
  }
  // Acquire and complete, not xRingbufferSend(): that one copies the frame with interrupts off.
  void* item = NULL;
  if (xRingbufferSendAcquire(rb, &item, len, (flags & CMD_SEND_NOWAIT) ? NO_WAIT : MSEC(wait_ms)) != pdTRUE) {
    return false;
  }
  uint8_t* at = item;
  for (uint32_t i = 0; i < count; i++) {
    if (parts[i].len > 0) {
      memcpy(at, parts[i].data, parts[i].len);
      at += parts[i].len;
    }
  }
  (void)xRingbufferSendComplete(rb, item);
  link_txq_wake(q);
  return true;
}

bool link_txq_take(link_txq_h q, link_txq_item_t* item, uint32_t wait_ms) {
  if (take_now(q, item)) {
    return true;
  }
  if (wait_ms == 0) {
    return false;
  }
  // A push or a wake after the look above has left the semaphore given: this returns at once.
  (void)xSemaphoreTake(q->wake, wait_ms == LINK_TXQ_FOREVER ? portMAX_DELAY : MSEC(wait_ms));
  return take_now(q, item);
}

void link_txq_done(link_txq_h q, const link_txq_item_t* item) {
  vRingbufferReturnItem(q->rb[item->lane], item->data);
}

void link_txq_wake(link_txq_h q) {
  (void)xSemaphoreGive(q->wake);
}

void link_txq_clear(link_txq_h q) {
  for (uint32_t lane = 0; lane < LANES; lane++) {
    u_ringbuf_clear(q->rb[lane]);
  }
}
