/**
 * @file stats_counter.c
 * @brief The registered counters: the linker set stats_counters, walked for a reader of them all.
 */
#include "stats_counter.h"

LINKER_SET_DEFINE(stats_counters, stats_counter_entry_t);

uint32_t stats_counter_list(stats_counter_row_t* rows, uint32_t max) {
  uint32_t n = 0;
  LINKER_SET_FOREACH(stats_counters, stats_counter_entry_t, it) {
    if (n < max) {
      rows[n] = (stats_counter_row_t){
          .code = it->code,
          .count = __atomic_load_n(&it->counter->count, __ATOMIC_RELAXED),
      };
    }
    n++;
  }
  return n;
}
