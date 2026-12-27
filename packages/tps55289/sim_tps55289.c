/**
 * @file sim_tps55289.c
 * @brief The TPS55289: a voltage regulator, as a chip on the simulated I2C bus. What its driver uses of the datasheet, no more.
 */
#include "sim_package.h"

#define TPS_REF       0x00u
#define TPS_LIMIT     0x02u
#define TPS_VOUT_FS   0x04u
#define TPS_CDC       0x05u
#define TPS_MODE      0x06u
#define TPS_STATUS    0x07u
#define TPS_OE        0x80u
#define TPS_FAULTS_AT 0u

static const sim_fault_t k_tps_faults[] = {{"overvoltage", "Overvoltage", 0x20u},
                                       {"overcurrent", "Overcurrent", 0x40u},
                                       {"short", "Short circuit", 0x80u}};
#define TPS_FAULTS (sizeof(k_tps_faults) / sizeof(k_tps_faults[0]))

static void tps_show(sim_chip_t* c) {
  static const uint32_t k_step_100uV[4] = {25, 50, 75, 100};
  static const uint32_t k_min_mV[4] = {200, 400, 600, 800};
  const uint8_t ratio = c->r[TPS_VOUT_FS] & 3u;
  const uint32_t ref = (uint32_t)(c->r[TPS_REF] | c->r[TPS_REF + 1] << 8) & 0x07FFu;
  const bool on = c->r[TPS_MODE] & TPS_OE;
  sim_ctl_show(c->out[0], on ? (int32_t)(k_min_mV[ratio] + ref * k_step_100uV[ratio] / 10u) : 0);
  sim_ctl_show(c->out[1], c->r[TPS_LIMIT] & 0x80u ? (c->r[TPS_LIMIT] & 0x7Fu) * 50 : 0);  // 0.5 mV steps over 10 mOhm
  sim_pin_drive(c->line[0], false, (c->r[TPS_STATUS] & c->r[TPS_CDC] & 0xE0u) == 0);
}

static void tps_fault(void* ctx, sim_ctl_t* ctl) {
  sim_chip_t* c = ctx;
  if (ctl->value != 0 && c->r[TPS_MODE] & TPS_OE) {
    c->r[TPS_STATUS] |= sim_faults_on(c, k_tps_faults, TPS_FAULTS, TPS_FAULTS_AT);
  }
  tps_show(c);
}

static void tps_attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_voltage = {SIM_OUTPUT, "V", 1000, 0, 22000, 0};
  static const sim_desc_t k_limit = {SIM_OUTPUT, "A", 1000, 0, 6350, 0};
  c->line[0] = sim_cfg_pin(cfg, 2);
  sim_faults_show(c, k_tps_faults, TPS_FAULTS, TPS_FAULTS_AT, tps_fault);
  c->out[0] = sim_ctl(c->device, "voltage", "Voltage", &k_voltage, NULL, NULL);
  c->out[1] = sim_ctl(c->device, "limit", "Current limit", &k_limit, NULL, NULL);
  if (fresh) {
    c->r[TPS_VOUT_FS] = 0x03;
    c->r[TPS_CDC] = 0xE0;
    c->r[TPS_MODE] = 0x20;
  }
  tps_show(c);
}

static void tps_write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->reg = w[0] & 7u;
  for (size_t i = 1; i < n; i++) {
    c->r[(c->reg + i - 1) & 7u] = w[i];
  }
  tps_show(c);
}

static void tps_read(sim_chip_t* c, uint8_t* r, size_t n) {
  for (size_t i = 0; i < n; i++) {
    const uint8_t reg = (c->reg + i) & 7u;
    r[i] = c->r[reg];
    if (reg == TPS_STATUS) {
      c->r[TPS_STATUS] = 0;
      tps_show(c);
    }
  }
}

SIM_MODEL_DEFINE(0x0043, tps_attach, tps_write, tps_read, NULL)
