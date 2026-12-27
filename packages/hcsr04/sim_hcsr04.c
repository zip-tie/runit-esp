/**
 * @file sim_hcsr04.c
 * @brief The HC-SR04 on the simulated board: a pulse on TRIG, and ECHO is high as long as the sound is on its way.
 */
#include "sim_package.h"

#define TRIGGER_US 10u
#define BURST_US   450u    // the ping itself, before ECHO rises
#define LOST_US    38000u  // nothing sent the sound back
#define FAR_MM     4000

enum { DISTANCE, UNPLUGGED };

static void attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_distance = {SIM_INPUT, "cm", 10, 20, 6000, 1000};
  (void)fresh;
  c->line[0] = sim_cfg_pin(cfg, 0);
  c->line[1] = sim_cfg_pin(cfg, 2);
  c->in[DISTANCE] = sim_ctl(c->device, "distance", "Distance", &k_distance, NULL, NULL);
  c->in[UNPLUGGED] = sim_ctl(c->device, "unplugged", "Unplugged", &sim_switch, NULL, NULL);
}

static bool pulse(sim_chip_t* c, sys_io_pin_t pin, const io_pulse_args_t* p) {
  if (pin.pin == c->line[0].pin && p->level != 0 && p->drive_us >= TRIGGER_US && c->in[UNPLUGGED]->value == 0) {
    const int32_t mm = c->in[DISTANCE]->value;
    const uint16_t gaps[] = {BURST_US, mm > FAR_MM ? LOST_US : (uint16_t)(mm * 58 / 10)};
    sim_pin_edges(c->line[1], true, gaps, 2);
  }
  return p->level == 0;
}

SIM_PIN_MODEL_DEFINE(0x0054, attach, pulse, NULL)
