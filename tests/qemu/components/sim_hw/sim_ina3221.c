/**
 * @file sim_ina3221.c
 * @brief The INA3221: three channels of voltage and current, two alert lines, as a chip on the simulated I2C bus. What its driver uses of the datasheet, no more.
 */
#include <string.h>

#include "sim_i2c.h"

#define INA_CHANNELS   3u
#define INA_CONFIG     0u
#define INA_SHUNT_1    1u
#define INA_BUS_1      2u
#define INA_CRITICAL_1 7u
#define INA_WARNING_1  8u
#define INA_MASK       15u
#define INA_CONFIG_DEF 0x7127u
#define INA_LIMIT_DEF  0x7FF8u
#define INA_CEN        (1u << 10)
#define INA_WEN        (1u << 11)
#define INA_FLAGS      0x03F8u  // the critical flags, the sum, the warning flags
#define INA_CODE_MAX   4095
#define INA_CFG_INV    6u  // offsets in the create struct
#define INA_CFG_SHUNT  7u

static void ina_lines(sim_chip_t* c) {
  sim_pin_drive(c->line[0], false, (c->w[INA_MASK] >> 7 & 7u) == 0);
  sim_pin_drive(c->line[1], false, (c->w[INA_MASK] >> 3 & 7u) == 0);
}

static void ina_reset(sim_chip_t* c) {
  memset(c->w, 0, sizeof(c->w));
  c->w[INA_CONFIG] = INA_CONFIG_DEF;
  for (size_t ch = 0; ch < INA_CHANNELS; ch++) {
    c->w[INA_CRITICAL_1 + 2 * ch] = c->w[INA_WARNING_1 + 2 * ch] = INA_LIMIT_DEF;
  }
  ina_lines(c);
}

static uint16_t ina_code(int64_t steps) {
  const int64_t code = steps < -INA_CODE_MAX ? -INA_CODE_MAX : steps > INA_CODE_MAX ? INA_CODE_MAX : steps;
  return (uint16_t)((uint16_t)(int16_t)code << 3);
}

/** @brief The readings of what the user set; powered down, they stay as they were. */
static void ina_convert(sim_chip_t* c) {
  const uint16_t mode = c->w[INA_CONFIG] & 7u;
  for (size_t ch = 0; ch < INA_CHANNELS; ch++) {
    const int64_t uV = (int64_t)c->in[INA_CHANNELS + ch]->value * c->state[0] * (c->state[1] >> ch & 1u ? -1 : 1);
    c->w[INA_SHUNT_1 + 2 * ch] = mode & 1u ? ina_code(uV / 40) : c->w[INA_SHUNT_1 + 2 * ch];
    c->w[INA_BUS_1 + 2 * ch] = mode & 2u ? ina_code(c->in[ch]->value / 8) : c->w[INA_BUS_1 + 2 * ch];
  }
}

/**
 * @brief One round of conversions, and the limits: a latched flag stays until MASK is read, the others follow. Only a
 * round sets a flag, as in the chip: one set by a read of the driver's would answer each alert with the next, for ever.
 */
static void ina_step(sim_chip_t* c) {
  if ((c->w[INA_CONFIG] & 7u) == 0) {
    return;
  }
  ina_convert(c);
  uint16_t over = 0;
  for (size_t ch = 0; ch < INA_CHANNELS; ch++) {
    const int16_t shunt = (int16_t)c->w[INA_SHUNT_1 + 2 * ch];
    over |= shunt > (int16_t)c->w[INA_CRITICAL_1 + 2 * ch] ? 1u << (9u - ch) : 0u;
    over |= shunt > (int16_t)c->w[INA_WARNING_1 + 2 * ch] ? 1u << (5u - ch) : 0u;
  }
  const uint16_t latched = (uint16_t)((c->w[INA_MASK] & INA_CEN ? 0x0380u : 0u) | (c->w[INA_MASK] & INA_WEN ? 0x0038u : 0u));
  const uint16_t kept = c->w[INA_MASK] & (uint16_t)~(INA_FLAGS & ~latched);
  c->w[INA_MASK] = (uint16_t)(kept | over);
  ina_lines(c);
}

static void ina_attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_voltage = {SIM_INPUT, "V", 1000, 0, 26000, 0};
  static const sim_desc_t k_current = {SIM_INPUT, "A", 1000, -100000, 100000, 0};
  c->line[0] = sim_cfg_pin(cfg, 2);
  c->line[1] = sim_cfg_pin(cfg, 4);
  c->state[0] = sim_cfg_u16(cfg, INA_CFG_SHUNT);
  c->state[1] = cfg[INA_CFG_INV];
  for (unsigned ch = 0; ch < INA_CHANNELS; ch++) {
    c->in[ch] = sim_ctl_n(c->device, "voltage", "Voltage", ch + 1u, &k_voltage, NULL, NULL);
    c->in[INA_CHANNELS + ch] = sim_ctl_n(c->device, "current", "Current", ch + 1u, &k_current, NULL, NULL);
  }
  if (fresh) {
    ina_reset(c);
  }
  ina_lines(c);
}

static void ina_write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->reg = w[0] & 0x0Fu;
  if (n < 3) {
    return;
  }
  const uint16_t value = (uint16_t)(w[1] << 8 | w[2]);
  if (c->reg == INA_CONFIG && value & 0x8000u) {
    ina_reset(c);
  } else if (c->reg == INA_MASK) {
    c->w[INA_MASK] = (uint16_t)((value & ~INA_FLAGS) | (c->w[INA_MASK] & INA_FLAGS));
  } else {
    c->w[c->reg] = value;
  }
  if (c->reg == INA_CONFIG) {
    ina_step(c);  // the first readings: the driver may ask before the next round
  }
}

static void ina_read(sim_chip_t* c, uint8_t* r, size_t n) {
  if (c->reg >= INA_SHUNT_1 && c->reg < INA_CRITICAL_1) {
    ina_convert(c);  // what the user set a moment ago
  }
  sim_read_be16(c->w[c->reg], r, n);
  if (c->reg == INA_MASK) {
    c->w[INA_MASK] &= (uint16_t)~INA_FLAGS;
    ina_lines(c);
  }
}

SIM_MODEL_DEFINE(0x0044, ina_attach, ina_write, ina_read, ina_step)
