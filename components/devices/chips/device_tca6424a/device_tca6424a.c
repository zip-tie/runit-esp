/**
 * @file device_tca6424a.c
 * @brief TCA6424A: 24-bit I2C I/O expander, type 0x0042.
 *
 * The whole device is this file: nothing includes it, the rest of the firmware reaches it by its ID and the IO
 * contract's ops.
 */
#include <string.h>

#include "board_time.h"
#include "sys_device_driver.h"
#include "sys_device_event_contract.h"
#include "sys_event.h"
#include "sys_i2c_contract.h"
#include "sys_io_driver.h"

SYS_DEVICE_TYPE_DECLARE(TCA6424A, 0x0042)

/**
 * @brief OWN_TCA6424A operations (0xFFxx): OP_INT receives edges of `intr_pin` via sys_io_claim_input()
 * (LOCAL | ALWAYS | TAIL with sys_event_t).
 */
#define OWN_TCA6424A_OPERATIONS(X, P) \
  X(P, OP_INT, 0x00, cmd_none_t, sys_event_t, SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)

SYS_DEVICE_OWN_DECLARE(OWN_TCA6424A)

/** @brief Pin count and valid 7-bit I2C addresses (ADDR pin low / high). */
#define TCA6424A_PINS          24u
#define TCA6424A_I2C_ADDR_LOW  0x22u  /**< ADDR low */
#define TCA6424A_I2C_ADDR_HIGH 0x23u  /**< ADDR high */

/** @brief CREATE's struct (wire format). If a pin is not wired, set it to SYS_IO_PIN_NONE. */
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;        /**< The bus's device ID (an I2C contract device) */
  uint8_t i2c_addr;       /**< 7-bit I2C address (0x22 or 0x23) */
  sys_io_pin_t intr_pin;  /**< Optional active-low open-drain interrupt pin */
  sys_io_pin_t rst_pin;   /**< Optional active-low reset pin */
} tca6424a_cfg_t;

/** @brief I2C rate and reset pulse / post-release delay. */
#define I2C_SPEED_HZ   400000u
#define RESET_PULSE_MS 10u  /**< RST low pulse and wait after release */

/** @brief TCA6424A port 0 register bases and auto-increment flag. */
#define REG_INPUT_PORT0    0x00u
#define REG_OUTPUT_PORT0   0x04u
#define REG_POLARITY_PORT0 0x08u
#define REG_CONFIG_PORT0   0x0Cu
#define REG_AUTO_INCREMENT 0x80u

/** @brief Bitmask covering all 24 expander pins. */
#define PINS_MASK ((1UL << TCA6424A_PINS) - 1u)

/** @brief Driver context of one TCA6424A: pin locks, INT/RST claims, I2C handle, cached registers and edge state. */
typedef struct {
  uint8_t id;                         /**< Device ID */
  sys_io_pins_t pins;                 /**< Pin availability and ownership state */
  sys_io_claim_t intr;                /**< INT pin: falling edge triggers OP_INT */
  sys_io_claim_t rst;                 /**< RST pin: low holds chip in reset */
  sys_i2c_dev_t i2c;                  /**< Attached I2C device */

  /* Registers as last written (the chip has no read-back of its outputs / config worth the bus time) */
  uint8_t output[3];                  /**< Cached OUTPUT_PORT0..2 bytes */
  uint8_t config[3];                  /**< Cached CONFIG_PORT0..2 bytes (1 = input) */
  uint8_t polarity[3];                /**< Cached POLARITY_PORT0..2 bytes */

  uint32_t cached_inputs;             /**< Input port at last read: base for edge detection */
  uint8_t intr_mode[TCA6424A_PINS];   /**< sys_io_intr_mode_e per pin */
} tca_t;

/** @brief Device context type for OP_DECLARE_* handlers. */
#define SYS_DEVICE_CTX tca_t

/* ---- Chip access ---- */

/**
 * @brief Writes 3 consecutive port registers starting at `reg0` using auto-increment.
 * @param[in] c    Driver context.
 * @param[in] reg0 Base register address.
 * @param[in] regs 3 port bytes.
 * @return NULL on success, or I2C error.
 */
static err_h chip_write_regs(tca_t* c, uint8_t reg0, const uint8_t regs[3]) {
  return sys_i2c_reg_write(&c->i2c, reg0 | REG_AUTO_INCREMENT, regs, 3);
}

/**
 * @brief Updates bits selected by `mask` to `state` across 3 port bytes.
 * @param[in,out] port  The 3 port bytes.
 * @param[in]     mask  24-bit bitmask of bits to change.
 * @param[in]     state 24-bit target bit values.
 */
static void port_update(uint8_t port[3], uint32_t mask, uint32_t state) {
  for (uint8_t i = 0; i < 3; i++) {
    const uint8_t m = (mask >> (8 * i)) & 0xFFu;
    const uint8_t s = (state >> (8 * i)) & 0xFFu;
    port[i] = (port[i] & ~m) | (s & m);
  }
}

/**
 * @brief Writes the pins of `mask` in 3 port registers, then in their cache: a write that failed is not in the cache, so
 * the next one, of another pin, does not bring it.
 * @param[in]     c     Driver context.
 * @param[in]     reg0  Base register address.
 * @param[in,out] cache The registers as last written.
 * @param[in]     mask  24-bit pin bitmask.
 * @param[in]     state 24-bit target bit values.
 * @return NULL on success, or I2C error.
 */
static err_h chip_update(tca_t* c, uint8_t reg0, uint8_t cache[3], uint32_t mask, uint32_t state) {
  uint8_t next[3];
  memcpy(next, cache, sizeof(next));
  port_update(next, mask, state);
  ERR_TRY(chip_write_regs(c, reg0, next));
  memcpy(cache, next, sizeof(next));
  return NULL;
}

/**
 * @brief Writes the output latches of the pins of `mask`.
 * @param[in,out] c     Driver context.
 * @param[in]     mask  24-bit pin bitmask.
 * @param[in]     state 24-bit output levels.
 * @return NULL on success, or I2C error.
 */
static err_h chip_set_pins(tca_t* c, uint32_t mask, uint32_t state) {
  return chip_update(c, REG_OUTPUT_PORT0, c->output, mask, state);
}

/**
 * @brief Writes the directions of the pins of `mask`.
 * @param[in,out] c     Driver context.
 * @param[in]     mask  24-bit pin bitmask.
 * @param[in]     state 24-bit direction bits (1 = input).
 * @return NULL on success, or I2C error.
 */
static err_h chip_set_config(tca_t* c, uint32_t mask, uint32_t state) {
  return chip_update(c, REG_CONFIG_PORT0, c->config, mask, state);
}

/**
 * @brief Reads all 3 input port registers into a 24-bit pin mask.
 * @param[in]  c      Driver context.
 * @param[out] levels 24-bit sampled input levels.
 * @return NULL on success, or I2C error.
 */
static err_h chip_get_pins(tca_t* c, uint32_t* levels) {
  uint8_t in[3];
  ERR_TRY(sys_i2c_reg_read(&c->i2c, REG_INPUT_PORT0 | REG_AUTO_INCREMENT, in, sizeof(in)));
  *levels = ((uint32_t)in[2] << 16) | ((uint32_t)in[1] << 8) | in[0];
  return NULL;
}

/**
 * @brief Reads the input port (releasing INT) and publishes any configured edges since `cached_inputs`.
 *
 * Every input read goes through this helper so an edge observed during a LEVEL read or first read after reset is never
 * lost and latched downstream alert lines cannot stay stuck.
 *
 * @param[in,out] c Driver context.
 * @return First error encountered, or NULL.
 */
static err_h sync_inputs(tca_t* c) {
  uint32_t now;
  ERR_TRY(chip_get_pins(c, &now));
  const uint32_t changed = now ^ c->cached_inputs;
  c->cached_inputs = now;
  err_h err = NULL;
  for (uint8_t pin = 0; pin < TCA6424A_PINS; pin++) {
    if (!(changed & (1UL << pin))) {
      continue;
    }
    const bool level = (now & (1UL << pin)) != 0;
    const uint8_t mode = c->intr_mode[pin];
    if (mode == SYS_IO_INTR_MODE_BOTH_EDGES || (mode == SYS_IO_INTR_MODE_RISING_EDGE && level) ||
        (mode == SYS_IO_INTR_MODE_FALLING_EDGE && !level)) {
      ERR_KEEP_FIRST(err, level ? SYS_EVENT_PUBLISH(IO_EV_RISING, c->id, pin, .level = 1)
                                : SYS_EVENT_PUBLISH(IO_EV_FALLING, c->id, pin, .level = 0));
    }
  }
  return err;
}

/**
 * @brief Configures the interrupt mode on the host pin wired to INT (disabled while in reset or suspended).
 * @param[in] c    Driver context.
 * @param[in] mode sys_io_intr_mode_e.
 * @return NULL on success or when no INT pin is wired, else IO error.
 */
static err_h int_line_arm(tca_t* c, uint8_t mode) {
  return c->intr.locked ? SYS_IO_WRITE(c->intr.pin, OP_INTR, .cfg = {.mode = mode}) : NULL;
}

/**
 * @brief Writes cached output, polarity and direction registers back to the chip (outputs before direction so a pin
 * becoming an output never glitches to the power-on 1).
 * @param[in] c Driver context.
 * @return NULL on success, or I2C error.
 */
static err_h chip_restore(tca_t* c) {
  ERR_TRY(chip_write_regs(c, REG_OUTPUT_PORT0, c->output));
  ERR_TRY(chip_write_regs(c, REG_POLARITY_PORT0, c->polarity));
  return chip_write_regs(c, REG_CONFIG_PORT0, c->config);
}

/**
 * @brief Switches all 24 pins to high-impedance inputs while leaving the cached `c->config` intact for resume.
 * @param[in] c Driver context.
 * @return NULL on success, or I2C error.
 */
static err_h chip_release_all(tca_t* c) {
  const uint8_t inputs[3] = {0xFF, 0xFF, 0xFF};
  return chip_write_regs(c, REG_CONFIG_PORT0, inputs);
}

/* ---- Event: the INT pin fell ---- */

/**
 * @brief OWN_TCA6424A OP_INT (event, LOCAL | ALWAYS | TAIL): reads inputs (releasing INT) and publishes armed edges;
 * ignored while suspended because the chip is held in reset.
 */
OP_DECLARE_EVENT(OWN_TCA6424A, OP_INT) {
  return sys_device_self_suspended() ? NULL : sync_inputs(c);
}

/* ---- IO contract ---- */

/** @brief CONTRACT_IO OP_MODE (write): configures pin direction (input or push-pull output). */
OP_DECLARE_WRITE(CONTRACT_IO, OP_MODE) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  ERR_CHECK(args->mode == SYS_IO_MODE_INPUT || args->mode == SYS_IO_MODE_OUTPUT_PUSH_PULL, ERR_IO_MODE_UNSUPPORTED,
            .id = c->id, .pin = args->pin, .mode = args->mode);
  return chip_set_config(c, 1UL << args->pin, args->mode == SYS_IO_MODE_INPUT ? (1UL << args->pin) : 0);
}

/** @brief CONTRACT_IO OP_LEVEL (write): drives the pin's output latch. */
OP_DECLARE_WRITE(CONTRACT_IO, OP_LEVEL) {
  ERR_CHECK(args->level <= 1, ERR_BAD_ARG);
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  return chip_set_pins(c, 1UL << args->pin, args->level ? (1UL << args->pin) : 0);
}

/** @brief CONTRACT_IO OP_LEVEL (read): samples the pin level (or returns cached inputs while suspended). */
OP_DECLARE_READ(CONTRACT_IO, OP_LEVEL) {
  ERR_TRY(sys_io_pins_check(&c->pins, c->id, args->pin));
  if (!sys_device_self_suspended()) {
    ERR_TRY(sync_inputs(c));
  }
  return CMD_REPLY(CONTRACT_IO, OP_LEVEL, .pin = args->pin, .level = (c->cached_inputs & (1UL << args->pin)) != 0);
}

/** @brief CONTRACT_IO OP_LEVELS (read): samples all requested pins in a single input-port read. */
OP_DECLARE_READ(CONTRACT_IO, OP_LEVELS) {
  ERR_TRY(sys_io_pins_check_mask(&c->pins, c->id, args->pins));
  if (!sys_device_self_suspended()) {
    ERR_TRY(sync_inputs(c));
  }
  return CMD_REPLY(CONTRACT_IO, OP_LEVELS, .read = args->pins, .high = c->cached_inputs & args->pins);
}

/** @brief CONTRACT_IO OP_TOGGLE (write): flips the pin's output latch. */
OP_DECLARE_WRITE(CONTRACT_IO, OP_TOGGLE) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  return chip_set_pins(c, 1UL << args->pin,
                       (c->output[args->pin >> 3] & (1u << (args->pin & 7u))) ? 0 : (1UL << args->pin));
}

/** @brief CONTRACT_IO OP_RESET (write): restores a single pin to input, latch low, interrupt disabled. */
OP_DECLARE_WRITE(CONTRACT_IO, OP_RESET) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  c->intr_mode[args->pin] = SYS_IO_INTR_DISABLE;
  ERR_TRY(chip_set_pins(c, 1UL << args->pin, 0));
  return chip_set_config(c, 1UL << args->pin, 1UL << args->pin);
}

/** @brief CONTRACT_IO OP_INTR (write): sets digital edge mode via INT (ADC modes unsupported; debounce ignored). */
OP_DECLARE_WRITE(CONTRACT_IO, OP_INTR) {
  ERR_CHECK(args->cfg.mode <= SYS_IO_INTR_ADC_WINDOW_INSIDE && args->cfg.debounce <= 1, ERR_BAD_ARG);
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  ERR_CHECK(args->cfg.mode <= SYS_IO_INTR_MODE_BOTH_EDGES, ERR_IO_FEATURE_UNSUPPORTED, .id = c->id, .pin = args->pin);
  c->intr_mode[args->pin] = args->cfg.mode;
  return NULL;
}

/** @brief Shared pin availability and ownership handlers (SYS_IO_PINS_HANDLERS). */
SYS_IO_PINS_HANDLERS

/* ---- Lifecycle ---- */

/**
 * @brief CONTRACT_SYS_DEVICE OP_RESET (write): resets unlocked pins to input/low/no-intr while preserving owner-locked
 * pins and their interrupt modes.
 */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  const uint32_t free_pins = ~(uint32_t)c->pins.locked & PINS_MASK;
  for (uint8_t pin = 0; pin < TCA6424A_PINS; pin++) {
    if (free_pins & (1UL << pin)) {
      c->intr_mode[pin] = SYS_IO_INTR_DISABLE;
    }
  }
  ERR_TRY(chip_set_pins(c, free_pins, 0));
  ERR_TRY(chip_set_config(c, free_pins, free_pins));
  return sync_inputs(c);
}

/**
 * @brief Suspends the TCA6424A: disarms INT, then holds RST low (or switches all pins to inputs if no RST is wired).
 * @param[in] c Driver context.
 * @return First error encountered, or NULL.
 */
static err_h suspend(tca_t* c) {
  err_h err = NULL;
  ERR_KEEP_FIRST(err, int_line_arm(c, SYS_IO_INTR_DISABLE));
  if (c->rst.locked) {
    ERR_KEEP_FIRST(err, sys_io_claim_drive(&c->rst, false));
  } else {
    ERR_KEEP_FIRST(err, chip_release_all(c));
  }
  return err;
}

/**
 * @brief Resumes the TCA6424A: releases RST, restores registers, re-arms INT and syncs missed edges.
 * @param[in,out] c Driver context.
 * @return NULL on success, or I2C/IO error.
 */
static err_h resume(tca_t* c) {
  if (c->rst.locked) {
    ERR_TRY(sys_io_claim_drive(&c->rst, true));
    board_time_delay_ms(RESET_PULSE_MS);
  }
  ERR_TRY(chip_restore(c));
  ERR_TRY(int_line_arm(c, SYS_IO_INTR_MODE_FALLING_EDGE));
  return sync_inputs(c);
}

/**
 * @brief Creates a TCA6424A expander: releases RST, attaches I2C, writes initial register state, arms INT and caches
 * initial input levels.
 * @param[in]  id  Device ID.
 * @param[out] c   Driver context.
 * @param[in]  cfg Configuration struct.
 * @return NULL on success, or init error.
 */
static err_h create(uint8_t id, tca_t* c, const tca6424a_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->i2c_addr, TCA6424A_I2C_ADDR_LOW, TCA6424A_I2C_ADDR_HIGH);
  c->id = id;
  sys_io_pins_init(&c->pins, TCA6424A_PINS);
  // Start state: every pin an input, latches low (a pin that becomes an output starts low, not at the chip's 1).
  memset(c->config, 0xFF, sizeof(c->config));
  memset(c->output, 0x00, sizeof(c->output));
  memset(c->polarity, 0x00, sizeof(c->polarity));

  /* RST released before probing: after a safe state (suspend holds the chip in reset) an ESP restart finds RST still
   * low, and a chip in reset doesn't answer the probe. */
  ERR_TRY(sys_io_claim_output(id, &c->rst, cfg->rst_pin, true));
  if (c->rst.locked) {
    board_time_delay_ms(RESET_PULSE_MS);
  }
  ERR_TRY(sys_i2c_dev_attach(id, &c->i2c, cfg->i2c_bus, cfg->i2c_addr, I2C_SPEED_HZ));
  // The chip keeps its registers across an ESP reset when there is no RST pin: write the start state.
  ERR_TRY(chip_restore(c));
  // INT: its falling edge reaches our INT op (inline: an I2C read, no delay).
  ERR_TRY(sys_io_claim_input(id, &c->intr, cfg->intr_pin, IO_EV_FALLING, OWN_TCA6424A_OP_INT,
                             SYS_IO_INTR_MODE_FALLING_EDGE));
  return chip_get_pins(c, &c->cached_inputs);
}

/** @brief Operations supported by TCA6424A: lifecycle reset, IO contract, shared pin handlers and OWN_TCA6424A OP_INT. */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_W(CONTRACT_IO, OP_MODE),  OP_ENTRY(CONTRACT_IO, OP_LEVEL), OP_ENTRY_W(CONTRACT_IO, OP_TOGGLE),
    OP_ENTRY_W(CONTRACT_IO, OP_RESET), OP_ENTRY_W(CONTRACT_IO, OP_INTR),  OP_ENTRY_R(CONTRACT_IO, OP_LEVELS),
    OP_ENTRY_W(OWN_TCA6424A, OP_INT),
    SYS_IO_PINS_ENTRIES,
};

SYS_DEVICE_TYPE_DEFINE(TCA6424A, tca6424a_cfg_t, create, suspend, resume, k_ops)
