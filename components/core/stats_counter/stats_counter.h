/**
 * @file stats_counter.h
 * @brief Counters of things that happen where nothing can be reported (stats_counter.md): items a full queue lost,
 * faults seen in an ISR. Any task or ISR counts. The counter's module takes what is new and reports it; a registered
 * counter is also read by its code, with all the others, in one command (stats_counter_router.h).
 *
 * A zeroed stats_counter_t is ready to use. Counting needs neither a lock nor FreeRTOS.
 */

#pragma once

#include <stdint.h>

#include "linker_set.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A count, and how much of it the module has taken. */
typedef struct {
  uint32_t count;  /**< All that was counted since the start, wraps: atomics only */
  uint32_t taken;  /**< The count at the last take: the taker's own */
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
 * @brief Takes what was counted since the last take: each one is told once. For one taker at a time.
 * @param[in,out] c The counter
 * @return How many are new, 0 for none; right across the wrap of the count
 */
static inline uint32_t stats_counter_take(stats_counter_t* c) {
  const uint32_t fresh = __atomic_load_n(&c->count, __ATOMIC_RELAXED) - c->taken;
  c->taken += fresh;
  return fresh;
}

/* ----------------------------------------------------------------------------
 * The registered counters
 * ------------------------------------------------------------------------- */

/** @brief A counter's code: its module's number (MODULE_ID_*) and its own within the module, 1..0xFFFF. Wire format. */
#define STATS_CODE(module, n) (((uint32_t)(module) << 16) | (uint16_t)(n))

/** @brief One registered counter (STATS_COUNTER_REGISTER). */
typedef struct {
  uint32_t code;                   /**< STATS_CODE(module, n) */
  const stats_counter_t* counter;  /**< The module's counter */
} stats_counter_entry_t;

/**
 * @brief Registers a counter of a module: the enumerator `name` (STATS_<NAME>) is its code, and an entry goes into the
 * linker set `stats_counters` (linker_set.h), const, in flash; nothing runs before app_main and no list names it. In the
 * module's source, in one line with the name a user sees: the descriptor generator reads it from there
 * (tools/descriptors/generate_enums.py, the group stats_counter). Never renumber a counter.
 * @param name    STATS_<NAME>
 * @param module  The module's MODULE_ID_<NAME>
 * @param n       The counter's number in the module, 1..0xFFFF, a literal
 * @param counter The stats_counter_t, static: a variable, a field, an element
 * @usage STATS_COUNTER_REGISTER(STATS_REMOTE_LOST, MODULE_ID_REMOTE, 1, s_lost)  //@alias Lost frames
 */
#define STATS_COUNTER_REGISTER(name, module, n, counter)                                 \
  enum { name = STATS_CODE(module, n) };                                                 \
  _Static_assert((n) >= 1 && (n) <= 0xFFFF, #name ": the number is not 1..0xFFFF");      \
  LINKER_SET_ITEM(stats_counters) static const stats_counter_entry_t stats__##name = {name, &(counter)};

/** @brief A counter as it is read (wire format). */
typedef struct __attribute__((packed)) {
  uint32_t code;   /**< STATS_CODE(module, n) */
  uint32_t count;  /**< All that was counted since the board started; wraps */
} stats_counter_row_t;

/**
 * @brief Reads every registered counter, in no given order. It takes nothing: the modules' reports stay as they are.
 * @param[out] rows The counters, unaligned is fine
 * @param[in]  max  Room for that many
 * @return How many are registered; only `max` of them are written when there are more
 */
uint32_t stats_counter_list(stats_counter_row_t* rows, uint32_t max);

#ifdef __cplusplus
}
#endif
