/**
 * @file vm_block_power_vreg.c
 * @brief The POWER_VREG device block (VM_BLK_POWER_VREG): an adjustable regulator's enable, voltage and current limit.
 */
#include "vm_block_device.h"

/*
 *             ---------------
 *  ->EN       |             | ->ENO
 *  (->ARG0)   | POWER_VREG  |
 *             ---------------
 *
 *  VM_BLK_POWER_VREG -- the POWER_VREG contract (sys_power_contract.md): an adjustable regulator with one output
 *  (TPS55289 rail). The operation is in the state (`op`, CONTRACT_VREG_OP_*); its single argument is input 0. The
 *  engine, the kinds of operation, the idle operation and ENO are in vm_block_device.h.
 *
 *  Operation (op)        Input                  Kind
 *  SET_ENABLE            enable (0 / 1)         CHANGE
 *  SET_VOLTAGE           wanted voltage, V      CHANGE
 *  SET_CURRENT           current limit, mA      CHANGE
 *
 *  The regulator keeps voltage and limit while the output is off. The power manager guards these calls like the
 *  remote ones (budget): a refusal is the call's error. SET_ENABLE and a higher SET_VOLTAGE return at once: wait for
 *  the contract's READY event (ON_EVENT) before using the rail. Idle: `idle_op` SET_ENABLE with `idle_k[0]` 0 switches
 *  the output off when the block is not enabled.
 */

#include "sys_power_vreg_contract.h"

_Static_assert(sizeof(CONTRACT_VREG_value_OP_ENABLE_t) == 1 && sizeof(CONTRACT_VREG_value_OP_VOLTAGE_t) == 4 &&
                   sizeof(CONTRACT_VREG_value_OP_CURRENT_t) == 4,
               "a POWER_VREG op's argument struct changed: update the table of the POWER_VREG block");

/** @brief The POWER_VREG operations the block runs: ENABLE, VOLTAGE and CURRENT settings (all CHANGE). */
static const vm_dev_op_t k_ops[] = {
    VM_DEV_OP(CONTRACT_VREG_OP_ENABLE, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 1, VM_DEV_F_B),
    {.op = CONTRACT_VREG_OP_VOLTAGE,
     .act = VM_DEV_ACT_CHANGE,
     .rtype = VM_DEV_R_NONE,
     .nfield = 1,
     .ftype = {VM_DEV_F_U32},
     .scale = {1000.0f}},  // voltage in volts (mV on the wire)
    VM_DEV_OP(CONTRACT_VREG_OP_CURRENT, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 1, VM_DEV_F_U32),
};

VM_DEVICE_BLOCK_DEFINE(VM_BLK_POWER_VREG, 35, k_ops, 0);  // POWER_VREG contract: an adjustable regulator
