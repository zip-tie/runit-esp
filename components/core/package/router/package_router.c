/**
 * @file package_router.c
 * @brief The commands of packages (package_router.h) on package_store.h.
 */
#include "package_router.h"

ROUTER_READ_OUT(PACKAGE, OP_LIST) {
  const uint8_t slots = package_store_slots();
  ERR_TRY(cmd_append(out, &slots, sizeof(slots)));
  for (uint8_t slot = args->from; slot < slots && out->cap - out->len >= sizeof(package_slot_t); slot++) {
    const package_slot_t row = package_store_slot(slot);
    ERR_TRY(cmd_append(out, &row, sizeof(row)));
  }
  return NULL;
}

ROUTER_WRITE(PACKAGE, OP_BEGIN) {
  return package_store_begin(args->slot);
}

ROUTER_WRITE_TAIL(PACKAGE, OP_WRITE) {
  return package_store_write(args->slot, args->offset, tail, tail_len);
}

ROUTER_WRITE(PACKAGE, OP_END) {
  return package_store_end(args->slot);
}

ROUTER_WRITE(PACKAGE, OP_REMOVE) {
  return package_store_remove(args->slot);
}

/** @brief The ops of this module and their access sides, as the table declares them. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_R(PACKAGE, OP_LIST), ROUTER_ENTRY_W(PACKAGE, OP_BEGIN),  ROUTER_ENTRY_W(PACKAGE, OP_WRITE),
    ROUTER_ENTRY_W(PACKAGE, OP_END),  ROUTER_ENTRY_W(PACKAGE, OP_REMOVE),
};

ROUTER_MODULE(package_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_PACKAGE, package_router)
