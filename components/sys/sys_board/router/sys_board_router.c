/**
 * @file sys_board_router.c
 * @brief The board profile router handlers: exposes JSON_APPEND, JSON_ERASE, JSON_INFO and JSON_READ over
 * sys_board_internal.h.
 */

#include "sys_board_router.h"

#include "sys_board_internal.h"

ROUTER_WRITE_TAIL(BOARD, OP_JSON_APPEND) {
  return nvs_store_json_append(sys_board_json(), args->offset, tail, tail_len);
}

ROUTER_WRITE(BOARD, OP_JSON_ERASE) {
  return nvs_store_json_erase(sys_board_json());
}

ROUTER_READ(BOARD, OP_JSON_INFO) {
  *value = nvs_store_json_info(sys_board_json());
  return NULL;
}

ROUTER_READ_OUT(BOARD, OP_JSON_READ) {
  return nvs_store_json_get(sys_board_json(), args->chunk, out->data, out->cap, &out->len);
}

/** @brief The ops of this module and their access sides (R: read, W: write), as the table declares them. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_W(BOARD, OP_JSON_APPEND),
    ROUTER_ENTRY_W(BOARD, OP_JSON_ERASE),
    ROUTER_ENTRY_R(BOARD, OP_JSON_INFO),
    ROUTER_ENTRY_R(BOARD, OP_JSON_READ),
};

ROUTER_MODULE(sys_board_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_BOARD, sys_board_router)
