/**
 * @file sim_bme280.c
 * @brief The BME280 on the simulated I2C bus. Its calibration is made up so that a straight line goes from what a user sets to the
 * chip's readings: most of the maker's numbers are 0 here, so the driver's calculations are tested on the host with real ones.
 */
#include "sim_package.h"

#define REG_CAL       0x88u
#define REG_ID        0xD0u
#define REG_CTRL_HUM  0xF2u
#define REG_CTRL_MEAS 0xF4u
#define REG_DATA      0xF7u
#define T1            27504
#define T2            26435
#define P1            36477
#define H2            370

enum { TEMPERATURE, HUMIDITY, PRESSURE };

static void cal(sim_chip_t* c, uint8_t reg, uint16_t value) {
  c->r[reg] = (uint8_t)value;
  c->r[reg + 1u] = (uint8_t)(value >> 8);
}

static void attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_temperature = {SIM_INPUT, "°C", 1000, -40000, 85000, 21000};
  static const sim_desc_t k_humidity = {SIM_INPUT, "%", 1000, 0, 100000, 45000};
  static const sim_desc_t k_pressure = {SIM_INPUT, "hPa", 1000, 300000, 1100000, 1013250};
  (void)cfg;
  c->in[TEMPERATURE] = sim_ctl(c->device, "temperature", "Temperature", &k_temperature, NULL, NULL);
  c->in[HUMIDITY] = sim_ctl(c->device, "humidity", "Humidity", &k_humidity, NULL, NULL);
  c->in[PRESSURE] = sim_ctl(c->device, "pressure", "Air pressure", &k_pressure, NULL, NULL);
  if (fresh) {
    c->r[REG_ID] = 0x60;
    cal(c, REG_CAL, T1);
    cal(c, REG_CAL + 2u, T2);
    cal(c, REG_CAL + 6u, P1);
    cal(c, 0xE1u, H2);
  }
}

/** @brief One measurement: the driver's calculations backwards, with this calibration. */
static void measure(sim_chip_t* c) {
  const int64_t t_fine = (int64_t)c->in[TEMPERATURE]->value * 5120 / 1000;
  const uint32_t t = (uint32_t)(((t_fine * 2048 + T2 / 2) / T2 + 2 * T1) * 8);
  const uint32_t p = (uint32_t)(1048576 - (int64_t)c->in[PRESSURE]->value * 256 / 10 * P1 / 512 / 3125);
  const uint32_t h = (uint32_t)((int64_t)c->in[HUMIDITY]->value * 1024 / 1000 * 64 / H2);
  const uint8_t data[8] = {(uint8_t)(p >> 12), (uint8_t)(p >> 4), (uint8_t)(p << 4), (uint8_t)(t >> 12),
                           (uint8_t)(t >> 4),  (uint8_t)(t << 4), (uint8_t)(h >> 8), (uint8_t)h};
  memcpy(&c->r[REG_DATA], data, sizeof(data));
}

static void write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->reg = w[0];
  if (n > 1 && (c->reg == REG_CTRL_HUM || c->reg == REG_CTRL_MEAS)) {
    c->r[c->reg] = w[1];
    if (c->reg == REG_CTRL_MEAS && (w[1] & 3u) != 0) {
      measure(c);
    }
  }
}

static void read(sim_chip_t* c, uint8_t* r, size_t n) {
  for (size_t i = 0; i < n; i++) {
    r[i] = c->r[(uint8_t)(c->reg + i)];
  }
}

SIM_MODEL_DEFINE(0x0055, attach, write, read, NULL)
