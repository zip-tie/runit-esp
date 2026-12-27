/**
 * @file sim_pca9685.c
 * @brief The PCA9685: 16 PWM outputs, as a chip on the simulated I2C bus. What its driver uses of the datasheet, no more.
 */
#include "sim_i2c.h"

#define PCA_CHANNELS  16u
#define PCA_MODE1     0x00u
#define PCA_LED_0     0x06u
#define PCA_ALL_LED   0xFAu  // written: the same register of every channel, up to PRE_SCALE
#define PCA_PRESCALE  0xFEu
#define PCA_SLEEP     0x10u
#define PCA_AI        0x20u
#define PCA_FULL      0x10u
#define PCA_FREQUENCY PCA_CHANNELS  // its place in out[], after the channels

static void pca_show(sim_chip_t* c) {
  const bool asleep = c->r[PCA_MODE1] & PCA_SLEEP;
  for (size_t ch = 0; ch < PCA_CHANNELS; ch++) {
    const uint8_t* led = &c->r[PCA_LED_0 + 4 * ch];
    const uint32_t on = (uint32_t)(led[0] | (led[1] & 0x0Fu) << 8);
    const uint32_t off = (uint32_t)(led[2] | (led[3] & 0x0Fu) << 8);
    uint32_t counts = (off - on) & 0x0FFFu;
    counts = led[3] & PCA_FULL ? 0u : led[1] & PCA_FULL ? 4096u : counts;
    sim_ctl_show(c->out[ch], asleep ? 0 : (int32_t)((counts * 1000u + 2048u) / 4096u));
  }
  sim_ctl_show(c->out[PCA_FREQUENCY], (int32_t)(25000000u / 4096u / (c->r[PCA_PRESCALE] + 1u)));
}

static void pca_attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  (void)cfg;
  for (unsigned ch = 0; ch < PCA_CHANNELS; ch++) {
    c->out[ch] = sim_ctl_n(c->device, "duty", "Channel", ch, &sim_duty, NULL, NULL);
  }
  c->out[PCA_FREQUENCY] = sim_ctl(c->device, "frequency", "Frequency", &sim_frequency, NULL, NULL);
  if (fresh) {
    c->r[PCA_MODE1] = PCA_SLEEP | 1u;
    c->r[PCA_PRESCALE] = 0x1E;
    for (size_t ch = 0; ch < PCA_CHANNELS; ch++) {
      c->r[PCA_LED_0 + 4 * ch + 3] = PCA_FULL;
    }
  }
  pca_show(c);
}

static void pca_write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->reg = w[0];
  for (size_t i = 1; i < n; i++) {
    if (c->reg >= PCA_ALL_LED && c->reg < PCA_PRESCALE) {
      for (size_t ch = 0; ch < PCA_CHANNELS; ch++) {
        c->r[PCA_LED_0 + 4 * ch + (c->reg - PCA_ALL_LED)] = w[i];
      }
    } else {
      c->r[c->reg] = w[i];
    }
    c->reg = (uint8_t)(c->reg + (c->r[PCA_MODE1] & PCA_AI ? 1u : 0u));
  }
  pca_show(c);
}

static void pca_read(sim_chip_t* c, uint8_t* r, size_t n) {
  for (size_t i = 0; i < n; i++) {
    r[i] = c->r[(uint8_t)(c->reg + (c->r[PCA_MODE1] & PCA_AI ? i : 0u))];
  }
}

SIM_MODEL_DEFINE(0x0041, pca_attach, pca_write, pca_read, NULL)
