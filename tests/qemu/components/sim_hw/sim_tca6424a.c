/**
 * @file sim_tca6424a.c
 * @brief The TCA6424A: 24 pins and an interrupt line, as a chip on the simulated I2C bus. What its driver uses of the datasheet, no more.
 */
#include <string.h>

#include "sim_i2c.h"

#define TCA_PINS     24u
#define TCA_OUTPUT   0x04u
#define TCA_POLARITY 0x08u
#define TCA_CONFIG   0x0Cu

static uint32_t tca_port(const sim_chip_t* c, uint8_t reg) {
  return (uint32_t)c->r[reg] | (uint32_t)c->r[reg + 1] << 8 | (uint32_t)c->r[reg + 2] << 16;
}

/** @brief The level on every pin: an output's latch, an input's line. */
static uint32_t tca_levels(const sim_chip_t* c) {
  const uint32_t inputs = tca_port(c, TCA_CONFIG);
  uint32_t levels = tca_port(c, TCA_OUTPUT) & ~inputs;
  for (size_t p = 0; p < TCA_PINS; p++) {
    levels |= inputs >> p & 1u && c->in[p]->value != 0 ? 1u << p : 0u;
  }
  return levels;
}

/** @brief INT is low while an input differs from what was read last. */
static void tca_line(sim_chip_t* c) {
  sim_pin_drive(c->line[0], false, ((tca_levels(c) ^ c->state[0]) & tca_port(c, TCA_CONFIG)) == 0);
}

static void tca_changed(void* ctx, sim_ctl_t* ctl) {
  (void)ctl;
  tca_line(ctx);
}

/** @brief The pins as their direction has them: `state[1]` is the one shown now, one bit per input. */
static void tca_show(sim_chip_t* c, bool all) {
  const uint32_t inputs = tca_port(c, TCA_CONFIG);
  const uint32_t turned = all ? 0xFFFFFFu : inputs ^ c->state[1];
  c->state[1] = inputs;
  for (uint8_t p = 0; p < TCA_PINS; p++) {
    const bool input = inputs >> p & 1u;
    if (turned >> p & 1u) {
      c->in[p] = sim_pin((sys_io_pin_t){.device = c->device, .pin = p}, false, "Pin",
                         input ? &sim_level_in : &sim_level_out, input ? tca_changed : NULL, c);
    }
    if (!input) {
      sim_ctl_show(c->in[p], (int32_t)(tca_port(c, TCA_OUTPUT) >> p & 1u));
    }
  }
}

static void tca_attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  c->line[0] = sim_cfg_pin(cfg, 2);
  if (fresh) {
    memset(&c->r[TCA_OUTPUT], 0xFF, 3);
    memset(&c->r[TCA_CONFIG], 0xFF, 3);
  }
  tca_show(c, true);
  tca_line(c);
}

/** @brief The register after `reg`: within its port group when the pointer has bit 7. */
static uint8_t tca_next(uint8_t reg, size_t i) {
  return reg & 0x80u ? (uint8_t)((reg & 0x7Cu) + ((reg & 3u) + i) % 3u) : (uint8_t)(reg & 0x7Fu);
}

static void tca_write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->reg = w[0];
  for (size_t i = 1; i < n; i++) {
    const uint8_t reg = tca_next(w[0], i - 1);
    if (reg >= TCA_OUTPUT && reg < TCA_CONFIG + 3u) {
      c->r[reg] = w[i];
    }
  }
  tca_show(c, false);
  tca_line(c);
}

static void tca_read(sim_chip_t* c, uint8_t* r, size_t n) {
  const uint32_t levels = tca_levels(c);
  const uint32_t seen = levels ^ (tca_port(c, TCA_POLARITY) & tca_port(c, TCA_CONFIG));
  bool input_port = false;
  for (size_t i = 0; i < n; i++) {
    const uint8_t reg = tca_next(c->reg, i);
    input_port |= reg < 3u;
    r[i] = reg < 3u ? (uint8_t)(seen >> (8u * reg)) : c->r[reg];
  }
  if (input_port) {
    c->state[0] = levels;
    tca_line(c);
  }
}

SIM_MODEL_DEFINE(0x0042, tca_attach, tca_write, tca_read, NULL)
