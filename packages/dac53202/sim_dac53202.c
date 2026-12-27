/**
 * @file sim_dac53202.c
 * @brief The DAC53202: two analog outputs, as a chip on the simulated I2C bus. What its driver uses of the datasheet, no more.
 */
#include "sim_package.h"

#define DAC_1_DATA  0x19u
#define DAC_0_DATA  0x1Cu
#define DAC_COMMON  0x1Fu
#define DAC_VDD_MV  3300u

static void dac_show(sim_chip_t* c) {
  const uint16_t common = c->w[DAC_COMMON];
  const uint32_t code[2] = {c->w[DAC_0_DATA] >> 6, c->w[DAC_1_DATA] >> 6};
  const bool off[2] = {(common & 0x0C00u) != 0, (common & 0x0006u) != 0};  // the VOUT power-down fields
  for (size_t ch = 0; ch < 2; ch++) {
    sim_ctl_show(c->out[ch], off[ch] ? 0 : (int32_t)((code[ch] * DAC_VDD_MV + 511u) / 1023u));
  }
}

static void dac_attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_voltage = {SIM_OUTPUT, "V", 1000, 0, (int32_t)DAC_VDD_MV, 0};
  (void)cfg;
  for (unsigned ch = 0; ch < 2; ch++) {
    c->out[ch] = sim_ctl_n(c->device, "output", "Output", ch, &k_voltage, NULL, NULL);
  }
  if (fresh) {
    c->w[DAC_COMMON] = 0x0FFF;  // everything powered down
  }
  dac_show(c);
}

static void dac_write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->reg = w[0] & 0x1Fu;
  if (n >= 3) {
    c->w[c->reg] = (uint16_t)(w[1] << 8 | w[2]);
    dac_show(c);
  }
}

static void dac_read(sim_chip_t* c, uint8_t* r, size_t n) {
  sim_read_be16(c->w[c->reg], r, n);
}

SIM_MODEL_DEFINE(0x0046, dac_attach, dac_write, dac_read, NULL)
