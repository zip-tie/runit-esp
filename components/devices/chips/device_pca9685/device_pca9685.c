/**
 * @file device_pca9685.c
 * @brief PCA9685: 16-channel 12-bit PWM over I2C, type 0x0041.
 *
 * The whole device is this file: nothing includes it, the rest of the firmware reaches it by its ID and the IO
 * contract's ops.
 */
#include <string.h>

#include "board_time.h"
#include "sys_device_driver.h"
#include "sys_i2c_contract.h"
#include "sys_io_driver.h"

SYS_DEVICE_TYPE_DECLARE(PCA9685, 0x0041)

/** @brief PCA9685 channel count and PWM frequency bounds. */
#define PCA9685_CHANNELS         16u
#define PCA9685_MIN_FREQUENCY_HZ 24u    /**< Prescaler 255 at the 25 MHz oscillator */
#define PCA9685_MAX_FREQUENCY_HZ 1526u  /**< Prescaler 3 */

/** @brief CREATE's struct (wire format). No OE pin control: `.oe_pin = SYS_IO_PIN_NONE`. */
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;      /**< The bus's device ID (an I2C contract device) */
  uint8_t i2c_addr;     /**< 7-bit I2C address (0x40 - 0x77) */
  sys_io_pin_t oe_pin;  /**< Optional active-low output enable pin */
} pca9685_cfg_t;

/** @brief I2C bus rate and oscillator wakeup delay. */
#define I2C_SPEED_HZ    100000u
#define WAKEUP_DELAY_US 500u

/** @brief PCA9685 register addresses and channel register macro. */
#define REG_MODE1     0x00u
#define REG_LED_START 0x06u
#define REG_ALL_LED   0xFAu  /**< Written: the same four registers of every channel */
#define REG_PRE_SCALE 0xFEu
#define REG_LED_N(ch) (REG_LED_START + (ch) * 4u)

/** @brief Register bit masks for MODE1 and LED_ON_H / LED_OFF_H. */
#define MODE1_SLEEP   (1u << 4)
#define MODE1_AI      (1u << 5)
#define MODE1_RESTART (1u << 7)  /**< Reads 1 after a sleep that stopped running channels; a 1 written starts them again */
#define LED_FULL      (1u << 4)  /**< Full-on / full-off bit of the LED_ON_H / LED_OFF_H registers */

/** @brief Internal oscillator frequency (Hz) and minimum prescaler register value. */
#define OSC_HZ       25000000u
#define MIN_PRESCALE 0x03u

/** @brief Driver context of one PCA9685: pins, optional active-low OE claim, I2C device and cached channel duties. */
typedef struct {
  uint8_t id;                       /**< Device ID */
  sys_io_pins_t pins;               /**< Channel availability and ownership state */
  sys_io_claim_t oe;                /**< Output enable (active low): locked on its device, driven by us */
  sys_i2c_dev_t i2c;                /**< Attached I2C device */
  uint16_t duty[PCA9685_CHANNELS];  /**< Last written duty (answered by LEVEL read) */
} pca_t;

/** @brief Device context type for OP_DECLARE_* handlers. */
#define SYS_DEVICE_CTX pca_t

/**
 * @brief Puts the chip to sleep: its oscillator and with it every channel stops; the registers are held.
 * @param[in,out] c Driver context.
 * @return NULL on success, or I2C error.
 */
static err_h chip_sleep(pca_t* c) {
  return sys_i2c_reg_update(&c->i2c, REG_MODE1, MODE1_SLEEP, MODE1_SLEEP);
}

/**
 * @brief Wakes the chip and starts the channels again that ran when it went to sleep (datasheet 7.3.1.1): SLEEP is
 * cleared, the oscillator gets WAKEUP_DELAY_US, and only then RESTART may be written as 1. Until then it is written as
 * 0, which has no effect.
 * @param[in,out] c Driver context.
 * @return NULL on success, or I2C error.
 */
static err_h chip_wake(pca_t* c) {
  ERR_TRY(sys_i2c_reg_update(&c->i2c, REG_MODE1, MODE1_SLEEP | MODE1_RESTART, 0));
  board_time_delay_us(WAKEUP_DELAY_US);
  uint8_t mode1 = 0;
  ERR_TRY(sys_i2c_reg_read(&c->i2c, REG_MODE1, &mode1, 1));
  return mode1 & MODE1_RESTART ? sys_i2c_reg_write(&c->i2c, REG_MODE1, &mode1, 1) : NULL;
}

/**
 * @brief Switches every channel fully off with one write, and lets a burst write walk the registers (MODE1_AI), which
 * the channel writes need.
 * @param[in,out] c Driver context.
 * @return NULL on success, or I2C error.
 */
static err_h chip_all_off(pca_t* c) {
  ERR_TRY(sys_i2c_reg_update(&c->i2c, REG_MODE1, MODE1_AI | MODE1_RESTART, MODE1_AI));
  static const uint8_t k_off[4] = {0, 0, 0, LED_FULL};
  ERR_TRY(sys_i2c_reg_write(&c->i2c, REG_ALL_LED, k_off, sizeof(k_off)));
  memset(c->duty, 0, sizeof(c->duty));
  return NULL;
}

/**
 * @brief Writes a 12-bit PWM duty for channel `ch` and updates the cached duty on success.
 * @param[in,out] c    Driver context.
 * @param[in]     ch   Channel index (0..15).
 * @param[in]     duty Duty value (0..IO_PWM_DUTY_MAX).
 * @return NULL on success, or I2C error.
 */
static err_h chip_set_duty(pca_t* c, uint8_t ch, uint16_t duty) {
  const bool full_on = duty >= IO_PWM_DUTY_MAX;
  const bool full_off = duty == 0;
  const uint16_t raw = full_on ? IO_PWM_DUTY_MAX : duty;
  const uint8_t data[4] = {0, full_on ? LED_FULL : 0, raw & 0xFF, full_off ? LED_FULL : (raw >> 8)};
  ERR_TRY(sys_i2c_reg_write(&c->i2c, REG_LED_N(ch), data, sizeof(data)));
  c->duty[ch] = duty;  // state follows the chip, not the request
  return NULL;
}

/**
 * @brief Sets the shared PWM frequency for all 16 channels by sleeping, updating PRE_SCALE and waking, also when
 * PRE_SCALE could not be written: the channels run on at the old frequency.
 * @param[in,out] c  Driver context.
 * @param[in]     hz Target frequency in Hz.
 * @return NULL on success, or I2C error.
 */
static err_h chip_set_frequency(pca_t* c, uint16_t hz) {
  // prescale = round(25 MHz / (4096 * f)) - 1; the range check keeps it inside 3..255
  const uint32_t step = 4096u * (uint32_t)hz;
  uint32_t pre = (OSC_HZ + step / 2u) / step - 1u;
  if (pre < MIN_PRESCALE) {
    pre = MIN_PRESCALE;
  }
  if (pre > 0xFFu) {
    pre = 0xFFu;
  }
  // The prescaler can only be written while the chip sleeps.
  ERR_TRY(chip_sleep(c));
  const uint8_t prescale = (uint8_t)pre;
  err_h err = sys_i2c_reg_write(&c->i2c, REG_PRE_SCALE, &prescale, 1);
  ERR_KEEP_FIRST(err, chip_wake(c));
  return err;
}

/* ---- IO contract ---- */

/** @brief CONTRACT_IO OP_LEVEL (write): drives 0% or 100% PWM duty for the pin. */
OP_DECLARE_WRITE(CONTRACT_IO, OP_LEVEL) {
  ERR_CHECK(args->level <= 1, ERR_BAD_ARG);
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  return chip_set_duty(c, args->pin, args->level ? IO_PWM_DUTY_MAX : 0);
}

/** @brief CONTRACT_IO OP_LEVEL (read): returns true when duty >= 50% (allowed while suspended). */
OP_DECLARE_READ(CONTRACT_IO, OP_LEVEL) {
  ERR_TRY(sys_io_pins_check(&c->pins, c->id, args->pin));
  return CMD_REPLY(CONTRACT_IO, OP_LEVEL, .pin = args->pin, .level = c->duty[args->pin] >= IO_PWM_DUTY_MAX / 2);
}

/** @brief CONTRACT_IO OP_TOGGLE (write): flips between 0% and 100% PWM duty based on current half-scale threshold. */
OP_DECLARE_WRITE(CONTRACT_IO, OP_TOGGLE) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  return chip_set_duty(c, args->pin, c->duty[args->pin] >= IO_PWM_DUTY_MAX / 2 ? 0 : IO_PWM_DUTY_MAX);
}

/** @brief CONTRACT_IO OP_PWM_DUTY (write): sets per-channel PWM duty (0..IO_PWM_DUTY_MAX). */
OP_DECLARE_WRITE(CONTRACT_IO, OP_PWM_DUTY) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  ERR_CHECK_RANGE(args->duty, 0, IO_PWM_DUTY_MAX);
  return chip_set_duty(c, args->pin, (uint16_t)args->duty);
}

/** @brief CONTRACT_IO OP_PWM_FREQ (write): sets shared PWM frequency for all 16 channels (`pin` is ignored). */
OP_DECLARE_WRITE(CONTRACT_IO, OP_PWM_FREQ) {
  ERR_CHECK_RANGE(args->frequency_Hz, PCA9685_MIN_FREQUENCY_HZ, PCA9685_MAX_FREQUENCY_HZ);
  return chip_set_frequency(c, (uint16_t)args->frequency_Hz);
}

/**
 * @brief Shared pin availability and ownership handlers; channel owners (e.g. a bridge on CH 8-15) drive locked
 * channels via the IO ops above.
 */
SYS_IO_LEVELS_HANDLER
SYS_IO_PINS_HANDLERS

/* ---- Lifecycle ---- */

/** @brief CONTRACT_SYS_DEVICE OP_RESET (write): switches every channel off. */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  return chip_all_off(c);
}

/**
 * @brief Suspends the PCA9685 by driving OE high and putting the chip to sleep (also the last state before REMOVE).
 * Runs every step so a half-safe device stays suspended on failure.
 * @param[in,out] c Driver context.
 * @return First error encountered, or NULL.
 */
static err_h suspend(pca_t* c) {
  err_h err = NULL;
  ERR_KEEP_FIRST(err, sys_io_claim_drive(&c->oe, true));
  ERR_KEEP_FIRST(err, chip_sleep(c));
  return err;
}

/**
 * @brief Resumes the PCA9685 by waking the chip and driving OE low again; a failing resume leaves it suspended.
 * @param[in,out] c Driver context.
 * @return NULL on success, or I2C/IO error.
 */
static err_h resume(pca_t* c) {
  ERR_TRY(chip_wake(c));
  return sys_io_claim_drive(&c->oe, false);
}

/* ---- Create ---- */

/**
 * @brief Initialises 16 channels, attaches I2C, switches every channel off (a chip that kept its power over a restart of
 * the MCU still has the old duties), wakes the chip and claims the active-low OE output (kept driven at its off level on
 * REMOVE via `keep`).
 * @param[in]  id  Device ID.
 * @param[out] c   Driver context.
 * @param[in]  cfg Configuration struct.
 * @return NULL on success, or init error.
 */
static err_h create(uint8_t id, pca_t* c, const pca9685_cfg_t* cfg) {
  c->id = id;
  sys_io_pins_init(&c->pins, PCA9685_CHANNELS);
  ERR_TRY(sys_i2c_dev_attach(id, &c->i2c, cfg->i2c_bus, cfg->i2c_addr, I2C_SPEED_HZ));  // declares the bus, probes
  ERR_TRY(chip_all_off(c));
  ERR_TRY(chip_wake(c));
  // Declares the use of OE's device, locks the pin, drives it low (active low: outputs on). SYS_IO_PIN_NONE: nothing.
  ERR_TRY(sys_io_claim_output(id, &c->oe, cfg->oe_pin, false));
  c->oe.keep = true;  // release leaves it an output at its outputs-off level
  return NULL;
}

/** @brief Operations supported by PCA9685: lifecycle reset, IO PWM/level contract and shared pin handlers. */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY(CONTRACT_IO, OP_LEVEL),       OP_ENTRY_W(CONTRACT_IO, OP_TOGGLE),
    OP_ENTRY_W(CONTRACT_IO, OP_PWM_DUTY),  OP_ENTRY_W(CONTRACT_IO, OP_PWM_FREQ),
    OP_ENTRY_R(CONTRACT_IO, OP_LEVELS),
    SYS_IO_PINS_ENTRIES,
};

SYS_DEVICE_TYPE_DEFINE(PCA9685, pca9685_cfg_t, create, suspend, resume, k_ops)
