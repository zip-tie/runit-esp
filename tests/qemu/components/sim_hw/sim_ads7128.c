/**
 * @file sim_ads7128.c
 * @brief The ADS7128: eight analog inputs with a window comparator each, as a chip on the simulated I2C bus. What its driver uses of the datasheet, no more.
 */
#include <string.h>

#include "sim_i2c.h"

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
  c->state[0] = sim_cfg_u16(cfg, ADS_CFG_SCALE);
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
    sim_read_be16(frame, r, n);
    return;
  }
  if (c->reg >= ADS_RECENT_0) {
    ads_step(c);
  }
  for (size_t i = 0; i < n; i++) {
    r[i] = c->r[(uint8_t)(c->reg + i)];
  }
}

SIM_MODEL_DEFINE(0x0047, ads_attach, ads_write, ads_read, ads_step)
