/**
 * @file stats_counter_router.h
 * @brief The counters' command: every registered counter of the board in one answer. Root key MODULE_ID_STATS (0x3B);
 * contract_stats.json names it. Packed, little-endian; never renumber. The router registers itself
 * (ROUTER_MODULE_REGISTER).
 */

#pragma once

#include "router_table.h"
#include "stats_counter.h"
#include "stats_counter_id.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The table, once: X(P, OP_NAME, op code, key_t, value_t, flags) (cmd_table.h).
 * LIST  R  -> u8 total, stats_counter_row_t per counter: `total` are registered, the rows are as many as one frame holds
 */
#define STATS_OPERATIONS(X, P) \
  X(P, OP_LIST, 0x01, cmd_none_t, stats_counter_row_t, 0)

CMD_TABLE_DECLARE(STATS)

/** @brief The counters' command, under the root key MODULE_ID_STATS. */
ROUTER_MODULE_DECLARE(stats_counter_router);

#ifdef __cplusplus
}
#endif
