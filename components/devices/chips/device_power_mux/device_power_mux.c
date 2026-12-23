/**
 * @file device_power_mux.c
 * @brief Power mux: two switched sources into one load (the LM73100 ideal diodes that feed an H-bridge), each switched
 * by an enable pin of another device. The whole device is this file: nothing includes it, the rest of the firmware
 * reaches it by its ID and the POWER_SUPPLY contract (SUPPLY). Break before make: the source that is on goes off, the
 * switch delay passes, then the new one goes on, so the two are never on together.
 */
#include "board_time.h"
#include "sys_device_driver.h"
#include "sys_io_driver.h"
#include "sys_power_supply_contract.h"

SYS_DEVICE_TYPE_DECLARE(POWER_MUX, 0x004A)

#define POWER_MUX_MIN_SWITCH_DELAY_MS 1u
#define POWER_MUX_MAX_SWITCH_DELAY_MS 100u

/** @brief CREATE's struct (wire format). */
typedef struct __attribute__((packed)) {
  sys_io_pin_t en_a_pin;    /**< Source A enable control pin */
  sys_io_pin_t en_b_pin;    /**< Source B enable control pin */
  uint8_t active_level;     /**< 1 = active high, 0 = active low */
  uint8_t switch_delay_ms;  /**< Break-before-make delay in ms */
} power_mux_cfg_t;

/** @brief Driver context of the mux: its enable claims, the source on now, and the source chosen. */
typedef struct {
  uint8_t id;
  sys_io_claim_t en[2];  // source A, source B: locked outputs
  bool active_high;
  uint8_t switch_delay_ms;
  uint8_t source;        // sys_power_supply_source_e: what is on now, or may be: OFF only once its pin was written off
  uint8_t wanted;        // what was chosen: RESUME restores it
} mux_t;

#define SYS_DEVICE_CTX mux_t

/**
 * @brief Turns both sources off (both enable pins to the inactive level). Every pin is written, even if one fails. The
 * source that was on stays the one that is on when its own pin could not be written, so the next call tries again.
 * @param c Driver context
 * @return The first error, or NULL
 */
static err_h mux_off(mux_t* c) {
  err_h err = NULL;
  for (uint8_t i = 0; i < 2; i++) {
    const err_h pin_err = sys_io_claim_drive(&c->en[i], !c->active_high);
    if (pin_err == NULL && c->source == (i == 0 ? SYS_POWER_SUPPLY_A : SYS_POWER_SUPPLY_B)) {
      c->source = SYS_POWER_SUPPLY_OFF;
    }
    ERR_KEEP_FIRST(err, pin_err);
  }
  return err;
}

/**
 * @brief Switches to target, break before make: the new source goes on only once the old one's pin was written off, and
 * goes off again when its own pin fails. When a source was on, it waits the configured switch delay (at most
 * POWER_MUX_MAX_SWITCH_DELAY_MS) between the two: a bounded wait inside an op.
 * @param c      Driver context
 * @param target SYS_POWER_SUPPLY_OFF, SYS_POWER_SUPPLY_A or SYS_POWER_SUPPLY_B
 * @return NULL on success, else the pin error
 */
static err_h mux_apply(mux_t* c, uint8_t target) {
  if (c->source == target) {
    return NULL;
  }
  const bool was_on = c->source != SYS_POWER_SUPPLY_OFF;
  ERR_TRY(mux_off(c));
  if (target == SYS_POWER_SUPPLY_OFF) {
    return NULL;
  }
  if (was_on) {
    board_time_delay_ms(c->switch_delay_ms);
  }
  c->source = target;  // before the write: a failed one may have reached the pin
  err_h err = sys_io_claim_drive(&c->en[target == SYS_POWER_SUPPLY_A ? 0 : 1], c->active_high);
  if (err != NULL) {
    ERR_KEEP_FIRST(err, mux_off(c));
  }
  return err;
}

/*******************************************************************************
 * @brief CONTRACT_SUPPLY OP_SOURCE write: chooses the source (OFF, A or B), remembers it for RESUME, and applies it.
 * @param c    Driver context
 * @param args New source (sys_power_supply_source_e)
 * @param[out] out Unused
 * @return NULL on success, else ERR_RANGE for a source out of range, or a pin error
 ******************************************************************************/
OP_DECLARE_WRITE(CONTRACT_SUPPLY, OP_SOURCE) {
  ERR_CHECK_RANGE(args->source, SYS_POWER_SUPPLY_OFF, SYS_POWER_SUPPLY_B);
  c->wanted = args->source;
  return mux_apply(c, c->wanted);
}

/**
 * @brief CONTRACT_SUPPLY OP_SOURCE read: the source on now.
 * @param c    Driver context
 * @param args Unused
 * @param[out] out Reply: source
 * @return The reply from CMD_REPLY
 */
OP_DECLARE_READ(CONTRACT_SUPPLY, OP_SOURCE) {
  return CMD_REPLY(CONTRACT_SUPPLY, OP_SOURCE, .source = c->source);
}

/*******************************************************************************
 * @brief CONTRACT_SYS_DEVICE OP_RESET write: both sources off, nothing chosen.
 * @param c    Driver context
 * @param args Unused
 * @param[out] out Unused
 * @return NULL on success, else the first pin error
 ******************************************************************************/
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  c->wanted = SYS_POWER_SUPPLY_OFF;
  return mux_off(c);
}

/**
 * @brief Suspends: both sources off; the chosen source is kept for resume.
 * @param c Driver context
 * @return The first pin error, or NULL
 */
static err_h suspend(mux_t* c) {
  return mux_off(c);
}

/**
 * @brief Resumes: applies the chosen source again.
 * @param c Driver context
 * @return NULL on success, else a pin error
 */
static err_h resume(mux_t* c) {
  return mux_apply(c, c->wanted);
}

/**
 * @brief Creates the mux: checks the config (active level, switch delay, two distinct valid pins), then claims both
 * enable pins as outputs at the inactive level.
 * @param id  Device ID
 * @param c   Driver context
 * @param cfg Config: enable pins, active level, switch delay in ms
 * @return NULL on success, else ERR_BAD_ARG, ERR_RANGE, ERR_DEV_BAD_PIN, or a pin error
 */
static err_h create(uint8_t id, mux_t* c, const power_mux_cfg_t* cfg) {
  ERR_CHECK(cfg->active_level <= 1, ERR_BAD_ARG);
  ERR_CHECK_RANGE(cfg->switch_delay_ms, POWER_MUX_MIN_SWITCH_DELAY_MS, POWER_MUX_MAX_SWITCH_DELAY_MS);
  // Each switch has its own pin: one pin for both could switch the two sources on together.
  ERR_CHECK(sys_io_pin_valid(cfg->en_a_pin), ERR_DEV_BAD_PIN, .id = id, .pin = cfg->en_a_pin.pin);
  ERR_CHECK(sys_io_pin_valid(cfg->en_b_pin), ERR_DEV_BAD_PIN, .id = id, .pin = cfg->en_b_pin.pin);
  ERR_CHECK(cfg->en_a_pin.device != cfg->en_b_pin.device || cfg->en_a_pin.pin != cfg->en_b_pin.pin, ERR_DEV_BAD_PIN,
            .id = id, .pin = cfg->en_b_pin.pin);
  c->id = id;
  c->active_high = cfg->active_level != 0;
  c->switch_delay_ms = cfg->switch_delay_ms;
  // Both off when the pins are taken: nothing is fed until a source is chosen. Kept off on REMOVE.
  ERR_TRY(sys_io_claim_output(id, &c->en[0], cfg->en_a_pin, !c->active_high));
  ERR_TRY(sys_io_claim_output(id, &c->en[1], cfg->en_b_pin, !c->active_high));
  c->en[0].keep = c->en[1].keep = true;
  return NULL;
}

/** @brief Op table: the device's reset and the SUPPLY source ops. */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY(CONTRACT_SUPPLY, OP_SOURCE),
};

SYS_DEVICE_TYPE_DEFINE(POWER_MUX, power_mux_cfg_t, create, suspend, resume, k_ops)
