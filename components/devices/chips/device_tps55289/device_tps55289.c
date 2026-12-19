/**
 * @file device_tps55289.c
 * @brief TPS55289: adjustable I2C buck-boost voltage regulator, type 0x0043.
 *
 * The whole device is this file: nothing includes it, the rest of the firmware reaches it by its ID, the POWER_VREG
 * contract (VREG) and its own ops (PROTECTION 0xFF01, RISE_STEP, INT).
 */
#include "board_time.h"
#include "sys_device_driver.h"
#include "sys_device_event_contract.h"
#include "sys_device_timer.h"
#include "sys_event.h"
#include "sys_i2c_contract.h"
#include "sys_io_driver.h"
#include "sys_power_vreg_contract.h"

SYS_DEVICE_TYPE_DECLARE(TPS55289, 0x0043)

/**
 * @brief OWN_TPS55289 operations (0xFFxx):
 * - OP_RISE_STEP: timer ramp/discharge step (LOCAL)
 * - OP_PROTECTION: chip protection settings R/W (tps55289_protection_t)
 * - OP_INT: FB/INT falling edge event (LOCAL | ALWAYS | TAIL)
 */

/** @brief Chip-level protection register settings (PROTECTION, both sides). */
typedef struct __attribute__((packed)) {
  uint8_t ocp_delay;   /**< OCP delay index (0=128us, 1=3.072ms, 2=6.144ms, 3=12.288ms) */
  uint8_t hiccup;      /**< 1 = restart on short circuit after 76ms, 0 = latch off */
  uint8_t fault_mask;  /**< Fault mask: bit 0 OVP, bit 1 OCP, bit 2 SCP */
  uint8_t discharge;   /**< 1 = active discharge on disable */
} tps55289_protection_t;

/** @brief OWN_TPS55289 operation table. */
#define OWN_TPS55289_OPERATIONS(X, P)                                                               \
  X(P, OP_RISE_STEP,  0x00, cmd_none_t, cmd_none_t,            SYS_DEVICE_OP_LOCAL)             \
  X(P, OP_PROTECTION, 0x01, cmd_none_t, tps55289_protection_t, 0)                               \
  X(P, OP_INT,        0x02, cmd_none_t, sys_event_t,                                            \
    SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)

SYS_DEVICE_OWN_DECLARE(OWN_TPS55289)

/** @brief Operating voltage and current limit ranges. */
#define TPS55289_MIN_VOLTAGE_MV 3000u
#define TPS55289_MAX_VOLTAGE_MV 20000u
#define TPS55289_MIN_CURRENT_MA 200u
#define TPS55289_MAX_CURRENT_MA 5500u

/** @brief Valid 7-bit I2C addresses (selected by MODE pin). */
#define TPS55289_I2C_ADDR_74 0x74u
#define TPS55289_I2C_ADDR_75 0x75u

/** @brief Protection configuration limits and fault mask bits (FB/INT active low). */
#define TPS55289_OCP_DELAY_MAX 3u     /**< VOUT_SR OCP_DELAY: 0 = 128 us, 1 = 3.072 ms, 2 = 6.144 ms, 3 = 12.288 ms */
#define TPS55289_FAULT_OVP     0x01u  /**< Enable OVP interrupt on FB/INT */
#define TPS55289_FAULT_OCP     0x02u  /**< Enable OCP interrupt on FB/INT */
#define TPS55289_FAULT_SCP     0x04u  /**< Enable SCP interrupt on FB/INT */
#define TPS55289_FAULT_ALL     0x07u  /**< All fault bits */

/** @brief CREATE's struct (wire format). If a pin is not wired, set it to SYS_IO_PIN_NONE. */
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;        /**< The bus's device ID (an I2C contract device) */
  uint8_t i2c_addr;       /**< 7-bit I2C address (0x74 or 0x75) */
  sys_io_pin_t intr_pin;  /**< Optional active-low FB/INT interrupt pin */
  sys_io_pin_t en_pin;    /**< Optional hardware enable pin */
} tps55289_cfg_t;

/* ----------------------------------------------------------------------------
 * The driver
 * ------------------------------------------------------------------------- */

/** @brief I2C rate, board shunt value and EN startup delay. */
#define I2C_SPEED_HZ        400000u
#define TPS55289_SHUNT_MOHM 10u  /**< Current sense resistor on the board */
#define EN_WAKEUP_MS        10u  /**< I2C becomes ready ~10 ms after EN rises */

/** @brief TPS55289 register addresses. */
#define REG_REF_LSB    0x00u
#define REG_IOUT_LIMIT 0x02u
#define REG_VOUT_SR    0x03u
#define REG_VOUT_FS    0x04u
#define REG_CDC        0x05u
#define REG_MODE       0x06u
#define REG_STATUS     0x07u

/** @brief Register field masks and shifts. */
#define IOUT_LIMIT_EN     0x80u    /**< Current limit on; [6:0] = VISP - VISN in 0.5 mV steps */
#define VOUT_SR_SLEW      0x03u    /**< [1:0] slew rate */
#define VOUT_SR_OCP_DELAY 0x30u    /**< [5:4] OCP response delay */
#define VOUT_FS_EXT_FB    0x80u    /**< External feedback divider */
#define VOUT_FS_INTFB     0x03u    /**< Internal feedback ratio */
#define REF_MAX           0x07FFu  /**< 11-bit reference */
#define CDC_FAULT_MASKS   0xE0u    /**< SC_MASK / OCP_MASK / OVP_MASK (bits 7/6/5 = TPS55289_FAULT_* << 5) */
#define CDC_FAULT_SHIFT   5u       /**< Bit shift for CDC fault masks */
#define MODE_OE           0x80u    /**< Output enable */
#define MODE_HICCUP       0x20u    /**< Short circuit: 76 ms off, then soft start */
#define MODE_DISCHG       0x10u    /**< Output discharge while OE is off (EN high) */
#define STATUS_SCP        0x80u    /**< Short-circuit fault status bit */
#define STATUS_OCP        0x40u    /**< Overcurrent fault status bit */
#define STATUS_OVP        0x20u    /**< Overvoltage fault status bit */

/** @brief VOUT_SR[1:0] slew rate setting: 1.25 mV/us (slowest, gentle capacitor charging). */
#define SLEW_1_25_MV_US 0

/** @brief Default output voltage and soft-rise ramp/settle constants. */
#define TPS_DEFAULT_VOLTAGE_MV 5000
#define TPS_RAMP_SETTLE_MS     1000  /**< Inrush settle window during which OCP is masked */
#define TPS_RAMP_START_MV      1000  /**< Initial ramp voltage */
#define TPS_RAMP_STEP_MV       1000  /**< Ramp voltage step */
#define TPS_RAMP_STEP_MS       50    /**< Ramp timer period */
#define TPS_SOFT_RISE_MA       1000  /**< Soft-rise current cap preventing input USB sag (>= TPS_LIMIT_FLOOR_MA) */

/** @brief Minimum current limit floor (5 mV sense offset threshold across 10 mOhm avoids false OCP). */
#define TPS_LIMIT_FLOOR_MA 500

/** @brief Default protection settings restored at create and OP_RESET. */
static const tps55289_protection_t k_default_protection = {
    .ocp_delay = 0, .hiccup = 1, .fault_mask = TPS55289_FAULT_ALL, .discharge = 0};

/** @brief Output voltage soft-rise state machine. */
typedef enum {
  RISE_IDLE = 0,  /**< Idle: wanted current limit is programmed */
  RISE_RAMP,      /**< Stepping output voltage up under soft-rise current limit */
  RISE_SETTLE,    /**< Target voltage reached: waiting out inrush settle window */
} rise_e;

/** @brief Driver context of one TPS55289 regulator. */
typedef struct {
  uint8_t id;                   /**< Device ID */
  sys_io_claim_t intr;          /**< FB/INT claim: falling edge triggers OP_INT */
  sys_io_claim_t en;            /**< Chip EN power claim: high from create, low while suspended */
  sys_i2c_dev_t i2c;            /**< Attached I2C device */
  sys_device_timer_t timer;     /**< Periodic timer driving OP_RISE_STEP */

  /* Wanted settings; EN low (suspended) clears registers, so tps_apply_config() re-writes them on resume. */
  uint16_t last_voltage_mV;       /**< Target output voltage (mV) */
  uint16_t last_current_limit_mA; /**< Target current limit (mA) */
  bool last_enable_state;         /**< Desired OE state */

  uint16_t out_mV;                /**< Last voltage written to chip (ramp position) */
  uint8_t rise;                   /**< rise_e; OCP ignored while != RISE_IDLE */
  uint64_t rise_start_ms;         /**< Uptime timestamp at start of rise/settle window */
  tps55289_protection_t prot;     /**< Active protection settings */
} tps_t;

/** @brief Device context type for OP_DECLARE_* handlers. */
#define SYS_DEVICE_CTX tps_t

/**
 * @brief Clamps a requested current limit up to TPS_LIMIT_FLOOR_MA to avoid sense-offset false OCP.
 * @param[in] mA Requested current limit in mA.
 * @return Clamped current limit in mA.
 */
static inline uint16_t tps_limit(uint16_t mA) {
  return mA < TPS_LIMIT_FLOOR_MA ? TPS_LIMIT_FLOOR_MA : mA;
}

/* ---- Chip access ---- */

/**
 * @brief Programs REG_IOUT_LIMIT from `limit_mA` (caller range-checked and floored via tps_limit()).
 * @param[in] c        Driver context.
 * @param[in] limit_mA Current limit in mA (500..5500 mA = 10..110 steps).
 * @return NULL on success, or I2C error.
 */
static err_h chip_set_current_limit(tps_t* c, uint16_t limit_mA) {
  const uint8_t steps = (uint8_t)((uint32_t)limit_mA * TPS55289_SHUNT_MOHM / 500u);  // 0.5 mV steps
  const uint8_t data = IOUT_LIMIT_EN | steps;
  return sys_i2c_reg_write(&c->i2c, REG_IOUT_LIMIT, &data, 1);
}

/**
 * @brief Writes the 11-bit output voltage reference using the chip's internal feedback ratio (VOUT_FS).
 * @param[in,out] c          Driver context.
 * @param[in]     voltage_mV Target voltage in mV (refused if outside internal divider range or external feedback).
 * @return NULL on success, ERR_POWER_EXT_FEEDBACK, ERR_RANGE, or I2C error.
 */
static err_h chip_set_voltage(tps_t* c, uint16_t voltage_mV) {
  uint8_t vout_fs = 0;
  ERR_TRY(sys_i2c_reg_read(&c->i2c, REG_VOUT_FS, &vout_fs, 1));
  /* External feedback: VOUT depends on the board's divider, which the device doesn't know (datasheet 7.3.12). Only
   * internal feedback is supported. */
  ERR_CHECK(!(vout_fs & VOUT_FS_EXT_FB), ERR_POWER_EXT_FEEDBACK, .id = c->id);
  // INTFB[1:0]: reference step (in 0.1 mV) and lowest output voltage
  static const struct {
    uint16_t step_100uV;
    uint16_t min_mV;
  } k_intfb[4] = {{25, 200}, {50, 400}, {75, 600}, {100, 800}};
  const uint32_t step = k_intfb[vout_fs & VOUT_FS_INTFB].step_100uV;
  const uint32_t min_mV = k_intfb[vout_fs & VOUT_FS_INTFB].min_mV;
  const uint32_t max_mV = min_mV + REF_MAX * step / 10u;
  ERR_CHECK_RANGE(voltage_mV, min_mV, max_mV);
  const uint16_t ref = (uint16_t)((voltage_mV - min_mV) * 10u / step);
  ERR_TRY(sys_i2c_reg_write_u16(&c->i2c, REG_REF_LSB, ref, SYS_I2C_LE));
  c->out_mV = voltage_mV;
  return NULL;
}

/**
 * @brief Writes OCP delay, hiccup/discharge bits and CDC fault masks from `c->prot` without altering OE.
 * @param[in] c Driver context.
 * @return NULL on success, or I2C error.
 */
static err_h chip_set_protection(tps_t* c) {
  const tps55289_protection_t* p = &c->prot;
  ERR_TRY(sys_i2c_reg_update(&c->i2c, REG_VOUT_SR, VOUT_SR_OCP_DELAY, (uint8_t)(p->ocp_delay << 4)));
  ERR_TRY(sys_i2c_reg_update(&c->i2c, REG_MODE, MODE_HICCUP | MODE_DISCHG,
                             (p->hiccup ? MODE_HICCUP : 0) | (p->discharge ? MODE_DISCHG : 0)));
  return sys_i2c_reg_update(&c->i2c, REG_CDC, CDC_FAULT_MASKS, (uint8_t)(p->fault_mask << CDC_FAULT_SHIFT));
}

/* ---- Rail control ---- */

/**
 * @brief Checks whether the chip is powered and answers I2C (always if EN is not wired, else when not suspended).
 * @param[in] c Driver context.
 * @return true if I2C is reachable.
 */
static bool tps_powered(const tps_t* c) {
  return !c->en.locked || !sys_device_self_suspended();
}

/**
 * @brief Drives the hardware EN pin and waits EN_WAKEUP_MS when rising so I2C comes up.
 * @param[in] c    Driver context.
 * @param[in] high true to enable chip power, false to power down.
 * @return NULL on success, or IO error.
 */
static err_h tps_set_en(tps_t* c, bool high) {
  if (!c->en.locked) {
    return NULL;
  }
  ERR_TRY(sys_io_claim_drive(&c->en, high));
  if (high) {
    board_time_delay_ms(EN_WAKEUP_MS);
  }
  return NULL;
}

/* ---- Rise: ramp + settle as timer steps ---- */

/**
 * @brief Cancels any active soft-rise ramp/settle and stops the step timer, leaving the output at its last step.
 * @param[in,out] c Driver context.
 */
static void tps_rise_cancel(tps_t* c) {
  c->rise = RISE_IDLE;
  sys_device_timer_stop(&c->timer);
}

/**
 * @brief Executes one step of the soft-rise ramp/settle state machine, restoring the user current limit and publishing
 * VREG_EV_READY once settled.
 * @param[in,out] c Driver context.
 * @return NULL on success, or I2C/event error.
 */
static err_h tps_rise_step(tps_t* c) {
  if (c->rise == RISE_RAMP) {
    const uint32_t next_mV = ((uint32_t)c->out_mV / TPS_RAMP_STEP_MV + 1u) * TPS_RAMP_STEP_MV;
    if (next_mV < c->last_voltage_mV) {
      ERR_TRY(chip_set_voltage(c, (uint16_t)next_mV));
      sys_device_timer_start(&c->timer, TPS_RAMP_STEP_MS);
      return NULL;
    }
    ERR_TRY(chip_set_voltage(c, c->last_voltage_mV));
    c->rise = RISE_SETTLE;
  }
  const uint64_t elapsed_ms = board_time_uptime_ms() - c->rise_start_ms;
  if (elapsed_ms < TPS_RAMP_SETTLE_MS) {
    sys_device_timer_start(&c->timer, TPS_RAMP_STEP_MS);
    return NULL;
  }
  ERR_TRY(chip_set_current_limit(c, tps_limit(c->last_current_limit_mA)));
  uint8_t status;
  ERR_TRY(sys_i2c_reg_read(&c->i2c, REG_STATUS, &status, 1));  // clears latched fault bits
  tps_rise_cancel(c);
  return SYS_EVENT_PUBLISH(VREG_EV_READY, c->id, 0, .mV = c->last_voltage_mV);
}

/**
 * @brief Begins a soft-rise ramp/settle sequence at the already-programmed soft-rise current limit.
 * @param[in,out] c Driver context.
 * @return NULL on success, or step error.
 */
static err_h tps_rise_run(tps_t* c) {
  c->rise = RISE_RAMP;
  c->rise_start_ms = board_time_uptime_ms();
  err_h err = tps_rise_step(c);
  if (err != NULL) {
    tps_rise_cancel(c);
  }
  return err;
}

/**
 * @brief Programs all cached settings onto the chip (called on create, resume and rail enable).
 * @param[in,out] c Driver context.
 * @return NULL on success, or I2C/ramp error.
 */
static err_h tps_apply_config(tps_t* c) {
  ERR_TRY(chip_set_protection(c));
  // Slowest output slew: voltage changes charge the output capacitors gently.
  ERR_TRY(sys_i2c_reg_update(&c->i2c, REG_VOUT_SR, VOUT_SR_SLEW, SLEW_1_25_MV_US));
  const uint16_t start_mA = c->last_enable_state ? TPS_SOFT_RISE_MA : c->last_current_limit_mA;
  ERR_TRY(chip_set_current_limit(c, tps_limit(start_mA)));
  const bool ramp = c->last_enable_state && c->last_voltage_mV > TPS_RAMP_START_MV;
  ERR_TRY(chip_set_voltage(c, ramp ? TPS_RAMP_START_MV : c->last_voltage_mV));
  ERR_TRY(sys_i2c_reg_update(&c->i2c, REG_MODE, MODE_OE, c->last_enable_state ? MODE_OE : 0));
  return c->last_enable_state ? tps_rise_run(c) : NULL;
}

/**
 * @brief Powers off the regulator for suspend/REMOVE: stops any ramp, clears OE and drives EN low (runs every step).
 * @param[in,out] c Driver context.
 * @return First error encountered, or NULL.
 */
static err_h tps_power_off(tps_t* c) {
  err_h err = NULL;
  tps_rise_cancel(c);
  ERR_KEEP_FIRST(err, sys_i2c_reg_update(&c->i2c, REG_MODE, MODE_OE, 0));
  ERR_KEEP_FIRST(err, tps_set_en(c, false));
  return err;
}

/**
 * @brief Enables or disables the regulator output via MODE_OE (re-applying full config and soft rise on enable).
 * @param[in,out] c     Driver context.
 * @param[in]     state true to enable output, false to disable.
 * @return NULL on success, or I2C/ramp error.
 */
static err_h tps_set_enable(tps_t* c, bool state) {
  if (state && c->last_enable_state) {
    return NULL;  // already on: re-applying would drop the output to the ramp start
  }
  c->last_enable_state = state;
  tps_rise_cancel(c);
  return state ? tps_apply_config(c) : sys_i2c_reg_update(&c->i2c, REG_MODE, MODE_OE, 0);
}

/* ---- POWER_VREG contract ---- */

/** @brief CONTRACT_VREG OP_ENABLE (write): starts soft rise on enable; VREG_EV_READY fires when settled. */
OP_DECLARE_WRITE(CONTRACT_VREG, OP_ENABLE) {
  ERR_CHECK(args->enable <= 1, ERR_BAD_ARG);
  return tps_set_enable(c, args->enable != 0);
}

/**
 * @brief CONTRACT_VREG OP_VOLTAGE (write): increasing while enabled triggers a soft rise and VREG_EV_READY; lowering
 * or writing while off applies immediately.
 */
OP_DECLARE_WRITE(CONTRACT_VREG, OP_VOLTAGE) {
  ERR_CHECK_RANGE(args->voltage_mV, TPS55289_MIN_VOLTAGE_MV, TPS55289_MAX_VOLTAGE_MV);
  c->last_voltage_mV = (uint16_t)args->voltage_mV;
  if (!tps_powered(c)) {
    return NULL;  // applied by the next enable
  }
  const bool higher = c->last_voltage_mV > c->out_mV;
  if (!c->last_enable_state || !higher) {
    ERR_TRY(chip_set_voltage(c, c->last_voltage_mV));
    if (c->rise == RISE_RAMP) {
      c->rise = RISE_SETTLE;  // target reached: the pending step finishes the settle
    }
    return NULL;
  }
  if (c->rise != RISE_IDLE) {
    c->rise = RISE_RAMP;  // the soft-rise limit is already on: keep ramping, new settle window
    c->rise_start_ms = board_time_uptime_ms();
    sys_device_timer_start(&c->timer, TPS_RAMP_STEP_MS);
    return NULL;
  }
  ERR_TRY(chip_set_current_limit(c, TPS_SOFT_RISE_MA));
  return tps_rise_run(c);
}

/** @brief CONTRACT_VREG OP_CURRENT (write): updates current limit (deferred until soft rise finishes if active). */
OP_DECLARE_WRITE(CONTRACT_VREG, OP_CURRENT) {
  ERR_CHECK_RANGE(args->current_mA, TPS55289_MIN_CURRENT_MA, TPS55289_MAX_CURRENT_MA);
  c->last_current_limit_mA = (uint16_t)args->current_mA;
  if (!tps_powered(c) || c->rise != RISE_IDLE) {
    return NULL;
  }
  return chip_set_current_limit(c, tps_limit(c->last_current_limit_mA));
}

/* ---- Own ops: rise step (timer), protection, INT (FB/INT pin events) ---- */

/**
 * @brief OWN_TPS55289 OP_RISE_STEP (write, LOCAL): advances soft rise; on failure cancels the rise leaving the
 * soft-rise limit active and returns the error to the timer.
 */
OP_DECLARE_WRITE(OWN_TPS55289, OP_RISE_STEP) {
  if (c->rise == RISE_IDLE) {
    sys_device_timer_stop(&c->timer);
    return NULL;
  }
  err_h err = tps_rise_step(c);
  if (err != NULL) {
    tps_rise_cancel(c);
  }
  return err;
}

/** @brief OWN_TPS55289 OP_PROTECTION (write): stores protection settings and applies them immediately if powered. */
OP_DECLARE_WRITE(OWN_TPS55289, OP_PROTECTION) {
  ERR_CHECK_RANGE(args->ocp_delay, 0, TPS55289_OCP_DELAY_MAX);
  ERR_CHECK_RANGE(args->fault_mask, 0, TPS55289_FAULT_ALL);
  ERR_CHECK(args->hiccup <= 1 && args->discharge <= 1, ERR_BAD_ARG);
  c->prot = *args;
  return tps_powered(c) ? chip_set_protection(c) : NULL;
}

/** @brief OWN_TPS55289 OP_PROTECTION (read): returns the stored protection settings. */
OP_DECLARE_READ(OWN_TPS55289, OP_PROTECTION) {
  return cmd_reply(out, &c->prot, sizeof(c->prot));
}

/**
 * @brief OWN_TPS55289 OP_INT (event, LOCAL | ALWAYS | TAIL): reads REG_STATUS on FB/INT falling edge and publishes
 * OVP, OCP (when idle) and SCP events.
 */
OP_DECLARE_EVENT(OWN_TPS55289, OP_INT) {
  if (!tps_powered(c)) {
    return NULL;  // EN low or suspended: nothing to read, no fault possible
  }
  uint8_t status;
  ERR_TRY(sys_i2c_reg_read(&c->i2c, REG_STATUS, &status, 1));  // clears latched fault bits
  err_h err = NULL;
  if (status & STATUS_OVP) {
    ERR_KEEP_FIRST(err, SYS_EVENT_PUBLISH(VREG_EV_OVP, c->id, 0, .mV = c->last_voltage_mV));
  }
  if ((status & STATUS_OCP) && c->rise == RISE_IDLE) {
    ERR_KEEP_FIRST(err, SYS_EVENT_PUBLISH(VREG_EV_OCP, c->id, 0, .mA = c->last_current_limit_mA));
  }
  if (status & STATUS_SCP) {
    ERR_KEEP_FIRST(err, SYS_EVENT_PUBLISH(VREG_EV_SCP, c->id, 0));
  }
  return err;
}

/* ---- Lifecycle ---- */

/** @brief CONTRACT_SYS_DEVICE OP_RESET (write): disables output (OE) and restores 5 V, minimum current and default protection. */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  ERR_TRY(tps_set_enable(c, false));
  c->last_voltage_mV = TPS_DEFAULT_VOLTAGE_MV;
  c->last_current_limit_mA = TPS55289_MIN_CURRENT_MA;
  c->prot = k_default_protection;
  return tps_apply_config(c);
}

/**
 * @brief Suspends the TPS55289: disables output and pulls EN low while keeping `last_enable_state` for resume.
 * @param[in,out] c Driver context.
 * @return First error encountered, or NULL.
 */
static err_h suspend(tps_t* c) {
  return tps_power_off(c);
}

/**
 * @brief Resumes the TPS55289: drives EN high and re-applies settings (soft-rising if enabled); powers off on error.
 * @param[in,out] c Driver context.
 * @return NULL on success, or IO/I2C error.
 */
static err_h resume(tps_t* c) {
  err_h err = tps_set_en(c, true);
  if (err == NULL) {
    err = tps_apply_config(c);
  }
  if (err != NULL) {
    ERR_KEEP_FIRST(err, tps_power_off(c));
  }
  return err;
}

/**
 * @brief Creates a TPS55289 regulator: validates address, initializes defaults and timer, drives EN high, probes I2C,
 * claims FB/INT and writes initial chip configuration.
 * @param[in]  id  Device ID.
 * @param[out] c   Driver context.
 * @param[in]  cfg Configuration struct.
 * @return NULL on success, or init error.
 */
static err_h create(uint8_t id, tps_t* c, const tps55289_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->i2c_addr, TPS55289_I2C_ADDR_74, TPS55289_I2C_ADDR_75);
  c->id = id;
  c->last_voltage_mV = TPS_DEFAULT_VOLTAGE_MV;
  c->last_current_limit_mA = TPS55289_MIN_CURRENT_MA;
  c->prot = k_default_protection;
  ERR_TRY(sys_device_timer_init(id, &c->timer, OWN_TPS55289_OP_RISE_STEP));

  // EN must be driven high before the I2C probe below - the TPS55289's I2C interface is unavailable while EN is
  // low/floating, so probing first would always fail with ERR_I2C_DEV_NOT_FOUND on a fresh boot.
  ERR_TRY(sys_io_claim_output(id, &c->en, cfg->en_pin, false));
  ERR_TRY(tps_set_en(c, true));
  err_h err = sys_i2c_dev_attach(id, &c->i2c, cfg->i2c_bus, cfg->i2c_addr, I2C_SPEED_HZ);
  if (err == NULL) {
    err = sys_io_claim_input(id, &c->intr, cfg->intr_pin, IO_EV_FALLING, OWN_TPS55289_OP_INT,
                             SYS_IO_INTR_MODE_FALLING_EDGE);
  }
  if (err == NULL) {
    err = tps_apply_config(c);
  }
  if (err != NULL) {
    return err;  // keep is still false: the rollback resets EN
  }
  c->en.keep = true;  // on REMOVE (after suspend drove EN low), release leaves it an output driven low
  return NULL;
}

/** @brief Operations supported by TPS55289: reset, VREG contract and OWN_TPS55289 ops. */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_W(CONTRACT_VREG, OP_ENABLE),  OP_ENTRY_W(CONTRACT_VREG, OP_VOLTAGE),  OP_ENTRY_W(CONTRACT_VREG, OP_CURRENT),
    OP_ENTRY_W(OWN_TPS55289, OP_RISE_STEP),
    OP_ENTRY(OWN_TPS55289, OP_PROTECTION),
    OP_ENTRY_W(OWN_TPS55289, OP_INT),
};

SYS_DEVICE_TYPE_DEFINE(TPS55289, tps55289_cfg_t, create, suspend, resume, k_ops)
