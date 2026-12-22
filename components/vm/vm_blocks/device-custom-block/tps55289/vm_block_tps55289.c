/**
 * @file vm_block_tps55289.c
 * @brief The TPS55289 device block (VM_BLK_TPS55289): the regulator's own protection settings, on the shared engine.
 */
#include "device_tps55289_ops.h"
#include "vm_block_device.h"

/*
 *            ---------------
 *  ->EN      |             | ->ENO
 *  (->ARG0)  |  TPS55289   | ->OCP_DELAY
 *  (->ARG1)  |             | ->HICCUP
 *  (->ARG2)  |             | ->FAULT_MASK
 *  (->ARG3)  |             | ->DISCHARGE
 *            ---------------
 *
 *  VM_BLK_TPS55289 -- the TPS55289 regulator's own operations (device_tps55289.md): how the chip protects itself.
 *  Voltage, current limit and enable are the POWER_VREG block; this one is what only this chip has. Same engine as the
 *  contract blocks (vm_block_device.h), the table of its ops. The operation is in the state (`op`,
 *  OWN_TPS55289_OP_*, device_tps55289_ops.h); `device_id` is the regulator.
 *
 *  Operation (op)        Inputs                                                Outputs                          Kind
 *  SET_PROTECTION        ocp_delay (0..3), hiccup (0 / 1),                     -                                CHANGE
 *                        fault_mask (TPS55289_FAULT_*), discharge (0 / 1)
 *  GET_PROTECTION        -                                                     0 ocp_delay, 1 hiccup,           READ
 *                                                                              2 fault_mask, 3 discharge
 *
 *  The device keeps the values and writes them again each time EN goes high. Usually this is install-time setup
 *  (the device's record); the block is for a program that changes the protection while it runs.
 */

_Static_assert(sizeof(OWN_TPS55289_value_OP_PROTECTION_t) == 4, "the TPS55289 block's protection is four u8");

/** @brief The TPS55289 operations the block runs: SET_PROTECTION (CHANGE) and GET_PROTECTION (READ). */
static const vm_dev_op_t k_ops[] = {
    VM_DEV_OP(OWN_TPS55289_OP_PROTECTION, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 4, VM_DEV_F_U8, VM_DEV_F_B, VM_DEV_F_U8,
              VM_DEV_F_B),
    {.op = OWN_TPS55289_OP_PROTECTION, .act = VM_DEV_ACT_READ, .result = VM_DEV_R_U8X4, .nfield = 0},
};

VM_DEVICE_BLOCK_DEFINE(VM_BLK_TPS55289, 41, k_ops, 0);  // the TPS55289's own ops: protection
