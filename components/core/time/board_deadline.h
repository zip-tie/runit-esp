/**
 * @file board_deadline.h
 * @brief A moment to wait for (time.md): a timeout, the next try, the end of a grace time. One place that compares tick
 * counts across their wrap. Header-only.
 *
 * A zeroed board_deadline_t is not armed. It has no lock: who shares one between tasks guards it. Not for the chip
 * drivers: it needs FreeRTOS and utils, which they may not depend on.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "utils.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The furthest a deadline can be, in ticks: half the tick count's range. */
#define BOARD_DEADLINE_MAX_TICKS ((TickType_t)INT32_MAX)

/** @brief A moment on the tick count, or none. */
typedef struct {
  TickType_t at;  /**< The tick it is due at */
  bool armed;     /**< There is one */
} board_deadline_t;

/**
 * @brief The ticks from `now` to `at`, right across the tick count's wrap.
 * @param[in] at  A tick at most BOARD_DEADLINE_MAX_TICKS from `now`, before or after it
 * @param[in] now The tick count
 * @return The ticks left, 0 when `at` has come
 */
static inline TickType_t board_ticks_left(TickType_t at, TickType_t now) {
  const TickType_t left = at - now;
  return (int32_t)left > 0 ? left : 0;
}

/**
 * @brief Sets the deadline `ms` from now, whatever it was before.
 * @param[out] d  The deadline
 * @param[in]  ms Milliseconds, rounded up to ticks; 0: due at once; over BOARD_DEADLINE_MAX_TICKS counts as that
 */
static inline void board_deadline_arm(board_deadline_t* d, uint32_t ms) {
  const TickType_t ticks = MSEC(ms);
  d->at = xTaskGetTickCount() + (ticks < BOARD_DEADLINE_MAX_TICKS ? ticks : BOARD_DEADLINE_MAX_TICKS);
  d->armed = true;
}

/**
 * @brief Drops the deadline: it is never due.
 * @param[out] d The deadline
 */
static inline void board_deadline_cancel(board_deadline_t* d) {
  d->armed = false;
}

/**
 * @brief The ticks left, as a FreeRTOS wait takes them.
 * @param[in] d The deadline
 * @return 0 when it is due, portMAX_DELAY when it is not armed
 */
static inline TickType_t board_deadline_left(const board_deadline_t* d) {
  return d->armed ? board_ticks_left(d->at, xTaskGetTickCount()) : portMAX_DELAY;
}

/**
 * @brief Whether the deadline has come. It is so for BOARD_DEADLINE_MAX_TICKS only: one that may stay armed for longer
 * is taken (board_deadline_take).
 * @param[in] d The deadline
 * @return true once due; false when it is not armed
 */
static inline bool board_deadline_due(const board_deadline_t* d) {
  return board_deadline_left(d) == 0;
}

/**
 * @brief Takes a due deadline: it is dropped, so it is told once.
 * @param[in,out] d The deadline
 * @return true when it was due
 */
static inline bool board_deadline_take(board_deadline_t* d) {
  const bool due = board_deadline_due(d);
  if (due) {  // written only then: a cancel from another task meanwhile is not undone
    d->armed = false;
  }
  return due;
}

#ifdef __cplusplus
}
#endif
