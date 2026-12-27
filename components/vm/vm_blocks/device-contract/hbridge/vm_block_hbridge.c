/**
 * @file vm_block_hbridge.c
 * @brief The HBRIDGE device block (VM_BLK_HBRIDGE): the channels of a motor driver, through the HBRIDGE contract.
 */
#include "vm_block_device.h"

/*
 *            ---------------
 *  ->EN      |             | ->ENO
 *  (->CH)    |   HBRIDGE   | ->RESULT
 *  (->DRIVE) |             |
 *            ---------------
 *
 *  VM_BLK_HBRIDGE -- the HBRIDGE contract (sys_hbridge_contract.md): the channels of a motor driver. The operation is
 *  in the state (`op`, CONTRACT_HBRIDGE_OP_*); its argument fields are the inputs, the first is the channel. The
 *  engine, the kinds of operation, the idle operation and ENO are in vm_block_device.h.
 *
 *  Operation (op)        Inputs                          Result   Kind
 *  SET_DRIVE             channel, drive in PERCENT       -        CHANGE
 *  BRAKE                 channel                         -        EDGE
 *  COAST                 channel                         -        EDGE
 *  GET_CURRENT           channel                         i32 mA   READ
 *
 *  Drive is a float, -100..100 % (a half bridge 0..100), from the input and from the constant alike: the block turns
 *  it into the contract's 12-bit steps (x40.95, rounded) saturated to ±4095 (±100 %, reported once: ERR_VM_DEV_HELD);
 *  the device checks the rest (a negative drive on a half bridge). Idle: `idle_op` BRAKE or COAST (0 = hold what the
 *  bridge has) is sent once when the enable falls, for the channel last driven.
 */

#include "sys_hbridge_contract.h"

_Static_assert(SYS_HBRIDGE_DRIVE_MAX == 4095, "the HBRIDGE block's scale (percent to steps) assumes 12 bits");
_Static_assert(sizeof(CONTRACT_HBRIDGE_value_OP_DRIVE_t) == 3 && sizeof(CONTRACT_HBRIDGE_value_OP_BRAKE_t) == 1 &&
                   sizeof(CONTRACT_HBRIDGE_value_OP_COAST_t) == 1 && sizeof(CONTRACT_HBRIDGE_key_OP_CURRENT_t) == 1,
               "an HBRIDGE op's argument struct changed: update the table of the HBRIDGE block");

/** @brief The HBRIDGE operations the block runs: SET_DRIVE (CHANGE), BRAKE and COAST (EDGE), GET_CURRENT (READ). */
static const vm_dev_op_t k_ops[] = {
    {.op = CONTRACT_HBRIDGE_OP_DRIVE,
     .act = VM_DEV_ACT_CHANGE,
     .rtype = VM_DEV_R_NONE,
     .nfield = 2,
     .ftype = {VM_DEV_F_U8, VM_DEV_F_I16},
     .scale = {0, 40.95f},  // channel, drive: percent in the block, 12-bit steps on the wire
     .lim = {0, SYS_HBRIDGE_DRIVE_MAX}},  // drive saturated to ±100 %
    VM_DEV_OP(CONTRACT_HBRIDGE_OP_BRAKE, VM_DEV_ACT_EDGE, VM_DEV_R_NONE, 1, VM_DEV_F_U8),
    VM_DEV_OP(CONTRACT_HBRIDGE_OP_COAST, VM_DEV_ACT_EDGE, VM_DEV_R_NONE, 1, VM_DEV_F_U8),
    VM_DEV_OP(CONTRACT_HBRIDGE_OP_CURRENT, VM_DEV_ACT_READ, VM_DEV_R_I32, 1, VM_DEV_F_U8),
};

VM_DEVICE_BLOCK_DEFINE(VM_BLK_HBRIDGE, 33, k_ops, 1);  // HBRIDGE contract: motor channels
