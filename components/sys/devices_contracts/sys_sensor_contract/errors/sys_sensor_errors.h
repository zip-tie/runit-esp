/**
 * @file sys_sensor_errors.h
 * @brief The sensor contract's error map (ERR_SYS_SENSOR_MAP, module MODULE_ID_SENSOR).
 */
#pragma once

#include "errors.h"
#include "sys_sensor_id.h"

/** @brief What a sensor reports besides its bus's errors. */
#define ERR_SYS_SENSOR_MAP(X, M)                                                                                     \
  X(M, ERR_SENSOR_BAD_CHANNEL, 1, ERR_SEV_MEDIUM, { uint8_t id; uint8_t channel; uint8_t count; }) /* no such channel */ \
  X(M, ERR_SENSOR_NO_VALUE,    2, ERR_SEV_LOW,    { uint8_t id; uint8_t channel; }) /* no reading yet */                 \
  X(M, ERR_SENSOR_NO_ANSWER,   3, ERR_SEV_MEDIUM, { uint8_t id; uint8_t channel; }) /* the sensor is not there or stopped answering */ \
  X(M, ERR_SENSOR_BAD_DATA,    4, ERR_SEV_MEDIUM, { uint8_t id; uint8_t channel; }) /* a reading whose check sum is wrong */ \
  X(M, ERR_SENSOR_WRONG_CHIP,  5, ERR_SEV_HIGH,   { uint8_t id; uint16_t got; uint16_t want; }) /* another chip answers */ \
  X(M, ERR_SENSOR_OUT_OF_RANGE, 6, ERR_SEV_LOW,   { uint8_t id; uint8_t channel; }) /* nothing there that it can measure */

ERR_TAGS_DECLARE(MODULE_ID_SENSOR, ERR_SYS_SENSOR_MAP)
