/**
 * @file sim_ap33772s.c
 * @brief The AP33772S: a USB-C charger's profiles, the voltage it gives and the current it is asked for, as a chip on the simulated I2C bus. What its driver uses of the datasheet, no more.
 */
#include <string.h>

#include "sim_i2c.h"

#define AP_STATUS    0x01u
#define AP_MASK      0x02u
#define AP_SYSTEM    0x06u
#define AP_VOLTAGE   0x11u
#define AP_CURRENT   0x12u
#define AP_PDOS      0x20u
#define AP_REQUEST   0x31u
#define AP_NEW_PDO   (1u << 2)
#define AP_OUTPUT_ON 0x12u
#define AP_IN_FAULTS 2u  // in[]: the charger, the current, then the faults

/** @brief A charger's offers: 5, 9, 15 V at 3 A, 20 V at 5 A, and 3.3 to 21 V at 5 A in 100 mV steps (PPS). */
static const uint16_t k_ap_pdo[] = {50u | 8u << 10, 90u | 8u << 10, 150u | 8u << 10, 200u | 15u << 10,
                                    210u | 1u << 8 | 15u << 10 | 1u << 14};
static const sim_fault_t k_ap_faults[] = {{"undervoltage", "Undervoltage", 1u << 3},
                                      {"overvoltage", "Overvoltage", 1u << 4},
                                      {"overcurrent", "Overcurrent", 1u << 5},
                                      {"overheating", "Overheating", 1u << 6}};
#define AP_FAULTS (sizeof(k_ap_faults) / sizeof(k_ap_faults[0]))

static void ap_show(sim_chip_t* c) {
  const bool there = c->in[0]->value != 0;
  sim_ctl_show(c->out[0], there ? (int32_t)c->state[0] : 0);
  sim_ctl_show(c->out[1], there && c->r[AP_SYSTEM] == AP_OUTPUT_ON);
  sim_pin_drive(c->line[0], false, (c->r[AP_STATUS] & c->r[AP_MASK]) != 0);  // INT is high while an event waits
}

/** @brief A fault trips once, when its switch goes on: the output goes off. */
static void ap_fault(void* ctx, sim_ctl_t* ctl) {
  sim_chip_t* c = ctx;
  if (ctl->value != 0) {
    c->r[AP_STATUS] |= sim_faults_on(c, k_ap_faults, AP_FAULTS, AP_IN_FAULTS);
    c->r[AP_SYSTEM] = 0x11u;
  }
  ap_show(c);
}

static void ap_charger(void* ctx, sim_ctl_t* ctl) {
  sim_chip_t* c = ctx;
  c->r[AP_STATUS] |= AP_NEW_PDO;
  c->state[0] = ctl->value != 0 ? 5000u : 0u;  // a charger starts at 5 V
  ap_show(c);
}

static void ap_attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_charger = {SIM_SWITCH, "", 1, 0, 1, 1};
  static const sim_desc_t k_current = {SIM_INPUT, "A", 1000, 0, 5000, 0};
  static const sim_desc_t k_voltage = {SIM_OUTPUT, "V", 1000, 0, 28000, 0};
  c->line[0] = sim_cfg_pin(cfg, 2);
  c->in[0] = sim_ctl(c->device, "charger", "Charger", &k_charger, ap_charger, c);
  c->in[1] = sim_ctl(c->device, "current", "Current", &k_current, NULL, NULL);
  sim_faults_show(c, k_ap_faults, AP_FAULTS, AP_IN_FAULTS, ap_fault);
  c->out[0] = sim_ctl(c->device, "voltage", "Voltage", &k_voltage, NULL, NULL);
  c->out[1] = sim_ctl(c->device, "output", "Output on", &sim_level_out, NULL, NULL);
  if (fresh) {
    c->state[0] = 5000;
    c->r[AP_SYSTEM] = AP_OUTPUT_ON;
  }
  ap_show(c);
}

static void ap_write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->reg = w[0];
  if (c->reg == AP_REQUEST && n >= 3) {
    const uint16_t rdo = (uint16_t)(w[1] | w[2] << 8);
    const size_t slot = rdo >> 12;
    if (c->in[0]->value != 0 && slot >= 1 && slot <= sizeof(k_ap_pdo) / sizeof(k_ap_pdo[0])) {
      const uint16_t pdo = k_ap_pdo[slot - 1];
      c->state[0] = (pdo >> 14 & 1u ? rdo & 0xFFu : pdo & 0xFFu) * 100u;
      c->r[AP_SYSTEM] = AP_OUTPUT_ON;  // a protection holds the output off until the next request
    }
  } else if ((c->reg == AP_MASK || c->reg == AP_SYSTEM) && n >= 2) {
    c->r[c->reg] = w[1];
  }
  ap_show(c);
}

static void ap_read(sim_chip_t* c, uint8_t* r, size_t n) {
  const bool there = c->in[0]->value != 0;
  uint8_t all[26] = {c->r[c->reg]};  // the longest answer: 13 profiles of two bytes
  if (c->reg == AP_VOLTAGE) {
    all[0] = (uint8_t)(c->out[0]->value / 80);
    all[1] = (uint8_t)((c->out[0]->value / 80) >> 8);
  } else if (c->reg == AP_CURRENT) {
    all[0] = (uint8_t)(c->out[1]->value != 0 ? c->in[1]->value / 24 : 0);
  } else if (c->reg == AP_PDOS) {
    memset(all, 0, sizeof(all));
    for (size_t i = 0; there && i < sizeof(k_ap_pdo) / sizeof(k_ap_pdo[0]); i++) {
      all[2 * i] = (uint8_t)k_ap_pdo[i];
      all[2 * i + 1] = (uint8_t)(k_ap_pdo[i] >> 8);
    }
  }
  memset(r, 0, n);
  memcpy(r, all, n < sizeof(all) ? n : sizeof(all));
  if (c->reg == AP_STATUS) {
    c->r[AP_STATUS] = 0;
    ap_show(c);
  }
}

SIM_MODEL_DEFINE(0x0045, ap_attach, ap_write, ap_read, NULL)
