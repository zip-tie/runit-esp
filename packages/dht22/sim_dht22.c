/**
 * @file sim_dht22.c
 * @brief The DHT22 on the simulated board: the board pulls the wire low, and the sensor answers with the edges of its frame.
 */
#include "sim_package.h"

#define START_US 1000u
#define BITS     40u

enum { TEMPERATURE, HUMIDITY, UNPLUGGED };

static void attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_temperature = {SIM_INPUT, "°C", 1000, -40000, 80000, 21000};
  static const sim_desc_t k_humidity = {SIM_INPUT, "%", 1000, 0, 100000, 45000};
  (void)fresh;
  c->line[0] = sim_cfg_pin(cfg, 0);
  c->in[TEMPERATURE] = sim_ctl(c->device, "temperature", "Temperature", &k_temperature, NULL, NULL);
  c->in[HUMIDITY] = sim_ctl(c->device, "humidity", "Humidity", &k_humidity, NULL, NULL);
  c->in[UNPLUGGED] = sim_ctl(c->device, "unplugged", "Unplugged", &sim_switch, NULL, NULL);
}

static bool pulse(sim_chip_t* c, sys_io_pin_t pin, const io_pulse_args_t* p) {
  if (p->level != 0 || p->drive_us < START_US || c->in[UNPLUGGED]->value != 0) {
    return true;
  }
  const int32_t tenths = c->in[TEMPERATURE]->value / 100;
  const uint16_t temperature = (uint16_t)(tenths < 0 ? 0x8000 | -tenths : tenths);
  const uint16_t humidity = (uint16_t)(c->in[HUMIDITY]->value / 100);
  uint8_t frame[BITS / 8u] = {(uint8_t)(humidity >> 8), (uint8_t)humidity, (uint8_t)(temperature >> 8), (uint8_t)temperature};
  frame[4] = (uint8_t)(frame[0] + frame[1] + frame[2] + frame[3]);

  uint16_t gaps[3u + 2u * BITS + 1u] = {30, 80, 80};  // it waits, pulls the wire low, lets it go, and the first bit starts
  for (size_t i = 0; i < BITS; i++) {
    gaps[3u + 2u * i] = 50;
    gaps[4u + 2u * i] = frame[i / 8u] << (i % 8u) & 0x80 ? 70 : 26;
  }
  gaps[3u + 2u * BITS] = 50;
  sim_pin_edges(pin, false, gaps, sizeof(gaps) / sizeof(gaps[0]));
  return true;
}

SIM_PIN_MODEL_DEFINE(0x0053, attach, pulse, NULL)
