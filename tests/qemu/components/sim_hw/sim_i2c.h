/**
 * @file sim_i2c.h
 * @brief A chip on the simulated I2C bus: what the bus (sim_i2c.c) and the chips' models (sim_chips.c) share.
 */
#pragma once

#include "sim.h"

#define SIM_CHIP_CTLS 26u  // the most controls a chip has: the TCA6424A's 24 pins

typedef struct sim_chip_s sim_chip_t;

/** @brief A chip's behaviour. Everything runs under the lock of the simulation. */
typedef struct {
  uint16_t type;                           /**< The type of the device whose driver talks to it */
  /** The driver attached: its lines and controls. `fresh`: the chip has just been put on the bus, its registers are 0 */
  void (*attach)(sim_chip_t* c, const uint8_t* cfg, bool fresh);
  /** The bytes of a write, after the address. */
  void (*write)(sim_chip_t* c, const uint8_t* w, size_t n);
  /** The bytes of a read: `r` to fill. */
  void (*read)(sim_chip_t* c, uint8_t* r, size_t n);
  /** What it does by itself every 10 ms (a conversion); NULL for nothing. */
  void (*step)(sim_chip_t* c);
} sim_model_t;

/** @brief A chip on a bus. It stays there, registers and all, when its device is removed, as a soldered one does. */
struct sim_chip_s {
  const sim_model_t* model;  /**< NULL: a free row */
  uint8_t port;
  uint8_t addr;
  uint8_t device;            /**< The device attached to it, SYS_DEVICE_ID_NONE for none */
  uint8_t reg;               /**< The register pointer */
  uint8_t r[256];            /**< The registers, or their first byte's place: each model's own layout */
  uint16_t w[32];            /**< Registers of 16 bits */
  sys_io_pin_t line[2];      /**< The pins its lines go to (an alert) */
  sim_ctl_t* in[SIM_CHIP_CTLS];
  sim_ctl_t* out[SIM_CHIP_CTLS];
  uint32_t state[4];         /**< The model's own */
};

/** @brief The model for a device type; a register file that keeps what is written when the type is not known. */
const sim_model_t* sim_model(uint16_t type);
