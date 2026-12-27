/**
 * @file sim_lm75.c
 * @brief The LM75 on the simulated board: its registers, and the temperature a user sets. What the driver uses, no more.
 *
 * It is built into an image of its own that only a simulated board takes. A model has no variables of its own either: what it
 * remembers is in `c` (r: registers of 8 bits, w: of 16 bits, state: anything else).
 */
#include "sim_package.h"

#define REG_TEMPERATURE 0x00u
#define REG_CONFIG      0x01u
#define CONFIG_SHUTDOWN 0x01u

/** @brief A device of this type was made: what the user sees of it. `fresh`: the chip has just been put on the bus. */
static void attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_temperature = {SIM_INPUT, "°C", 1000, -55000, 125000, 21000};  // unit, scale, from, to, at first
  c->in[0] = sim_ctl(c->device, "temperature", "Temperature", &k_temperature, NULL, NULL);
}

/** @brief The bytes of a write: the register's number, then what goes into it. */
static void write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->reg = w[0] & 3u;
  if (c->reg == REG_CONFIG && n > 1) {
    c->r[REG_CONFIG] = w[1];
  }
}

/** @brief The bytes of a read: 9 bits of 0.5 degrees, at the top of the register. In shutdown the last reading stays. */
static void read(sim_chip_t* c, uint8_t* r, size_t n) {
  if (c->reg == REG_CONFIG) {
    r[0] = c->r[REG_CONFIG];
    return;
  }
  if ((c->r[REG_CONFIG] & CONFIG_SHUTDOWN) == 0) {
    c->w[REG_TEMPERATURE] = (uint16_t)(c->in[0]->value / 500 * 128);
  }
  sim_read_be16(c->w[REG_TEMPERATURE], r, n);
}

SIM_MODEL_DEFINE(0x4445, attach, write, read, NULL)  // NULL: it does nothing by itself (a step every 10 ms)
