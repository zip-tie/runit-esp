/**
 * @file sim_ds18b20.c
 * @brief DS18B20 sensors on a simulated 1-Wire bus: each slot is a pulse, and all the chips still in the transaction answer it at
 * once, so the bus gives the AND of their bits. What the driver uses of the datasheet, no more.
 */
#include "sim_package.h"

#define SENSORS    4u
#define ROM        8u
#define PAD        9u
#define RESET_US   480u
#define WRITE_0_US 60u
#define POWER_ON   0x0550u  // 85 degrees, until the first measurement

/* What `state` holds. */
enum { PHASE, BIT, TAKEN, IN };
/* What the next slots are. */
enum { IDLE, ROM_COMMAND, MATCH, SEARCH, FUNCTION, READ };

static uint8_t crc8(const uint8_t* data, size_t len) {
  uint8_t crc = 0;
  for (size_t i = 0; i < 8u * len; i++) {
    const unsigned mix = (crc ^ data[i / 8u] >> (i % 8u)) & 1u;
    crc = (uint8_t)(crc >> 1 ^ (mix ? 0x8Cu : 0u));
  }
  return crc;
}

/** @brief The address of a sensor, and its scratchpad with the last measurement. */
static uint8_t* rom_of(sim_chip_t* c, size_t sensor) {
  return &c->r[sensor * ROM];
}

static uint8_t* pad_of(sim_chip_t* c, size_t sensor) {
  return &c->r[SENSORS * ROM + sensor * PAD];
}

static void set_pad(sim_chip_t* c, size_t sensor, uint16_t raw) {
  uint8_t* pad = pad_of(c, sensor);
  const uint8_t fresh[PAD - 1u] = {(uint8_t)raw, (uint8_t)(raw >> 8), 0x4B, 0x46, 0x7F, 0xFF, 0x0C, 0x10};
  memcpy(pad, fresh, sizeof(fresh));
  pad[PAD - 1u] = crc8(pad, PAD - 1u);
}

static void attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  static const sim_desc_t k_temperature = {SIM_INPUT, "°C", 1000, -55000, 125000, 21000};
  static const sim_desc_t k_count = {SIM_INPUT, "", 1, 0, SENSORS, 1};
  c->line[0] = sim_cfg_pin(cfg, 0);
  c->in[SENSORS] = sim_ctl(c->device, "sensors", "Sensors on the wire", &k_count, NULL, NULL);
  for (size_t s = 0; s < SENSORS; s++) {
    c->in[s] = sim_ctl_n(c->device, "temperature", "Temperature", (unsigned)s + 1u, &k_temperature, NULL, NULL);
    if (fresh) {
      uint8_t* rom = rom_of(c, s);
      rom[0] = 0x28;
      rom[1] = (uint8_t)(s >> 1 | (s & 1u) << 1);  // a search takes the lowest bit first: it finds them in the order shown
      rom[ROM - 1u] = crc8(rom, ROM - 1u);
      set_pad(c, s, POWER_ON);
    }
  }
}

/** @brief The AND of one bit of all the sensors in the transaction; nobody: the pull-up's 1. */
static bool together(sim_chip_t* c, const uint8_t* first, size_t size, size_t bit, bool inverted) {
  bool high = true;
  for (size_t s = 0; s < SENSORS; s++) {
    if (c->state[IN] >> s & 1u) {
      high = high && ((first[s * size + bit / 8u] >> (bit % 8u) & 1u) != 0) != inverted;
    }
  }
  return high;
}

/** @brief The sensors whose address has another bit here leave the transaction. */
static void keep(sim_chip_t* c, size_t bit, bool value) {
  for (size_t s = 0; s < SENSORS; s++) {
    if (((rom_of(c, s)[bit / 8u] >> (bit % 8u) & 1u) != 0) != value) {
      c->state[IN] &= ~(1u << s);
    }
  }
}

static void next(sim_chip_t* c, uint32_t phase) {
  c->state[PHASE] = phase;
  c->state[BIT] = c->state[TAKEN] = 0;
}

static void command(sim_chip_t* c, uint8_t byte) {
  if (c->state[PHASE] == ROM_COMMAND) {
    next(c, byte == 0x55 ? MATCH : byte == 0xF0 ? SEARCH : byte == 0xCC ? FUNCTION : IDLE);
    return;
  }
  for (size_t s = 0; byte == 0x44 && s < SENSORS; s++) {
    if (c->state[IN] >> s & 1u) {
      set_pad(c, s, (uint16_t)(int16_t)(c->in[s]->value * 16 / 1000));
    }
  }
  next(c, byte == 0xBE ? READ : IDLE);
}

/** @brief A bit that the board writes. */
static void take(sim_chip_t* c, bool bit) {
  const uint32_t at = c->state[BIT]++;
  if (c->state[PHASE] == ROM_COMMAND || c->state[PHASE] == FUNCTION) {
    c->state[TAKEN] |= (uint32_t)bit << at;
    if (at == 7u) {
      command(c, (uint8_t)c->state[TAKEN]);
    }
  } else if (c->state[PHASE] == MATCH) {
    keep(c, at, bit);
    if (at == 8u * ROM - 1u) {
      next(c, FUNCTION);
    }
  } else if (c->state[PHASE] == SEARCH) {  // three slots a bit: it, its opposite, the way to go
    keep(c, at / 3u, bit);
    if (at == 3u * 8u * ROM - 1u) {
      next(c, IDLE);
    }
  }
}

/** @brief A bit that the board reads. */
static bool give(sim_chip_t* c) {
  const uint32_t at = c->state[BIT]++;
  if (c->state[PHASE] == SEARCH) {
    return together(c, rom_of(c, 0), ROM, at / 3u, at % 3u != 0);
  }
  return c->state[PHASE] == READ && at < 8u * PAD ? together(c, pad_of(c, 0), PAD, at, false) : true;
}

static bool pulse(sim_chip_t* c, sys_io_pin_t pin, const io_pulse_args_t* p) {
  (void)pin;
  if (p->drive_us >= RESET_US) {
    c->state[IN] = (1u << c->in[SENSORS]->value) - 1u;
    next(c, ROM_COMMAND);
    return c->state[IN] == 0;
  }
  if (p->sample_us != 0) {
    return give(c);
  }
  take(c, p->drive_us < WRITE_0_US);
  return true;
}

SIM_PIN_MODEL_DEFINE(0x0052, attach, pulse, NULL)
