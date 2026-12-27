/**
 * @file vm_block_power_supply.c
 * @brief The POWER_SUPPLY device block (VM_BLK_POWER_SUPPLY): a power mux that selects one of two sources.
 */
#include "vm_block_device.h"

/*
 *             ---------------
 *  ->EN       |             | ->ENO
 *  (->SOURCE) | POWER_SUPPLY| ->RESULT
 *             ---------------
 *
 *  VM_BLK_POWER_SUPPLY -- the POWER_SUPPLY contract (sys_power_contract.md): a power mux, two switched sources into one load.
 *  At most one source is on; a change switches the old one off first and the new one on after the device's delay.
 *  The operation is in the state (`op`, CONTRACT_SUPPLY_OP_*). The engine, the kinds of operation, the idle operation and
 *  ENO are in vm_block_device.h.
 *
 *  Operation (op)        Input                              Result            Kind
 *  SELECT                source: 0 off, 1 A, 2 B            -                 CHANGE
 *  GET_SOURCE            -                                  u8 source on      READ
 *
 *  Idle: `idle_op` SELECT with `idle_k[0]` 0 switches the load off when the block is not enabled.
 */

#include "sys_power_supply_contract.h"

_Static_assert(sizeof(CONTRACT_SUPPLY_value_OP_SOURCE_t) == 1,
               "the POWER_SUPPLY SOURCE argument struct changed: update the table");

/** @brief The POWER_SUPPLY operations the block runs: SOURCE select (CHANGE) and the SOURCE read (READ). */
static const vm_dev_op_t k_ops[] = {
    VM_DEV_OP(CONTRACT_SUPPLY_OP_SOURCE, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 1, VM_DEV_F_U8),
    {.op = CONTRACT_SUPPLY_OP_SOURCE, .act = VM_DEV_ACT_READ, .rtype = VM_DEV_R_U8, .nfield = 0},
};

VM_DEVICE_BLOCK_DEFINE(VM_BLK_POWER_SUPPLY, 36, k_ops, 0);  // POWER_SUPPLY contract: a power mux
