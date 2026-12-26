/**
 * @file sim_chips.c
 * @brief The chips on the simulated I2C bus: their registers as the datasheets and the drivers have them, what a user sets
 * on their inputs and what their outputs do. Only what the firmware's drivers use is modelled.
 */
#include <string.h>

#include "sim_i2c.h"

/** @brief A 16-bit value of a create struct, little-endian. */
static uint16_t cfg_u16(const uint8_t* cfg, size_t at) {
  return (uint16_t)(cfg[at] | cfg[at + 1] << 8);
}

/** @brief A 16-bit register of `w`, high byte first (the INA3221, the DAC53202). */
static void read_be16(const uint16_t value, uint8_t* r, size_t n) {
  for (size_t i = 0; i < n; i++) {
    r[i] = (uint8_t)(i % 2 == 0 ? value >> 8 : value);
  }
}

/* ---- INA3221: three channels of voltage and current, two alert lines ---- */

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
  c->state[0] = cfg_u16(cfg, INA_CFG_SHUNT);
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
  read_be16(c->w[c->reg], r, n);
  if (c->reg == INA_MASK) {
    c->w[INA_MASK] &= (uint16_t)~INA_FLAGS;
    ina_lines(c);
  }
}

/* ---- ADS7128: eight analog inputs with a window comparator each ---- */

#define ADS_CHANNELS   8u
#define ADS_GENERAL    0x01u
#define ADS_DATA       0x02u
#define ADS_OPMODE     0x04u
#define ADS_SEQUENCE   0x10u
#define ADS_MANUAL_CH  0x11u
#define ADS_AUTO_CH    0x12u
#define ADS_ALERT_CH   0x14u
#define ADS_FLAG       0x18u
#define ADS_HIGH_FLAG  0x1Au
#define ADS_LOW_FLAG   0x1Cu
#define ADS_REGION     0x1Eu
#define ADS_WINDOW_0   0x20u
#define ADS_RECENT_0   0xA0u
#define ADS_CODE_MAX   4095u
#define ADS_CFG_SCALE  4u

static uint16_t ads_code(const sim_chip_t* c, size_t ch) {
  const uint32_t full = c->state[0] != 0 ? c->state[0] : 1u;
  return (uint16_t)(((uint64_t)c->in[ch]->value * ADS_CODE_MAX + full / 2u) / full);
}

static void ads_line(sim_chip_t* c) {
  c->r[ADS_FLAG] = c->r[ADS_HIGH_FLAG] | c->r[ADS_LOW_FLAG];
  sim_pin_drive(c->line[0], false, (c->r[ADS_FLAG] & c->r[ADS_ALERT_CH]) == 0);
}

static void ads_reset(sim_chip_t* c) {
  memset(c->r, 0, sizeof(c->r));
  memset(c->w, 0, sizeof(c->w));
  for (size_t ch = 0; ch < ADS_CHANNELS; ch++) {
    c->r[ADS_WINDOW_0 + 4 * ch] = 0xF0;  // no high limit
    c->r[ADS_WINDOW_0 + 4 * ch + 1] = 0xFF;
  }
  ads_line(c);
}

/** @brief The sequencer: every channel converted, its latest result kept, its window checked. */
static void ads_step(sim_chip_t* c) {
  if ((c->r[ADS_SEQUENCE] & 0x10u) == 0 || (c->r[ADS_OPMODE] & 0x20u) == 0) {
    return;
  }
  for (size_t ch = 0; ch < ADS_CHANNELS; ch++) {
    if ((c->r[ADS_AUTO_CH] >> ch & 1u) == 0) {
      continue;
    }
    const uint16_t code = ads_code(c, ch);
    const uint8_t* win = &c->r[ADS_WINDOW_0 + 4 * ch];
    const uint16_t high = (uint16_t)(win[1] << 4 | win[0] >> 4);
    const uint16_t low = (uint16_t)(win[3] << 4 | win[2] >> 4);
    if (c->r[ADS_GENERAL] & 0x20u) {
      c->r[ADS_RECENT_0 + 2 * ch] = (uint8_t)(code << 4);
      c->r[ADS_RECENT_0 + 2 * ch + 1] = (uint8_t)(code >> 4);
    }
    const bool in_band = c->r[ADS_REGION] >> ch & 1u;
    const bool over = in_band ? code > high && code < low : code > high;
    const bool under = !in_band && code < low;
    c->w[ch] = over || under ? (uint16_t)(c->w[ch] + 1u) : 0;  // so many in a row
    if ((c->r[ADS_GENERAL] & 0x10u) && c->w[ch] > (win[2] & 0x0Fu)) {
      c->r[over ? ADS_HIGH_FLAG : ADS_LOW_FLAG] |= (uint8_t)(1u << ch);
      c->w[ch] = (uint16_t)(win[2] & 0x0Fu);
    }
  }
  ads_line(c);
}

static void ads_attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static sim_desc_t s_voltage[8];  // the full scale is the board's: one description per address
  c->line[0] = sim_cfg_pin(cfg, 2);
  c->state[0] = cfg_u16(cfg, ADS_CFG_SCALE);
  sim_desc_t* d = &s_voltage[c->addr & 7u];
  *d = (sim_desc_t){SIM_INPUT, "V", 1000, 0, (int32_t)c->state[0], 0};
  for (uint8_t ch = 0; ch < ADS_CHANNELS; ch++) {
    c->in[ch] = sim_pin((sys_io_pin_t){.device = c->device, .pin = ch}, true, "Channel", d, NULL, NULL);
  }
  if (fresh) {
    ads_reset(c);
  }
  ads_line(c);
}

/** @brief [opcode][register][data...]: a write of one register or more, or the register a read starts at. */
static void ads_write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->state[1] = w[0] == 0x30u || w[0] == 0x10u;  // the next read is of registers, else of a conversion
  if (n < 2) {
    return;
  }
  c->reg = w[1];
  for (size_t i = 2; i < n && !c->state[1]; i++) {
    const uint8_t reg = (uint8_t)(w[1] + i - 2);
    if (reg == ADS_HIGH_FLAG || reg == ADS_LOW_FLAG) {
      c->r[reg] &= (uint8_t)~w[i];  // a one clears
    } else {
      c->r[reg] = w[i];
    }
    if (reg == ADS_GENERAL && w[i] & 1u) {
      ads_reset(c);
    }
  }
  ads_line(c);
}

static void ads_read(sim_chip_t* c, uint8_t* r, size_t n) {
  if (!c->state[1]) {
    const uint8_t ch = c->r[ADS_MANUAL_CH] & 7u;
    const uint16_t frame = (uint16_t)(ads_code(c, ch) << 4 | (c->r[ADS_DATA] & 0x10u ? ch : 0u));
    read_be16(frame, r, n);
    return;
  }
  if (c->reg >= ADS_RECENT_0) {
    ads_step(c);
  }
  for (size_t i = 0; i < n; i++) {
    r[i] = c->r[(uint8_t)(c->reg + i)];
  }
}

/* ---- TCA6424A: 24 pins and an interrupt line ---- */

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

/* ---- PCA9685: 16 PWM outputs ---- */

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

/* ---- DAC53202: two analog outputs ---- */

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
  read_be16(c->w[c->reg], r, n);
}

/* ---- Protections that a user trips: a switch per fault, latched in the chip until its status is read ---- */

/** @brief One fault of a chip: its key and name, and its bit in the status register. */
typedef struct {
  const char* key;
  const char* name;
  uint8_t bit;
} fault_t;

/** @brief Shows the switches of a chip's faults from in[at] on. */
static void show_faults(sim_chip_t* c, const fault_t* faults, size_t count, size_t at, sim_changed_f on_change) {
  for (size_t i = 0; i < count; i++) {
    c->in[at + i] = sim_ctl(c->device, faults[i].key, faults[i].name, &sim_switch, on_change, c);
  }
}

/** @brief The status bits of the faults whose switch is on. */
static uint8_t faults_on(const sim_chip_t* c, const fault_t* faults, size_t count, size_t at) {
  uint8_t bits = 0;
  for (size_t i = 0; i < count; i++) {
    bits |= c->in[at + i]->value != 0 ? faults[i].bit : 0u;
  }
  return bits;
}

/* ---- AP33772S: a USB-C charger's profiles, the voltage it gives and the current it is asked for ---- */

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
static const fault_t k_ap_faults[] = {{"undervoltage", "Undervoltage", 1u << 3},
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
    c->r[AP_STATUS] |= faults_on(c, k_ap_faults, AP_FAULTS, AP_IN_FAULTS);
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
  show_faults(c, k_ap_faults, AP_FAULTS, AP_IN_FAULTS, ap_fault);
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

/* ---- TPS55289: a voltage regulator ---- */

#define TPS_REF       0x00u
#define TPS_LIMIT     0x02u
#define TPS_VOUT_FS   0x04u
#define TPS_CDC       0x05u
#define TPS_MODE      0x06u
#define TPS_STATUS    0x07u
#define TPS_OE        0x80u
#define TPS_FAULTS_AT 0u

static const fault_t k_tps_faults[] = {{"overvoltage", "Overvoltage", 0x20u},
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
    c->r[TPS_STATUS] |= faults_on(c, k_tps_faults, TPS_FAULTS, TPS_FAULTS_AT);
  }
  tps_show(c);
}

static void tps_attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_voltage = {SIM_OUTPUT, "V", 1000, 0, 22000, 0};
  static const sim_desc_t k_limit = {SIM_OUTPUT, "A", 1000, 0, 6350, 0};
  c->line[0] = sim_cfg_pin(cfg, 2);
  show_faults(c, k_tps_faults, TPS_FAULTS, TPS_FAULTS_AT, tps_fault);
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

/* ---- Any other chip: registers that keep what is written ---- */

static void plain_attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  (void)c, (void)cfg, (void)fresh;
}

static void plain_write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->reg = w[0];
  for (size_t i = 1; i < n; i++) {
    c->r[c->reg++] = w[i];
  }
}

static void plain_read(sim_chip_t* c, uint8_t* r, size_t n) {
  for (size_t i = 0; i < n; i++) {
    r[i] = c->r[c->reg++];
  }
}

const sim_model_t* sim_model(uint16_t type) {
  static const sim_model_t k_models[] = {
      {0x0041, pca_attach, pca_write, pca_read, NULL},     {0x0042, tca_attach, tca_write, tca_read, NULL},
      {0x0043, tps_attach, tps_write, tps_read, NULL},     {0x0044, ina_attach, ina_write, ina_read, ina_step},
      {0x0045, ap_attach, ap_write, ap_read, NULL},        {0x0046, dac_attach, dac_write, dac_read, NULL},
      {0x0047, ads_attach, ads_write, ads_read, ads_step},
  };
  static const sim_model_t k_plain = {0, plain_attach, plain_write, plain_read, NULL};
  for (size_t i = 0; i < sizeof(k_models) / sizeof(k_models[0]); i++) {
    if (k_models[i].type == type) {
      return &k_models[i];
    }
  }
  return &k_plain;
}
