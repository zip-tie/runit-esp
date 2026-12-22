/**
 * @file vm_block_drv8962.c
 * @brief The DRV8962 device block (VM_BLK_DRV8962): the DRV8962 motor driver's own operations, on the shared engine.
 */
#include "device_drv8962_ops.h"
#include "vm_block_device.h"

/*
 *            ---------------
 *  ->EN      |             | ->ENO
 *  (->CH)    |   DRV8962   | ->FAULT
 *  (->ARG1)  |             | ->REASON
 *            ---------------
 *
 *  VM_BLK_DRV8962 -- the DRV8962 motor driver's own operations (device_drv8962.md). Driving the channels is the HBRIDGE
 *  block; this one is what only this chip has. Same engine as the contract blocks (vm_block_device.h), the table of its
 *  ops (device_drv8962_ops.h). The operation is in the state (`op`, OWN_DRV8962_OP_*); `device_id` is the driver; the
 *  first input is the channel, except for the current limit, which is the chip's.
 *
 *  Operation (op)        Inputs                    Outputs                          Kind
 *  SET_CURRENT_LIMIT     limit mA (0 = disabled)        -                           CHANGE
 *  CLEAR_FAULT           channel                   -                                EDGE   (nSLEEP pulse; the channel brakes)
 *  GET_FAULT             channel                   0: fault (0 / 1), 1: reason      READ
 *
 *  The reason is sys_hbridge_fault_reason_e (1 overcurrent, 2 thermal / undervoltage, 3 external). Faults are also
 *  events of the HBRIDGE contract (NOTIFY): an ON_EVENT block reacts to them without asking.
 */

_Static_assert(sizeof(OWN_DRV8962_value_OP_CURRENT_LIMIT_t) == 4, "the DRV8962 block's limit field is a u32");
_Static_assert(sizeof(OWN_DRV8962_value_OP_CLEAR_FAULT_t) == 1, "the DRV8962 block's channel field is a u8");
_Static_assert(sizeof(OWN_DRV8962_key_OP_FAULT_t) == 1, "the DRV8962 block's channel field is a u8");
_Static_assert(sizeof(OWN_DRV8962_value_OP_FAULT_t) == 2, "the DRV8962 block's fault is two u8");

/* The channel is the address field (naddr 1). The current limit is the chip's and takes no channel: its one field
 * is a u32, so as an idle operation it pairs only with itself (the field types must match). */
/** @brief The DRV8962 operations the block runs: the current limit (CHANGE), CLEAR_FAULT (EDGE) and FAULT (READ). */
static const vm_dev_op_t k_ops[] = {
    VM_DEV_OP(OWN_DRV8962_OP_CURRENT_LIMIT, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 1, VM_DEV_F_U32),
    VM_DEV_OP(OWN_DRV8962_OP_CLEAR_FAULT, VM_DEV_ACT_EDGE, VM_DEV_R_NONE, 1, VM_DEV_F_U8),
    VM_DEV_OP(OWN_DRV8962_OP_FAULT, VM_DEV_ACT_READ, VM_DEV_R_U8X2, 1, VM_DEV_F_U8),
};

VM_DEVICE_BLOCK_DEFINE(VM_BLK_DRV8962, 40, k_ops, 1);  // the DRV8962's own ops: current limit, fault
