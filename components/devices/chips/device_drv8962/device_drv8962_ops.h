/**
 * @file device_drv8962_ops.h
 * @brief The DRV8962's own ops (device_drv8962.md): the only thing the driver publishes, for C that runs them (tests).
 * The driver is reached by the device's ID, never called.
 */
#pragma once

#include "sys_device.h"
#include "sys_event.h"  // sys_event_t: OP_PIN's value
#include "sys_hbridge_contract.h"

/** @brief CURRENT_LIMIT's value. */
typedef struct __attribute__((packed)) {
  uint32_t limit_mA;  /**< Current limit in mA, every channel (0 = no limit) */
} drv8962_limit_t;

/** @brief FAULT's answer. */
typedef struct __attribute__((packed)) {
  uint8_t fault;                      /**< 1 = fault present, 0 = no fault */
  sys_hbridge_fault_reason_e reason;  /**< Fault reason */
} drv8962_fault_t;

/** @brief Half-bridge pairing topology. */
//#ref-enum @alias DRV8962 Topology
typedef enum drv8962_topology_e : uint8_t {
  DRV8962_TOPOLOGY_2_FULL_BRIDGES = 0,  //@alias Two full bridges @description Two full bridges: ch0 (OUT1+OUT2), ch1 (OUT3+OUT4)
  DRV8962_TOPOLOGY_4_HALF_BRIDGES = 1,  //@alias Four half bridges @description Four half bridges: ch0..ch3 (OUT1..OUT4)
} drv8962_topology_e;

/** @brief SETTINGS' value, both sides: the settings of the create struct that change live, with the same names. */
typedef struct __attribute__((packed)) {
  drv8962_topology_e topology;
  uint32_t current_limit_mA;  /**< The chip's current limit, every channel; 0 = disabled */
  uint8_t turn_off_at_ocp;    /**< 1 = a faulted channel is off until its fault is cleared */
} drv8962_settings_t;

_Static_assert(sizeof(drv8962_limit_t) == 4, "CURRENT_LIMIT value");
_Static_assert(sizeof(drv8962_fault_t) == 2, "FAULT answer");
_Static_assert(sizeof(drv8962_settings_t) == 6, "SETTINGS value");

/**
 * @brief OWN_DRV8962 operations:
 * - OP_CURRENT_LIMIT: chip chopping limit (VREF) across all channels
 * - OP_CLEAR_FAULT: nSLEEP reset pulse clearing latches and braking the channel
 * - OP_FAULT: read a channel's latched fault state
 * - OP_SETTINGS: live topology/limit/OCP-brake settings (R/W)
 * - OP_PIN: nFAULT falling edge or IPROPI rising edge (LOCAL | ALWAYS | TAIL)
 */
#define OWN_DRV8962_OPERATIONS(X, P)                                                       \
  X(P, OP_CURRENT_LIMIT, 0x00, cmd_none_t,             drv8962_limit_t,        0)          \
  X(P, OP_CLEAR_FAULT,   0x01, cmd_none_t,             hbridge_channel_args_t, 0)          \
  X(P, OP_FAULT,         0x02, hbridge_channel_args_t, drv8962_fault_t,        0)          \
  X(P, OP_SETTINGS,      0x03, cmd_none_t,             drv8962_settings_t,     0)          \
  X(P, OP_PIN,           0x04, cmd_none_t,             sys_event_t,                        \
    SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)

SYS_DEVICE_OWN_DECLARE(OWN_DRV8962)
