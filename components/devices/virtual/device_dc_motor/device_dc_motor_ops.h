/**
 * @file device_dc_motor_ops.h
 * @brief The DC motor's own ops (device_dc_motor.md): the only thing the driver publishes, for C that runs them (tests).
 * The driver is reached by the device's ID, never called.
 */
#pragma once

#include "sys_device.h"

/** @brief The highest speed either way, in tenths of a percent: 100 %. */
#define DC_MOTOR_SPEED_MAX 1000

/** @brief SPEED's value, both sides. */
typedef struct __attribute__((packed)) {
  int16_t speed_x10;  /**< Tenths of a percent: -1000 (full reverse) .. 1000 (full forward) */
} dc_motor_speed_t;

/** @brief What a speed of 0 does. */
/*******************************************************************************
 * DC_MOTOR : limits & config
 ******************************************************************************/
//#ref-enum @alias DC Motor Stop
typedef enum dc_motor_stop_e : uint8_t {
  DC_MOTOR_STOP_BRAKE = 0,  //@alias Brake @description Shorts the motor: stops fast and holds
  DC_MOTOR_STOP_COAST = 1,  //@alias Coast @description Releases the motor: rolls to a stop
} dc_motor_stop_e;

/** @brief The settings that change live: CREATE takes them after the bridge and the channel, SETTINGS reads and
 * writes them with the same names. */
typedef struct __attribute__((packed)) {
  uint8_t invert;             /**< 1 = forward and reverse swapped (instead of swapping the wires) */
  dc_motor_stop_e stop_mode;  /**< What a speed of 0 does */
  uint8_t max_pct;            /**< Highest drive, 1..100 % (a 6 V motor on 12 V: 50) */
  uint8_t min_pct;            /**< Drive where the motor starts turning, 0..60 %: any speed past the dead zone starts
                                   here */
  uint8_t deadzone_pct;       /**< A speed under it is 0, 0..20 % (joystick or slider noise) */
  int8_t trim_pct;            /**< Drive scaled by 100 + trim percent, -20..20 (match the motor to its pair) */
  uint16_t ramp_up_ms;        /**< 0 to full speed, 0..10000 ms (0 = at once) */
  uint16_t ramp_down_ms;      /**< Full speed to 0, 0..10000 ms (0 = at once) */
  uint16_t reverse_pause_ms;  /**< Stopped this long between the directions, 0..2000 ms */
  uint16_t stall_mA;          /**< A current at or over it for stall_ms is a stall: the motor stops (0 = not watched) */
  uint16_t stall_ms;          /**< How long the stall current lasts before the motor stops, 50..5000 ms */
} dc_motor_settings_t;

_Static_assert(sizeof(dc_motor_speed_t) == 2, "SPEED value");
_Static_assert(sizeof(dc_motor_settings_t) == 16, "SETTINGS value");

/*******************************************************************************
 * OWN_DC_MOTOR : own operations (0xFFxx)
 *   OP_SPEED (RW), OP_OUTPUT (R), OP_STOP (W), OP_BRAKE (W), OP_COAST (W),
 *   OP_SETTINGS (RW), OP_CURRENT (R), OP_STALLED (R), OP_TICK (W, LOCAL)
 ******************************************************************************/
#define OWN_DC_MOTOR_OPERATIONS(X, P)                                    \
  X(P, OP_SPEED,    0x00, cmd_none_t, dc_motor_speed_t,    0)            \
  X(P, OP_OUTPUT,   0x01, cmd_none_t, int32_t,             0)            \
  X(P, OP_STOP,     0x02, cmd_none_t, cmd_none_t,          0)            \
  X(P, OP_BRAKE,    0x03, cmd_none_t, cmd_none_t,          0)            \
  X(P, OP_COAST,    0x04, cmd_none_t, cmd_none_t,          0)            \
  X(P, OP_SETTINGS, 0x05, cmd_none_t, dc_motor_settings_t, 0)            \
  X(P, OP_CURRENT,  0x06, cmd_none_t, int32_t,             0)            \
  X(P, OP_STALLED,  0x07, cmd_none_t, uint8_t,             0)            \
  X(P, OP_TICK,     0x08, cmd_none_t, cmd_none_t,          SYS_DEVICE_OP_LOCAL)

SYS_DEVICE_OWN_DECLARE(OWN_DC_MOTOR)
