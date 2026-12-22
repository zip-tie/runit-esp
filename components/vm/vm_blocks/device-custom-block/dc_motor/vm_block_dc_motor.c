/**
 * @file vm_block_dc_motor.c
 * @brief The DC motor device block (VM_BLK_DC_MOTOR): the operations of the DC motor device itself, on the shared engine.
 */
#include "device_dc_motor_ops.h"
#include "vm_block_device.h"

/*
 *            ----------------
 *  ->EN      |              | ->ENO
 *  (->SPEED) |   DC MOTOR   | (->RESULT)
 *            ----------------
 *
 *  VM_BLK_DC_MOTOR -- the DC motor device's own operations (device_dc_motor). The motor's behaviour (ramps, dead zone,
 *  start and top speed, trim, reversing through stop, stall) is the device's: the block only tells it what to do. The
 *  same engine as the contract blocks (vm_block_device.h), the table of the motor's ops (device_dc_motor_ops.h);
 *  `device_id` is the motor.
 *
 *  Operation (op)   Input / output                         Kind
 *  SPEED            speed in % (float, -100..100)          CHANGE  (tenths on the wire; past +-100 is held to it)
 *  STOP             -                                      EDGE    (to stop along the ramp)
 *  BRAKE            -                                      EDGE    (at once)
 *  COAST            -                                      EDGE    (at once)
 *  OUTPUT           -> the speed it runs at now, %         READ
 *  CURRENT          -> mA                                  READ
 *  STALLED          -> 1 = a stall stopped it              READ
 *
 *  Idle: `idle_op` STOP, BRAKE or COAST (0 = keep running), sent once when the block is not enabled.
 */

_Static_assert(sizeof(OWN_DC_MOTOR_value_OP_SPEED_t) == sizeof(int16_t), "the DC motor block's speed field is an i16");
_Static_assert(sizeof(OWN_DC_MOTOR_value_OP_OUTPUT_t) == sizeof(int32_t), "the DC motor block's OUTPUT is an i32");
_Static_assert(sizeof(OWN_DC_MOTOR_value_OP_CURRENT_t) == sizeof(int32_t), "the DC motor block's CURRENT is an i32");
_Static_assert(sizeof(OWN_DC_MOTOR_value_OP_STALLED_t) == sizeof(uint8_t), "the DC motor block's STALLED is a u8");

/** @brief The DC motor operations the block runs: SPEED (CHANGE), STOP, BRAKE and COAST (EDGE), OUTPUT, CURRENT and STALLED (READ). */
static const vm_dev_op_t k_ops[] = {
    {.op = OWN_DC_MOTOR_OP_SPEED,
     .act = VM_DEV_ACT_CHANGE,
     .result = VM_DEV_R_NONE,
     .nfield = 1,
     .ftype = {VM_DEV_F_I16},
     .scale = {10.0f},                  // percent in the block, tenths on the wire
     .lim = {DC_MOTOR_SPEED_MAX}},      // past full is full: held, reported once
    {.op = OWN_DC_MOTOR_OP_STOP, .act = VM_DEV_ACT_EDGE, .result = VM_DEV_R_NONE, .nfield = 0},
    {.op = OWN_DC_MOTOR_OP_BRAKE, .act = VM_DEV_ACT_EDGE, .result = VM_DEV_R_NONE, .nfield = 0},
    {.op = OWN_DC_MOTOR_OP_COAST, .act = VM_DEV_ACT_EDGE, .result = VM_DEV_R_NONE, .nfield = 0},
    {.op = OWN_DC_MOTOR_OP_OUTPUT, .act = VM_DEV_ACT_READ, .result = VM_DEV_R_I32, .nfield = 0, .rscale = {10.0f}},
    VM_DEV_OP(OWN_DC_MOTOR_OP_CURRENT, VM_DEV_ACT_READ, VM_DEV_R_I32, 0),
    VM_DEV_OP(OWN_DC_MOTOR_OP_STALLED, VM_DEV_ACT_READ, VM_DEV_R_U8, 0),
};

VM_DEVICE_BLOCK_DEFINE(VM_BLK_DC_MOTOR, 42, k_ops, 0);  // the DC motor device's own ops: speed, stop, brake, coast, readings
