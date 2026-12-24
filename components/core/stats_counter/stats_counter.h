/**
 * @file stats_counter.h
 * @brief A counter of things that happen where nothing can be reported (stats_counter.md): items a full queue lost,
 * faults seen in an ISR. Any task or ISR counts, one reader takes what is new and tells it. Header-only.
 *
 * A zeroed stats_counter_t is ready to use. It needs neither a lock nor FreeRTOS.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A count, and how much of it the reader has taken. */
typedef struct {
  uint32_t count;  /**< All that was counted, wraps: atomics only */
  uint32_t taken;  /**< The count at the last take: the reader's own */
} stats_counter_t;

/**
 * @brief Counts `n` more. From any task or ISR, of either core.
 * @param[in,out] c The counter
 * @param[in]     n How many
 */
static inline void stats_counter_add(stats_counter_t* c, uint32_t n) {
  (void)__atomic_fetch_add(&c->count, n, __ATOMIC_RELAXED);
}

/**
 * @brief Takes what was counted since the last take: each one is told once. For one reader at a time.
 * @param[in,out] c The counter
 * @return How many are new, 0 for none; right across the wrap of the count
 */
static inline uint32_t stats_counter_take(stats_counter_t* c) {
  const uint32_t fresh = __atomic_load_n(&c->count, __ATOMIC_RELAXED) - c->taken;
  c->taken += fresh;
  return fresh;
}

#ifdef __cplusplus
}
#endif
