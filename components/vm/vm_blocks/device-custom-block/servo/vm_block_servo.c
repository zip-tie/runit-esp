/**
 * @file vm_block_servo.c
 * @brief The servo device block (VM_BLK_SERVO): the servo device's own operations, on the shared engine.
 */
#include "device_servo_ops.h"
#include "vm_block_device.h"

/*
 *            ----------------
 *  ->EN      |              | ->ENO
 *  (->VALUE) |    SERVO     |
 *            ----------------
 *
 *  VM_BLK_SERVO -- the servo device's own operations (device_servo.md). A servo has no contract, so this block is the
 *  servo's own: the same engine as the contract blocks (vm_block_device.h), the table of its ops.
 *  The operation is in the state (`op`, OWN_SERVO_OP_*, device_servo_ops.h); `device_id` is the servo.
 *
 *  Operation (op)        Input                                   Kind
 *  TARGET                position (float)                        CHANGE
 *  HOME                  -                                       EDGE   (default_pos, plus the trim)
 *  RELEASE               -                                       EDGE   (stop the pulse: the servo goes limp)
 *  SET_TRIM              trim (degrees, or us if continuous)     CHANGE
 *
 *  No output: the block only commands the servo (the device's PULSE op reads the pulse it last sent).
 *
 *  Position is a float in the servo's unit: degrees for an angle servo, percent (-100..100) for a continuous one, or
 *  0..255 when the servo is in byte mode; the block sends tenths (x10, rounded) from the input and from the constant
 *  alike, and the device range-checks (an out of range value is an error, never clamped). Write-on-change: the servo
 *  is only commanded when the position changes. Idle: `idle_op` HOME (go to the default) or RELEASE (limp), 0 = hold
 *  where it is, sent once when the block is not enabled.
 */

_Static_assert(sizeof(OWN_SERVO_value_OP_TARGET_t) == sizeof(int16_t), "the servo block's position field is an i16");
_Static_assert(sizeof(OWN_SERVO_value_OP_TRIM_t) == sizeof(int16_t), "the servo block's trim field is an i16");

/** @brief The servo operations the block runs: TARGET and TRIM (CHANGE), HOME and RELEASE (EDGE). */
static const vm_dev_op_t k_ops[] = {
    {.op = OWN_SERVO_OP_TARGET,
     .act = VM_DEV_ACT_CHANGE,
     .result = VM_DEV_R_NONE,
     .nfield = 1,
     .ftype = {VM_DEV_F_I16},
     .scale = {10.0f}},  // position in the servo's unit, tenths on the wire
    {.op = OWN_SERVO_OP_HOME, .act = VM_DEV_ACT_EDGE, .result = VM_DEV_R_NONE, .nfield = 0},
    {.op = OWN_SERVO_OP_RELEASE, .act = VM_DEV_ACT_EDGE, .result = VM_DEV_R_NONE, .nfield = 0},
    VM_DEV_OP(OWN_SERVO_OP_TRIM, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 1, VM_DEV_F_I16),
};

VM_DEVICE_BLOCK_DEFINE(VM_BLK_SERVO, 39, k_ops, 0);  // the servo device's own ops: position, home, release
