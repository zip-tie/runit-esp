/**
 * @file sim_dht11.c
 * @brief The DHT11 on the simulated board: the board lets the wire go, and the sensor answers with the edges of its frame. How long the
 * wire was low before is not looked at.
 */
#include "sim_package.h"

#define BITS 40u

enum { TEMPERATURE, HUMIDITY, UNPLUGGED };

static void attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_temperature = {SIM_INPUT, "°C", 10, -200, 600, 210};
  static const sim_desc_t k_humidity = {SIM_INPUT, "%", 1, 5, 95, 45};
  (void)fresh;
  c->line[0] = sim_cfg_pin(cfg, 0);
  c->in[TEMPERATURE] = sim_ctl(c->device, "temperature", "Temperature", &k_temperature, NULL, NULL);
  c->in[HUMIDITY] = sim_ctl(c->device, "humidity", "Humidity", &k_humidity, NULL, NULL);
  c->in[UNPLUGGED] = sim_ctl(c->device, "unplugged", "Unplugged", &sim_switch, NULL, NULL);
}

static bool pulse(sim_chip_t* c, sys_io_pin_t pin, const io_pulse_args_t* p) {
  if (p->level != 0 || c->in[UNPLUGGED]->value != 0) {
    return true;
  }
  const int32_t tenths = c->in[TEMPERATURE]->value;
  const uint32_t size = (uint32_t)(tenths < 0 ? -tenths : tenths);
  uint8_t frame[BITS / 8u] = {(uint8_t)c->in[HUMIDITY]->value, 0, (uint8_t)(size / 10u),
                              (uint8_t)(size % 10u | (tenths < 0 ? 0x80u : 0u))};
  frame[4] = (uint8_t)(frame[0] + frame[1] + frame[2] + frame[3]);

  uint16_t gaps[3u + 2u * BITS + 1u] = {13, 83, 87};  // it waits, pulls the wire low, lets it go, and the first bit starts
  for (size_t i = 0; i < BITS; i++) {
    gaps[3u + 2u * i] = 54;
    gaps[4u + 2u * i] = frame[i / 8u] << (i % 8u) & 0x80 ? 71 : 24;
  }
  gaps[3u + 2u * BITS] = 54;
  sim_pin_edges(pin, false, gaps, sizeof(gaps) / sizeof(gaps[0]));
  return true;
}

SIM_PIN_MODEL_DEFINE(0x0056, attach, pulse, NULL)
