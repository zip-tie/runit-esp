/**
 * @file stats_counter_router.c
 * @brief The counters' command (stats_counter_router.h): LIST, written straight into the answer.
 */
#include "stats_counter_router.h"

ROUTER_READ_OUT(STATS, OP_LIST) {
  ERR_CHECK(out->cap >= 1, ERR_CMD_OUT_FULL, .need = 1, .cap = (uint16_t)out->cap);
  const uint32_t room = (out->cap - 1u) / sizeof(stats_counter_row_t);
  const uint32_t total = stats_counter_list((stats_counter_row_t*)(void*)(out->data + 1), room);
  out->data[0] = (uint8_t)(total > UINT8_MAX ? UINT8_MAX : total);
  out->len = 1u + (total < room ? total : room) * sizeof(stats_counter_row_t);
  return NULL;
}

/** @brief The ops of this module and their access sides, as the table declares them. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_R(STATS, OP_LIST),
};

ROUTER_MODULE(stats_counter_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_STATS, stats_counter_router)
