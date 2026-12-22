/**
 * @file device_servo_ops.h
 * @brief The servo's own ops (device_servo.md): the only thing the driver publishes, for the block that runs them. The
 * driver is reached by the device's ID, never called.
 */
#pragma once

#include "sys_device.h"

/** @brief TRIM's value: added to every target, degrees for an angle servo, us for a continuous one. */
typedef struct __attribute__((packed)) {
  int16_t trim;  /**< Trim added to target (degrees or microseconds) */
} servo_trim_t;

/** @brief TARGET's value: a position in tenths (905 = 90.5 degrees, -250 = -25 percent; byte mode: byte x 10). */
typedef struct __attribute__((packed)) {
  int16_t value_x10;  /**< Target position in tenths of unit */
} servo_set_t;

_Static_assert(sizeof(servo_trim_t) == 2, "TRIM value");
_Static_assert(sizeof(servo_set_t) == 2, "TARGET value");

/**
 * @brief OWN_SERVO operations table:
 * - OP_HOME: move to default_pos (+ trim)
 * - OP_TRIM: set trim, applied on the next move
 * - OP_TARGET: move to a target position
 * - OP_PULSE: read last pulse width in us (0 = not driven)
 * - OP_RELEASE: stop driving pulses so the servo goes limp until the next move
 */
#define OWN_SERVO_OPERATIONS(X, P)                         \
  X(P, OP_HOME,    0x00, cmd_none_t, cmd_none_t,   0)      \
  X(P, OP_TRIM,    0x01, cmd_none_t, servo_trim_t, 0)      \
  X(P, OP_TARGET,  0x02, cmd_none_t, servo_set_t,  0)      \
  X(P, OP_PULSE,   0x03, cmd_none_t, uint16_t,     0)      \
  X(P, OP_RELEASE, 0x04, cmd_none_t, cmd_none_t,   0)

SYS_DEVICE_OWN_DECLARE(OWN_SERVO)
