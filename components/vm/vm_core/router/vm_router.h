/**
 * @file vm_router.h
 * @brief Remote interface of the VM (MODULE_ID_VM): build, run and watch a program over the router.
 *
 * Every record layout is a packed struct of vm_wire.h. The same ops carry the program to the board and the board's
 * values back: the telemetry, PUSHes out of the port of MODULE_ID_VM, is `[VM_OP_DATA][n]{records}` for values and
 * `[VM_OP_ADD_OBJECTS][n]{records}` for the heap objects the app never uploaded (vm_sub.c), so the app parses both
 * directions with one decoder.
 *
 * Ops never renumber. A failing load op (OPEN to ADD_BLOCK, and the first start) discards the whole program (fail
 * closed, vm_core.md), so the upload restarts at OPEN.
 */
#pragma once

#include "router_table.h"
#include "vm_id.h"
#include "vm_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The table, once: X(P, OP_NAME, op code, key_t, value_t, flags) (cmd_table.h).
 * Sides: every op but STATUS is a write of its value_t. ADD_OBJECTS, DATA, ADD_ACCESSORS and SUBSCRIBE are batches:
 * vm_wire_count_t, then n records, each its struct and its bytes (a name, data, index steps); ADD_BLOCK is
 * vm_wire_block_t, then its pins and its own data; PATCH_BLOCK is vm_wire_patch_t, then the new bytes and their mask.
 * STATUS is a read (answer vm_wire_status_t).
 */
#define VM_OPERATIONS(X, P)                                          X(P, OP_RESET,         0x01, cmd_none_t, cmd_none_t,       0)   X(P, OP_OPEN,          0x02, cmd_none_t, vm_wire_open_t,   0)   X(P, OP_ADD_OBJECTS,   0x03, cmd_none_t, vm_wire_count_t,  0)   X(P, OP_DATA,          0x04, cmd_none_t, vm_wire_count_t,  0)   X(P, OP_ADD_ACCESSORS, 0x05, cmd_none_t, vm_wire_count_t,  0)   X(P, OP_ADD_BLOCK,     0x06, cmd_none_t, vm_wire_block_t,  0)   X(P, OP_SUBSCRIBE,     0x07, cmd_none_t, vm_wire_count_t,  0)   X(P, OP_EXEC,          0x08, cmd_none_t, vm_wire_exec_t,   0)   X(P, OP_SPEED,         0x09, cmd_none_t, vm_wire_speed_t,  0)   X(P, OP_STATUS,        0x0A, cmd_none_t, vm_wire_status_t, 0)   X(P, OP_PATCH_BLOCK,   0x0B, cmd_none_t, vm_wire_patch_t,  0)

CMD_TABLE_DECLARE(VM)

ROUTER_MODULE_DECLARE(vm_router);

/* The VM starts by itself before app_main (vm_router.c): the event subscriptions (the program's events, the board's
 * SAFE), telemetry, the supervisor task (stopped until a program starts it). At SAFE the VM stops (a device fault,
 * reason FAULT, also latches: `EXEC` ACK_FAULT clears it). Its retained values come from the store: vm_retain_init
 * (vm_retain.h), at boot after nvs_store_init. */

#ifdef __cplusplus
}
#endif
