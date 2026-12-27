/**
 * @file sys_device_package.h
 * @brief What a package may use to bring a device type (package.h, "An interface"): all that a driver under
 * devices/chips/ and devices/virtual/ has, so one source is a driver of the firmware or of a package.
 */

#pragma once

#include "package.h"

/* A driver and what is its own: its type, ops, events, timer. */
#include "sys_device_driver.h"
#include "sys_device_event_contract.h"
#include "sys_device_timer.h"
#include "sys_event.h"

/* The contracts, to use a device or to be one. */
#include "sys_display_contract/sys_display_contract.h"
#include "sys_hbridge_contract.h"
#include "sys_i2c_contract.h"
#include "sys_io_contract.h"
#include "sys_io_driver.h"
#include "sys_io_onewire.h"
#include "sys_power_monitor_contract.h"
#include "sys_power_supply_contract.h"
#include "sys_power_usb_pd_contract.h"
#include "sys_power_vreg_contract.h"
#include "sys_sensor_contract.h"
#include "sys_spi_contract/sys_spi_contract.h"
#include "sys_uart_contract.h"

/** @brief The version of this interface: the rows, the registry's type and op records, the structs of the contracts'
 *  LOCAL ops, an event, a timer, a resource. */
#define DEVICE_PACKAGE_VERSION 1u
/** @brief A package's device types are entries of the registry's set. */
#define DEVICE_PACKAGE_SET sys_device_types
/* The sources linked into the packages that call them, for tools/package. */
//#package-helpers ../devices_contracts

/**
 * @brief The rows: what works on the state of the devices and the events. A helper that only wraps a device call
 * (sys_i2c_*, sys_io_*, sys_spi_*, sys_uart_*) is linked into the package.
 */
#define DEVICE_PACKAGE_ROWS(X)      \
  /* Calls, resources, who calls */ \
  X(sys_device_write)               \
  X(sys_device_read)                \
  X(sys_device_call)                \
  X(sys_device_require_op)          \
  X(sys_device_res_add)             \
  X(sys_device_self_suspended)      \
  X(sys_device_caller)              \
  X(sys_device_gen)                 \
  X(sys_device_deliver)             \
  /* Events */                      \
  X(sys_event_publish)              \
  X(sys_device_event_subscribe_op)  \
  X(sys_event_unsubscribe)          \
  /* A device's timer */            \
  X(sys_device_timer_init)          \
  X(board_timer_start)              \
  X(board_timer_stop)
