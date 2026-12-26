/**
 * @file sys_io_errors.h
 * @brief The IO contract's error map (ERR_SYS_IO_MAP, module MODULE_ID_IO): the errors of a device with pins.
 */
#pragma once

#include "errors.h"
#include "sys_io_id.h"

/* ----------------------------------------------------------------------------
 * Errors (module MODULE_ID_IO): what a device with pins reports besides the
 * shared ones in sys_device_errors.h (ERR_DEV_BAD_PIN, ERR_DEV_PIN_LOCKED, ERR_DEV_SUSPENDED) and the core ERR_RANGE.
 * ------------------------------------------------------------------------- */

#define ERR_SYS_IO_MAP(X, M)                                                                                                                                                     \
  X(M, ERR_IO_PIN_IN_USE,             1, ERR_SEV_HIGH, { uint8_t id; uint8_t pin; uint8_t mode; }) /* OP_MODE of a configured pin; mode = the current one */                      \
  X(M, ERR_IO_PIN_UNCONFIGURED,       2, ERR_SEV_HIGH, { uint8_t id; uint8_t pin; }) /* the op needs OP_MODE first */                                                             \
  X(M, ERR_IO_WRONG_MODE,             3, ERR_SEV_HIGH, { uint8_t id; uint8_t pin; uint8_t mode; }) /* the op doesn't fit the pin's current mode */                               \
  X(M, ERR_IO_MODE_UNSUPPORTED,       4, ERR_SEV_HIGH, { uint8_t id; uint8_t pin; uint8_t mode; }) /* this pin / device can't do the mode */                                     \
  X(M, ERR_IO_FEATURE_UNSUPPORTED,    5, ERR_SEV_HIGH, { uint8_t id; uint8_t pin; }) /* e.g. ADC on a pin without ADC */                                                         \
  X(M, ERR_IO_PWM_CHANNELS_EXHAUSTED, 6, ERR_SEV_HIGH, { uint8_t id; uint8_t pin; uint8_t channels; })                                                                           \
  X(M, ERR_IO_PWM_TIMERS_EXHAUSTED,   7, ERR_SEV_HIGH, { uint8_t id; uint8_t pin; uint8_t timers; uint32_t frequency_Hz; }) /* a new frequency needs a timer and none is free */ \
  X(M, ERR_IO_BAD_READING,            8, ERR_SEV_HIGH, { uint8_t id; uint8_t pin; }) /* an ADC didn't return the channel asked for */                                             \
  X(M, ERR_IO_PULSE_CHANNELS_EXHAUSTED, 9, ERR_SEV_HIGH, { uint8_t id; uint8_t pin; }) /* a pin that needs a pulse (RMT) channel, and none is free */

ERR_TAGS_DECLARE(MODULE_ID_IO, ERR_SYS_IO_MAP)
