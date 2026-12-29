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

ROUTER_READ_OUT(WATCH, OP_LIST) {
  const uint8_t none = 0;
  ERR_TRY(cmd_append(out, &none, sizeof(none)));
  // Straight into the answer: a row is packed, so any place of it will do.
  sys_watch_info_t* rows = (sys_watch_info_t*)(out->data + out->len);
  const uint32_t max = (out->cap - out->len) / sizeof(rows[0]);
  const uint32_t count = sys_watch_list(rows, max);
  const uint32_t need = out->len + count * sizeof(rows[0]);
  ERR_CHECK(count <= max, ERR_CMD_OUT_FULL, .need = (uint16_t)need, .cap = (uint16_t)out->cap);
  out->data[0] = (uint8_t)count;
  out->len = need;
  return NULL;
}

/** @brief The ops of this module and their access sides (R: read, W: write), as the table declares them. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_W(WATCH, OP_ADD),
    ROUTER_ENTRY_W(WATCH, OP_REMOVE),
    ROUTER_ENTRY_R(WATCH, OP_LIST),
};

ROUTER_MODULE(sys_watch_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_WATCH, sys_watch_router)
