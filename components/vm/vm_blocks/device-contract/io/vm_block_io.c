/**
 * @file vm_block_io.c
 * @brief The IO device block (VM_BLK_IO): the pins of a device, through the IO contract.
 */
#include "vm_block_device.h"

/*
 *            ---------------
 *  ->EN      |             | ->ENO
 *  (->PIN)   |     IO      | ->RESULT
 *  (->ARG1)  |             |
 *            ---------------
 *
 *  VM_BLK_IO -- the IO contract (sys_io_contract.md): the pins of a device (ESP GPIO, an expander, a PWM chip). The
 *  operation is in the state (`op`, CONTRACT_IO_OP_*); its argument fields are the inputs, the first is the pin. The
 *  engine, the kinds of operation (CHANGE / EDGE / READ), the idle operation and ENO are in vm_block_device.h.
 *
 *  Operation (op)        Inputs               Result   Kind
 *  LEVEL write           pin, level (0 / 1)   -        CHANGE
 *  TOGGLE                pin                  -        EDGE
 *  LEVEL read            pin                  u8       READ
 *  PWM_DUTY              pin, duty (0..4095)  -        CHANGE
 *  PWM_FREQ              pin, Hz              -        CHANGE
 *  MODE                  pin, mode            -        CHANGE
 *  RESET                 pin                  -        EDGE
 *  VOLTAGE read          pin                  V        READ
 *  VOLTAGE write         pin, V               -        CHANGE
 *
 *  Not here: INTR (a setup struct), the pins' state (AVAILABLE, LOCKED, LOCK, UNLOCK) and the reads of many pins
 *  (LEVELS, VOLTAGES).
 */

#include "sys_io_contract.h"

/* The table: each row's fields, in the order of the contract's argument struct. A _Static_assert keeps them the size
 * of the structs the device parses. */
_Static_assert(sizeof(CONTRACT_IO_value_OP_LEVEL_t) == 2 && sizeof(CONTRACT_IO_value_OP_TOGGLE_t) == 1 &&
                   sizeof(CONTRACT_IO_key_OP_LEVEL_t) == 1 && sizeof(CONTRACT_IO_value_OP_PWM_DUTY_t) == 5 && sizeof(CONTRACT_IO_value_OP_PWM_FREQ_t) == 5 &&
                   sizeof(CONTRACT_IO_value_OP_MODE_t) == 2 && sizeof(CONTRACT_IO_value_OP_RESET_t) == 1 &&
                   sizeof(CONTRACT_IO_key_OP_VOLTAGE_t) == 1 && sizeof(CONTRACT_IO_value_OP_VOLTAGE_t) == 5,
               "an IO op's argument struct changed: update the table of the IO block");

/**
 * @brief The IO operations the block runs: the LEVEL, PWM, MODE and VOLTAGE writes (CHANGE), TOGGLE and RESET (EDGE),
 * and the LEVEL and VOLTAGE reads.
 */
static const vm_dev_op_t k_ops[] = {
    VM_DEV_OP(CONTRACT_IO_OP_LEVEL, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 2, VM_DEV_F_U8, VM_DEV_F_B),
    VM_DEV_OP(CONTRACT_IO_OP_TOGGLE, VM_DEV_ACT_EDGE, VM_DEV_R_NONE, 1, VM_DEV_F_U8),
    VM_DEV_OP(CONTRACT_IO_OP_LEVEL, VM_DEV_ACT_READ, VM_DEV_R_U8, 1, VM_DEV_F_U8),
    VM_DEV_OP(CONTRACT_IO_OP_PWM_DUTY, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 2, VM_DEV_F_U8, VM_DEV_F_U32),
    VM_DEV_OP(CONTRACT_IO_OP_PWM_FREQ, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 2, VM_DEV_F_U8, VM_DEV_F_U32),
    VM_DEV_OP(CONTRACT_IO_OP_MODE, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 2, VM_DEV_F_U8, VM_DEV_F_U8),
    VM_DEV_OP(CONTRACT_IO_OP_RESET, VM_DEV_ACT_EDGE, VM_DEV_R_NONE, 1, VM_DEV_F_U8),
    {.op = CONTRACT_IO_OP_VOLTAGE,
     .act = VM_DEV_ACT_READ,
     .rtype = VM_DEV_R_I32,
     .nfield = 1,
     .ftype = {VM_DEV_F_U8},
     .rscale = {1000.0f}},  // pin; the voltage out in volts (mV on the wire)
    {.op = CONTRACT_IO_OP_VOLTAGE,
     .act = VM_DEV_ACT_CHANGE,
     .rtype = VM_DEV_R_NONE,
     .nfield = 2,
     .ftype = {VM_DEV_F_U8, VM_DEV_F_I32},
     .scale = {0, 1000.0f}},  // pin, voltage in volts (mV on the wire)
};

VM_DEVICE_BLOCK_DEFINE(VM_BLK_IO, 32, k_ops, 1);  // IO contract: pins
