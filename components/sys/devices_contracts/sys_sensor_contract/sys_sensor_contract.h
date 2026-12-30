/**
 * @file sys_sensor_contract.h
 * @brief The sensor contract, SENSOR: 0x0Dxx, where 0x0D is the contract and xx its op. A device that measures something:
 * temperature, humidity, pressure, light, distance, acceleration.
 *
 * A sensor has channels, one for each thing it measures (a BME280: temperature, humidity, pressure). Its descriptor names them
 * and their units (`provides.channels`), so the app and the VM's block know every sensor by this one op.
 *
 * - VALUE: the channel's value, in thousandths of its unit (21500 is 21.5 degrees)
 *
 * The answer is the last reading, at once: a sensor that takes long to measure does so from its timer. While there is none
 * yet it is ERR_SENSOR_NO_VALUE, and a sensor that stopped answering says so (ERR_SENSOR_NO_ANSWER) instead of an old value.
 * So a driver keeps a sys_sensor_reading_t for each channel, its value with how it is, and answers with sys_sensor_answer().
 *
 * @usage sys_sensor_reading_t reading[CHANNELS];   // in the device's struct
 *        c->reading[0] = (sys_sensor_reading_t){.value = mC, .state = SYS_SENSOR_OK};
 *        OP_DECLARE_READ(CONTRACT_SENSOR, OP_VALUE) {
 *          return sys_sensor_answer(c->reading, CHANNELS, c->id, args->channel, value);
 *        }
 *        int32_t value; ERR_TRY(SYS_DEVICE_GET(sensor, CONTRACT_SENSOR, OP_VALUE, &value, .channel = 0));
 */
#pragma once

#include <stdint.h>

#include "errors.h"
#include "sys_device.h"
#include "sys_sensor_errors.h"
#include "sys_sensor_id.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A value is in this many parts of its unit. */
#define SYS_SENSOR_SCALE 1000

/** @brief VALUE key: a measured channel */
typedef struct __attribute__((packed)) {
  uint8_t channel;  /**< Measured channel index */
} sensor_channel_args_t;

/** @brief The contract, once: X(P, OP_NAME, op number, key_t, value_t, flags). Sides: VALUE R. */
#define CONTRACT_SENSOR_OPERATIONS(X, P) \
  X(P, OP_VALUE, 0x00, sensor_channel_args_t, int32_t, 0)

SYS_DEVICE_CONTRACT_DECLARE(CONTRACT_SENSOR, MODULE_ID_SENSOR)

/** @brief How a channel's reading is. */
typedef enum sys_sensor_state_e : uint8_t {
  SYS_SENSOR_NOT_YET,       /**< Nothing was measured yet: a zeroed reading */
  SYS_SENSOR_OK,            /**< `value` is the last measurement */
  SYS_SENSOR_NO_ANSWER,     /**< The sensor is not there, or stopped answering */
  SYS_SENSOR_BAD_DATA,      /**< The last measurement came damaged */
  SYS_SENSOR_OUT_OF_RANGE,  /**< There is nothing the sensor can measure (no echo) */
} sys_sensor_state_e;

/** @brief The last reading of a channel, as a driver keeps it. */
typedef struct {
  int32_t value;  /**< In thousandths of the channel's unit, when `state` is SYS_SENSOR_OK */
  sys_sensor_state_e state;
} sys_sensor_reading_t;

/**
 * @brief VALUE's answer from the readings a driver keeps: the value, or the error that says why there is none.
 * @param[in]  readings One for each channel
 * @param[in]  count    How many channels there are
 * @param[in]  id       The sensor's device ID, for the errors
 * @param[in]  channel  The channel asked for
 * @param[out] value    The channel's value
 * @return ERR_SENSOR_BAD_CHANNEL, ERR_SENSOR_NO_VALUE, ERR_SENSOR_NO_ANSWER, ERR_SENSOR_BAD_DATA or ERR_SENSOR_OUT_OF_RANGE
 */
static inline MUST_USE err_h sys_sensor_answer(const sys_sensor_reading_t* readings, uint8_t count, uint8_t id, uint8_t channel,
                                               int32_t* value) {
  ERR_CHECK(channel < count, ERR_SENSOR_BAD_CHANNEL, .id = id, .channel = channel, .count = count);
  const sys_sensor_reading_t* r = &readings[channel];
  ERR_CHECK(r->state != SYS_SENSOR_NOT_YET, ERR_SENSOR_NO_VALUE, .id = id, .channel = channel);
  ERR_CHECK(r->state != SYS_SENSOR_BAD_DATA, ERR_SENSOR_BAD_DATA, .id = id, .channel = channel);
  ERR_CHECK(r->state != SYS_SENSOR_OUT_OF_RANGE, ERR_SENSOR_OUT_OF_RANGE, .id = id, .channel = channel);
  ERR_CHECK(r->state == SYS_SENSOR_OK, ERR_SENSOR_NO_ANSWER, .id = id, .channel = channel);
  *value = r->value;
  return NULL;
}

#ifdef __cplusplus
}
#endif
