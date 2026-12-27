/**
 * @file sys_update_router.c
 * @brief The commands of the firmware update (sys_update_router.h).
 */
#include "sys_update_router.h"

ROUTER_GETTER(UPDATE, OP_INFO, sys_update_info)

ROUTER_WRITE(UPDATE, OP_BEGIN) {
  return sys_update_begin(args->size, args->packed);
}

ROUTER_WRITE_TAIL(UPDATE, OP_WRITE) {
  return sys_update_write(args->offset, tail, tail_len);
}

ROUTER_WRITE(UPDATE, OP_END) {
  return sys_update_end();
}

ROUTER_WRITE(UPDATE, OP_ABORT) {
  return sys_update_abort();
}

ROUTER_WRITE(UPDATE, OP_CONFIRM) {
  return sys_update_confirm();
}

/** @brief The ops of this module and their access sides, as the table declares them. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_R(UPDATE, OP_INFO), ROUTER_ENTRY_W(UPDATE, OP_BEGIN), ROUTER_ENTRY_W(UPDATE, OP_WRITE),
    ROUTER_ENTRY_W(UPDATE, OP_END),  ROUTER_ENTRY_W(UPDATE, OP_ABORT), ROUTER_ENTRY_W(UPDATE, OP_CONFIRM),
};

ROUTER_MODULE(sys_update_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_UPDATE, sys_update_router)
