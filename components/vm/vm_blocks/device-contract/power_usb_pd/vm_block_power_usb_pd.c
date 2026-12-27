/**
 * @file vm_block_power_usb_pd.c
 * @brief The POWER_USB_PD device block (VM_BLK_POWER_USB_PD): a USB-PD sink's settings and its source limits.
 */
#include "vm_block_device.h"

/*
 *             ----------------
 *  ->EN       |              | ->ENO
 *  (->ARG0)   | POWER_USB_PD | ->RESULT0 (voltage)
 *  (->ARG1)   |              | ->RESULT1 (current)
 *             ----------------
 *
 *  VM_BLK_POWER_USB_PD -- the POWER_USB_PD contract (sys_power_contract.md): a USB-PD sink (AP33772S). The operation
 *  is in the state (`op`, CONTRACT_PD_OP_*). The engine, the kinds of operation and ENO are in vm_block_device.h.
 *
 *  Operation (op)        Inputs                             Results                      Kind
 *  SET_SETTINGS          voltage V, current mA             -                            CHANGE
 *  GET_LIMITS            -                                  0: voltage V, 1: current mA READ
 *
 *  GET_LIMITS is the highest-voltage offer of the source. Not here: LIST_OPTIONS (it answers an array).
 */

#include "sys_power_usb_pd_contract.h"

_Static_assert(sizeof(CONTRACT_PD_value_OP_SETTINGS_t) == 8 && sizeof(sys_power_usb_pd_limits_t) == 8,
               "a POWER_USB_PD struct changed: update the table of the POWER_USB_PD block");

/** @brief The POWER_USB_PD operations the block runs: SETTINGS (CHANGE) and LIMITS (READ). */
static const vm_dev_op_t k_ops[] = {
    {.op = CONTRACT_PD_OP_SETTINGS,
     .act = VM_DEV_ACT_CHANGE,
     .rtype = VM_DEV_R_NONE,
     .nfield = 2,
     .ftype = {VM_DEV_F_U32, VM_DEV_F_U32},
     .scale = {1000.0f, 0}},  // voltage in volts (mV on the wire), current in mA
    {.op = CONTRACT_PD_OP_LIMITS,
     .act = VM_DEV_ACT_READ,
     .rtype = VM_DEV_R_I32X2,
     .nfield = 0,
     .rscale = {1000.0f, 0}},  // V, mA
};

VM_DEVICE_BLOCK_DEFINE(VM_BLK_POWER_USB_PD, 37, k_ops, 0);  // POWER_USB_PD contract: a USB-PD sink
