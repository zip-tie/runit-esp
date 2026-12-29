/**
 * @file sys_ble_router.c
 * @brief The BLE router handlers: exposes STATUS, LIST, SCAN and SCAN_RESULTS over sys_ble_internal.h.
 */

#include "sys_ble_router.h"

#include "sys_ble_internal.h"

ROUTER_GETTER(BLE, OP_STATUS, sys_ble_status)

ROUTER_READ_OUT(BLE, OP_LIST) {
  return sys_ble_list(out);
}

ROUTER_WRITE(BLE, OP_SCAN) {
  return sys_ble_scan_start(args->duration_ms);
}

ROUTER_READ_OUT(BLE, OP_SCAN_RESULTS) {
  return sys_ble_scan_read(out);
}

/** @brief The ops of this module and their access sides (R: read, W: write), as the table declares them. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_R(BLE, OP_STATUS),
    ROUTER_ENTRY_R(BLE, OP_LIST),
    ROUTER_ENTRY_W(BLE, OP_SCAN),
    ROUTER_ENTRY_R(BLE, OP_SCAN_RESULTS),
};

ROUTER_MODULE(sys_ble_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_BLE, sys_ble_router)
