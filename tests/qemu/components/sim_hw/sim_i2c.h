/**
 * @file sim_i2c.h
 * @brief A part on the simulated board, a chip on an I2C bus or a sensor on pins: what the board (sim_i2c.c) and the models
 * (sim_chips.c) share.
 */
#pragma once

#include "errors.h"
#include "linker_set.h"
#include "sim.h"

#define SIM_CHIP_CTLS 26u  // the most controls a chip has: the TCA6424A's 24 pins

typedef struct sim_chip_s sim_chip_t;

/** @brief A part's behaviour. Everything runs under the lock of the simulation. */
typedef struct {
  uint16_t type;                           /**< The type of the device whose driver talks to it */
  /** The driver attached: its lines and controls. `fresh`: the chip has just been put on the bus, its registers are 0 */
  void (*attach)(sim_chip_t* c, const uint8_t* cfg, bool fresh);
  /** The bytes of a write, after the address. */
  void (*write)(sim_chip_t* c, const uint8_t* w, size_t n);
  /** The bytes of a read: `r` to fill. */
  void (*read)(sim_chip_t* c, uint8_t* r, size_t n);
  /** What it does by itself every 10 ms (a conversion); NULL for nothing. */
  void (*step)(sim_chip_t* c);
  /** The board gave a pulse (the IO contract's PULSE) on a pin of `line`, which is over now. The pin's level when the board looks
   * at it: what an open drain is left at, or what the pulse went to. NULL: the part is on a bus, not on pins. */
  bool (*pulse)(sim_chip_t* c, sys_io_pin_t pin, const io_pulse_args_t* p);
} sim_model_t;

/** @brief A part on the board. It stays there, registers and all, when its device is removed, as a soldered one does. */
struct sim_chip_s {
  const sim_model_t* model;  /**< NULL: a free row */
  uint8_t port;
  uint8_t addr;
  uint8_t device;            /**< The device attached to it, SYS_DEVICE_ID_NONE for none */
  uint8_t reg;               /**< The register pointer */
  uint8_t r[256];            /**< The registers, or their first byte's place: each model's own layout */
  uint16_t w[32];            /**< Registers of 16 bits */
  sys_io_pin_t line[2];      /**< The pins its lines go to (an alert, a sensor's wire) */
  sim_ctl_t* in[SIM_CHIP_CTLS];
  sim_ctl_t* out[SIM_CHIP_CTLS];
  uint32_t state[4];         /**< The model's own */
  sim_desc_t desc;           /**< The same: of controls whose range the device's settings say */
};

/**
 * @brief The model of a chip, for the device type whose driver talks to it: an entry of the linker set `sim_models`. One per
 * source, which is sim_<device>.c.
 */
#define SIM_MODEL_DEFINE(type_id, attach_, write_, read_, step_)          \
  LINKER_SET_ITEM(sim_models) static const sim_model_t sim__model = {     \
      .type = (type_id), .attach = (attach_), .write = (write_), .read = (read_), .step = (step_)};

/** @brief SIM_MODEL_DEFINE for a part on pins: it is there as soon as its device is made, and its attach() sets `line`. */
#define SIM_PIN_MODEL_DEFINE(type_id, attach_, pulse_, step_)             \
  LINKER_SET_ITEM(sim_models) static const sim_model_t sim__model = {     \
      .type = (type_id), .attach = (attach_), .step = (step_), .pulse = (pulse_)};

/* ---- What several models need ---- */

/** @brief A 16-bit value of a create struct, little-endian. */
static inline uint16_t sim_cfg_u16(const uint8_t* cfg, size_t at) {
  return (uint16_t)(cfg[at] | cfg[at + 1] << 8);
}

/** @brief Answers a 16-bit register, high byte first, as often as it is read on. */
static inline void sim_read_be16(const uint16_t value, uint8_t* r, size_t n) {
  for (size_t i = 0; i < n; i++) {
    r[i] = (uint8_t)(i % 2 == 0 ? value >> 8 : value);
  }
}

/** @brief A protection that a user trips: a switch for it, latched in the chip until its status is read. */
typedef struct {
  const char* key;
  const char* name;
  uint8_t bit;  /**< In the chip's status register */
} sim_fault_t;

/** @brief Shows the switches of a chip's faults from in[at] on. */
static inline void sim_faults_show(sim_chip_t* c, const sim_fault_t* faults, size_t count, size_t at, sim_changed_f on_change) {
  for (size_t i = 0; i < count; i++) {
    c->in[at + i] = sim_ctl(c->device, faults[i].key, faults[i].name, &sim_switch, on_change, c);
  }
}

/** @brief The status bits of the faults whose switch is on. */
static inline uint8_t sim_faults_on(const sim_chip_t* c, const sim_fault_t* faults, size_t count, size_t at) {
  uint8_t bits = 0;
  for (size_t i = 0; i < count; i++) {
    bits |= c->in[at + i]->value != 0 ? faults[i].bit : 0u;
  }
  return bits;
}

/**
 * @brief A part changes the level of a pin, on time: edges from now on, which the board notes if it asked for them (EDGES). They end
 * where they began, or their number is odd and the pin's own level is out of date until the next ones.
 * @param pin     A pin of the ESP
 * @param first   The level that the first edge goes to; the others go there and back
 * @param gaps_us The time before each edge
 * @param n       How many
 */
void sim_pin_edges(sys_io_pin_t pin, bool first, const uint16_t* gaps_us, size_t n);

/* ---- The table of the models (sim_chips.c) ---- */

/** @brief The most packages with models at once. */
#define SIM_MODEL_SETS 16u

/** @brief Adds the models of a package; `entries` stay where they are. */
MUST_USE err_h sim_models_add(const void* entries, uint32_t size);
/** @brief Takes them out again: refused while a device talks to one of their chips. */
MUST_USE err_h sim_models_remove(const void* entries);
/** @brief Whether a device talks to a chip of one of these models; chips with none are taken off the bus. Under the lock. */
bool sim_i2c_models_used(const sim_model_t* models, uint32_t count);

/** @brief The model for a device type; a register file that keeps what is written when the type is not known. */
const sim_model_t* sim_model(uint16_t type);
