/**
 * @file sys_watch_router.c
 * @brief The watch router handlers: exposes OP_ADD, OP_REMOVE and OP_LIST over sys_watch_internal.h.
 */

#include "sys_watch_router.h"

#include "kconfig/sys_watch.h"
#include "router_queue.h"
#include "sys_watch_internal.h"

_Static_assert(1u + CONFIG_SYS_WATCH_MAX * sizeof(sys_watch_info_t) <= CMD_DATA_MAX, "LIST must fit one answer");

ROUTER_WRITE_TAIL(WATCH, OP_ADD) {
  uint8_t peer;
  ERR_TRY(router_origin_peer(&peer));
  return sys_watch_add(args, (cmd_in_t){tail, tail_len}, peer);
}

ROUTER_WRITE(WATCH, OP_REMOVE) {
  return sys_watch_remove(router_origin_or(CMD_SRC_NONE), args->id);  // no watch is owned by NONE
}

ROUTER_READ(WATCH, OP_LIST) {
  sys_watch_info_t list[CONFIG_SYS_WATCH_MAX];
  const uint8_t count = sys_watch_list(list);
  ERR_TRY(cmd_append(out, &count, sizeof(count)));
  return cmd_append(out, list, (uint32_t)count * sizeof(list[0]));
}

/** @brief The ops of this module and their access sides (R: read, W: write), as the table declares them. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_W(WATCH, OP_ADD),
    ROUTER_ENTRY_W(WATCH, OP_REMOVE),
    ROUTER_ENTRY_R(WATCH, OP_LIST),
};

ROUTER_MODULE(sys_watch_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_WATCH, sys_watch_router)
