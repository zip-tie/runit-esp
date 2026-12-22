/**
 * @file device_tps55289_ops.h
 * @brief The TPS55289's own ops (device_tps55289.md): the only thing the driver publishes, for the block that runs
 * them. The driver is reached by the device's ID, never called.
 */
#pragma once

#include "sys_device.h"
#include "sys_event.h"  // sys_event_t: OP_INT's value

/** @brief Chip-level protection register settings (PROTECTION, both sides). */
typedef struct __attribute__((packed)) {
  uint8_t ocp_delay;   /**< OCP delay index (0=128us, 1=3.072ms, 2=6.144ms, 3=12.288ms) */
  uint8_t hiccup;      /**< 1 = restart on short circuit after 76ms, 0 = latch off */
  uint8_t fault_mask;  /**< Fault mask: bit 0 OVP, bit 1 OCP, bit 2 SCP */
  uint8_t discharge;   /**< 1 = active discharge on disable */
} tps55289_protection_t;

_Static_assert(sizeof(tps55289_protection_t) == 4, "PROTECTION value");

/**
 * @brief OWN_TPS55289 operations (0xFFxx):
 * - OP_RISE_STEP: timer ramp/discharge step (LOCAL)
 * - OP_PROTECTION: chip protection settings R/W (tps55289_protection_t)
 * - OP_INT: FB/INT falling edge event (LOCAL | ALWAYS | TAIL)
 */
#define OWN_TPS55289_OPERATIONS(X, P)                                                               \
  X(P, OP_RISE_STEP,  0x00, cmd_none_t, cmd_none_t,            SYS_DEVICE_OP_LOCAL)             \
  X(P, OP_PROTECTION, 0x01, cmd_none_t, tps55289_protection_t, 0)                               \
  X(P, OP_INT,        0x02, cmd_none_t, sys_event_t,                                            \
    SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)

SYS_DEVICE_OWN_DECLARE(OWN_TPS55289)
