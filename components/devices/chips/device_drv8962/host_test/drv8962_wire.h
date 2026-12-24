/**
 * @file drv8962_wire.h
 * @brief A DRV8962 on two tgpios, as a command creates it (its create struct is the driver's own): IN1..IN4 and
 *        EN1..EN4 are the pins 0..7 of DRV_GPIO, IPROPI1..IPROPI4, nSLEEP, nFAULT and VREF the pins 0..6 of DRV_GPIO2.
 */
#pragma once

#include "iotest.h"
#include "sys_hbridge_contract.h"

#define DRV_GPIO  1u
#define DRV_GPIO2 2u
#define DRV_ID    5u

/** @brief The type and the create struct, as on the wire (device_drv8962.json). */
#define DRV8962_TYPE_ID 0x0049u
typedef struct __attribute__((packed)) {
  uint8_t topology;
  sys_io_pin_t pin[15];
  uint32_t pwm_freq_Hz;
  uint32_t ripropi_ohms[4];
  uint32_t current_limit_mA;
  uint8_t turn_off_at_ocp;
} drv8962_wire_t;

/** @brief The voltage of an IPROPI pin at about 3 A (212 uA/A through 3090 ohms: 3053 mA) and at 0.3 A (305 mA). */
#define IPROPI_3A_MV   2000
#define IPROPI_0A3_MV  200

/** @brief Creates the two tgpios and a DRV8962 with a limit of 1 A. */
static inline void mk_drv8962(uint8_t topology, uint8_t turn_off_at_ocp) {
  mk_gpio(DRV_GPIO, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
  mk_gpio(DRV_GPIO2, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
  drv8962_wire_t cfg = {.topology = topology, .current_limit_mA = 1000, .turn_off_at_ocp = turn_off_at_ocp};
  for (uint8_t i = 0; i < 15; i++) {
    cfg.pin[i] = i < 8 ? pin_of(DRV_GPIO, i) : pin_of(DRV_GPIO2, (uint8_t)(i - 8));
  }
  TEST_ASSERT_NULL(create_raw(DRV_ID, DRV8962_TYPE_ID, 0, &cfg, sizeof cfg));
}

/** @brief The voltage of IPROPI `n` (0..3). */
static inline void ipropi_mV(uint8_t n, int32_t mV) {
  tgpio_pins[DRV_GPIO2][n].mV = mV;
}

/** @brief The PWM duty of IN `n` (0..3). */
static inline uint32_t in_duty(uint8_t n) {
  return tgpio_pins[DRV_GPIO][n].duty;
}

static inline err_h drive(uint8_t channel, int16_t steps) {
  return SYS_DEVICE_SET(DRV_ID, CONTRACT_HBRIDGE, OP_DRIVE, .channel = channel, .drive = steps);
}
