/**
 * @file device_ina3221.c
 * @brief INA3221: three-channel shunt and bus voltage monitor over I2C, type 0x0044.
 *
 * The whole device is this file: nothing includes it, the rest of the firmware reaches it by its ID and the
 * POWER_MONITOR contract (PMON): VOLTAGE, CURRENT, POWER and ALERT, whose crossings are PMON_EV_OCP_WARNING /
 * PMON_EV_OCP_CRITICAL from the chip's two alert pins.
 *
 * A reversed shunt (`inverted_mask`) reads negative and the chip compares signed, so its alert is armed at -threshold:
 * the pin is low (the alert active) while the current is under the threshold and released over it. Such an alert is
 * transparent and takes its pin for that one channel. The pin watches both edges: its rise is the event, then the limit
 * moves down by the hysteresis and its fall (the current back under it) arms the threshold again. One event per
 * excursion.
 */
#include "sys_device_driver.h"
#include "sys_device_event_contract.h"
#include "sys_event.h"
#include "sys_i2c_contract.h"
#include "sys_io_driver.h"
#include "sys_power_monitor_contract.h"

SYS_DEVICE_TYPE_DECLARE(INA3221, 0x0044)

/** @brief OWN_INA3221 operations: OP_ALERT_PIN handles edges of an alert pin (LOCAL | ALWAYS | TAIL). */
#define OWN_INA3221_OPERATIONS(X, P) \
  X(P, OP_ALERT_PIN, 0x00, cmd_none_t, sys_event_t, SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)

SYS_DEVICE_OWN_DECLARE(OWN_INA3221)

/** @brief INA3221 channel count and valid 7-bit I2C address range (A0 strap: GND / Vs+ / SDA / SCL). */
#define INA3221_CHANNELS     3u
#define INA3221_I2C_ADDR_MIN 0x40u
#define INA3221_I2C_ADDR_MAX 0x43u

/** @brief CREATE's struct (wire format). An alert pin not wired is SYS_IO_PIN_NONE. */
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;        /**< The bus's device ID (an I2C contract device) */
  uint8_t i2c_addr;       /**< 7-bit I2C address (0x40 - 0x43) */
  sys_io_pin_t crit_pin;  /**< Critical alert active-low open-drain pin */
  sys_io_pin_t warn_pin;  /**< Warning alert active-low open-drain pin */
  uint8_t inverted_mask;  /**< Bitmask of channels with inverted shunt wiring (0..7) */
  uint16_t shunt_mohm;    /**< Resistance of each channel's shunt in mOhm */
} ina3221_cfg_t;

/** @brief I2C bus rate. */
#define I2C_SPEED_HZ 400000u

/** @brief INA3221 register map. */
#define REG_CONFIG     0x00u
#define REG_SHUNT_1    0x01u  /**< + 2 per channel */
#define REG_BUS_1      0x02u  /**< + 2 per channel */
#define REG_CRITICAL_1 0x07u  /**< + 2 per channel */
#define REG_WARNING_1  0x08u  /**< + 2 per channel */
#define REG_MASK       0x0Fu

/** @brief CONFIG and MASK register bit definitions. */
#define CONFIG_DEFAULT   0x7127u
#define CONFIG_RESET     0x8000u
#define CONFIG_MODE_BITS 0x0007u     /**< Continuous shunt + bus measurement */
#define MASK_CEN         (1u << 10)  /**< Critical alert latch */
#define MASK_WEN         (1u << 11)  /**< Warning alert latch */
#define MASK_CF_SHIFT    7u          /**< Critical flags CF1..CF3 = bits 9..7 (channel 0 = bit 9) */
#define MASK_WF_SHIFT    3u          /**< Warning flags WF1..WF3 = bits 5..3 */

/** @brief ADC LSB weights and reversed-shunt alert hysteresis. */
#define UV_PER_LSB           40   /**< Shunt voltage register: 40 uV per LSB */
#define MV_PER_LSB           8    /**< Bus voltage register: 8 mV per LSB */
#define MAX_LIMIT_LSB        4095 /**< Full scale of a limit register (13 bits, signed) */
#define ALERT_HYSTERESIS_PCT 10   /**< Reversed-shunt alert re-arms this far back under its threshold */

/** @brief Index into ina_t::pin[] and ina_t::inv[]. */
enum { PIN_CRIT = 0, PIN_WARN = 1 };

/** @brief State for a reversed-shunt channel armed on one of the alert pins. */
typedef struct {
  int8_t channel;        /**< Reversed-shunt channel armed on the pin, or -1 = none */
  bool over;             /**< Channel is currently above threshold: pin waits for falling edge */
  int32_t threshold_mA;  /**< Positive trip threshold in mA */
} inverted_t;

/** @brief Driver context of one INA3221: I2C device, alert pin claims and reversed-shunt state. */
typedef struct {
  uint8_t id;              /**< Device ID */
  sys_i2c_dev_t i2c;       /**< Attached I2C device */
  sys_io_claim_t pin[2];   /**< PIN_CRIT, PIN_WARN: both edges run OP_ALERT_PIN */
  inverted_t inv[2];       /**< Reversed-shunt alert tracking per alert pin */
  uint8_t inverted_mask;   /**< Bitmask of channels with inverted shunt wiring */
  uint16_t shunt_mohm;     /**< Shunt resistance in mOhm */
  uint16_t mask;           /**< MASK_WEN / MASK_CEN as written */
} ina_t;

/** @brief Device context type for OP_DECLARE_* handlers. */
#define SYS_DEVICE_CTX ina_t

/* ---- Chip access ---- */

/**
 * @brief Reads a 16-bit big-endian INA3221 register.
 * @param[in]  c   Driver context.
 * @param[in]  reg Register address.
 * @param[out] val Register value.
 * @return NULL on success, or I2C error.
 */
static err_h chip_read(ina_t* c, uint8_t reg, uint16_t* val) {
  return sys_i2c_reg_read_u16(&c->i2c, reg, val, SYS_I2C_BE);
}

/**
 * @brief Writes a 16-bit big-endian INA3221 register.
 * @param[in] c   Driver context.
 * @param[in] reg Register address.
 * @param[in] val Value to write.
 * @return NULL on success, or I2C error.
 */
static err_h chip_write(ina_t* c, uint8_t reg, uint16_t val) {
  return sys_i2c_reg_write_u16(&c->i2c, reg, val, SYS_I2C_BE);
}

/**
 * @brief Switches continuous shunt/bus conversions on or into power-down mode.
 * @param[in] c  Driver context.
 * @param[in] on true for continuous conversions, false for power-down.
 * @return NULL on success, or I2C error.
 */
static err_h chip_set_measuring(ina_t* c, bool on) {
  return chip_write(c, REG_CONFIG, on ? CONFIG_DEFAULT : (uint16_t)(CONFIG_DEFAULT & ~CONFIG_MODE_BITS));
}

/**
 * @brief Programs REG_MASK latch bits: normal-polarity alerts latch until MASK is read; reversed-shunt alerts stay
 * transparent.
 * @param[in,out] c Driver context.
 * @return NULL on success, or I2C error.
 */
static err_h chip_set_latches(ina_t* c) {
  c->mask = (uint16_t)((c->inv[PIN_WARN].channel < 0 ? MASK_WEN : 0) | (c->inv[PIN_CRIT].channel < 0 ? MASK_CEN : 0));
  return chip_write(c, REG_MASK, c->mask);
}

/**
 * @brief Reads bus voltage of channel `ch` in millivolts.
 * @param[in]  c  Driver context.
 * @param[in]  ch Channel index (0..2).
 * @param[out] mV Bus voltage in mV.
 * @return NULL on success, or I2C error.
 */
static err_h chip_read_bus_mV(ina_t* c, uint8_t ch, int32_t* mV) {
  uint16_t raw;
  ERR_TRY(chip_read(c, (uint8_t)(REG_BUS_1 + ch * 2u), &raw));
  *mV = ((int16_t)raw >> 3) * MV_PER_LSB;
  return NULL;
}

/**
 * @brief Reads current on channel `ch` in milliamps, negated for channels marked in `inverted_mask`.
 * @param[in]  c  Driver context.
 * @param[in]  ch Channel index (0..2).
 * @param[out] mA Signed current in mA.
 * @return NULL on success, or I2C error.
 */
static err_h chip_read_current_mA(ina_t* c, uint8_t ch, int32_t* mA) {
  uint16_t raw;
  ERR_TRY(chip_read(c, (uint8_t)(REG_SHUNT_1 + ch * 2u), &raw));
  *mA = ((int16_t)raw >> 3) * UV_PER_LSB / c->shunt_mohm;  // uV / mOhm = mA
  if (c->inverted_mask & (1u << ch)) {
    *mA = -*mA;
  }
  return NULL;
}

/**
 * @brief Writes a signed current limit register in the chip's native polarity (before shunt reversal).
 * @param[in] c   Driver context.
 * @param[in] ch  Channel index (0..2).
 * @param[in] pin PIN_CRIT or PIN_WARN.
 * @param[in] mA  Limit in mA.
 * @return NULL on success, or I2C error.
 */
static err_h chip_set_limit(ina_t* c, uint8_t ch, int pin, int32_t mA) {
  const int32_t raw = mA * c->shunt_mohm / UV_PER_LSB;
  return chip_write(c, (uint8_t)((pin == PIN_CRIT ? REG_CRITICAL_1 : REG_WARNING_1) + ch * 2u),
                    (uint16_t)((int16_t)raw << 3));
}

/**
 * @brief Resets the INA3221 to defaults, clears reversed-shunt alert state, arms latches and starts measuring.
 * @param[in,out] c Driver context.
 * @return NULL on success, or I2C error.
 */
static err_h chip_reset(ina_t* c) {
  c->inv[0] = c->inv[1] = (inverted_t){.channel = -1};
  ERR_TRY(chip_write(c, REG_CONFIG, CONFIG_DEFAULT | CONFIG_RESET));
  ERR_TRY(chip_set_latches(c));
  return chip_set_measuring(c, true);
}

/**
 * @brief Publishes a PMON_EV_OCP_CRITICAL or PMON_EV_OCP_WARNING event for channel `ch`.
 * @param[in] c   Driver context.
 * @param[in] pin PIN_CRIT or PIN_WARN.
 * @param[in] ch  Channel index (0..2).
 * @param[in] mA  Measured current in mA.
 * @return NULL on success, or event publish error.
 */
static err_h publish(ina_t* c, int pin, uint8_t ch, int32_t mA) {
  return pin == PIN_CRIT ? SYS_EVENT_PUBLISH(PMON_EV_OCP_CRITICAL, c->id, ch, .mA = mA)
                         : SYS_EVENT_PUBLISH(PMON_EV_OCP_WARNING, c->id, ch, .mA = mA);
}

/* ---- POWER_MONITOR contract ---- */

/**
 * @brief Validates that channel `ch` is within `0..INA3221_CHANNELS - 1`.
 * @param[in] c  Driver context.
 * @param[in] ch Channel index.
 * @return NULL when valid, or ERR_POWER_BAD_CHANNEL.
 */
static err_h check_channel(const ina_t* c, uint8_t ch) {
  ERR_CHECK(ch < INA3221_CHANNELS, ERR_POWER_BAD_CHANNEL, .id = c->id, .channel = ch);
  return NULL;
}

/** @brief CONTRACT_PMON OP_VOLTAGE (read): returns bus voltage in mV for the channel. */
OP_DECLARE_READ(CONTRACT_PMON, OP_VOLTAGE) {
  ERR_TRY(check_channel(c, args->channel));
  int32_t mV;
  ERR_TRY(chip_read_bus_mV(c, args->channel, &mV));
  return CMD_REPLY(CONTRACT_PMON, OP_VOLTAGE, mV);
}

/** @brief CONTRACT_PMON OP_CURRENT (read): returns signed channel current in mA. */
OP_DECLARE_READ(CONTRACT_PMON, OP_CURRENT) {
  ERR_TRY(check_channel(c, args->channel));
  int32_t mA;
  ERR_TRY(chip_read_current_mA(c, args->channel, &mA));
  return CMD_REPLY(CONTRACT_PMON, OP_CURRENT, mA);
}

/** @brief CONTRACT_PMON OP_POWER (read): returns channel power in mW computed in 64 bits. */
OP_DECLARE_READ(CONTRACT_PMON, OP_POWER) {
  ERR_TRY(check_channel(c, args->channel));
  int32_t mV, mA;
  ERR_TRY(chip_read_bus_mV(c, args->channel, &mV));
  ERR_TRY(chip_read_current_mA(c, args->channel, &mA));
  return CMD_REPLY(CONTRACT_PMON, OP_POWER, sys_power_mW(mV, mA));
}

/**
 * @brief CONTRACT_PMON OP_ALERT (write): configures warning/critical OCP alert threshold; normal polarity uses latched
 * limit registers, reversed shunt uses transparent alert at -threshold on its own pin. A pin a reversed channel took
 * tells of no other channel, so an alert of one on it is refused.
 */
OP_DECLARE_WRITE(CONTRACT_PMON, OP_ALERT) {
  const uint8_t ch = args->channel;
  ERR_TRY(check_channel(c, ch));
  ERR_CHECK(args->alert <= SYS_POWER_ALERT_OCP_CRITICAL, ERR_POWER_ALERT_UNSUPPORTED, .id = c->id, .channel = ch,
            .alert = args->alert);
  const int pin = args->alert == SYS_POWER_ALERT_OCP_CRITICAL ? PIN_CRIT : PIN_WARN;
  const bool reversed = (c->inverted_mask & (1u << ch)) != 0;
  const int32_t max_mA = MAX_LIMIT_LSB * UV_PER_LSB / c->shunt_mohm;
  ERR_CHECK_RANGE(args->threshold_mA, reversed ? 1 : -max_mA, max_mA);
  inverted_t* inv = &c->inv[pin];
  // The pin watches a reversed channel already, or a reversed channel has no pin to watch it.
  ERR_CHECK((inv->channel < 0 || inv->channel == (int8_t)ch) && (!reversed || sys_io_pin_valid(c->pin[pin].pin)),
            ERR_POWER_ALERT_UNSUPPORTED, .id = c->id, .channel = ch, .alert = args->alert);
  if (!reversed) {
    return chip_set_limit(c, ch, pin, args->threshold_mA);
  }
  *inv = (inverted_t){.channel = (int8_t)ch, .threshold_mA = args->threshold_mA};
  ERR_TRY(chip_set_latches(c));
  return chip_set_limit(c, ch, pin, -args->threshold_mA);
}

/* ---- Alert pins ---- */

/**
 * @brief Handles a falling edge on a normal-polarity alert pin: reads REG_MASK (clearing latches) and publishes each
 * flagged channel.
 * @param[in] c Driver context.
 * @return First error encountered, or NULL.
 */
static err_h on_flags(ina_t* c) {
  uint16_t mask;
  ERR_TRY(chip_read(c, REG_MASK, &mask));
  err_h err = NULL;
  for (uint8_t ch = 0; ch < INA3221_CHANNELS; ch++) {
    if (c->inverted_mask & (1u << ch)) {
      continue;  // its flag is set while under the threshold, its normal state
    }
    const bool crit = (mask >> (MASK_CF_SHIFT + 2u - ch)) & 1u;
    const bool warn = (mask >> (MASK_WF_SHIFT + 2u - ch)) & 1u;
    if (!crit && !warn) {
      continue;
    }
    int32_t mA = 0;
    ERR_KEEP_FIRST(err, chip_read_current_mA(c, ch, &mA));  // a failed read still publishes (0)
    if (crit) {
      ERR_KEEP_FIRST(err, publish(c, PIN_CRIT, ch, mA));
    }
    if (warn) {
      ERR_KEEP_FIRST(err, publish(c, PIN_WARN, ch, mA));
    }
  }
  return err;
}

/**
 * @brief Handles an edge on a reversed-shunt alert pin: rising edge publishes the excursion and lowers the limit by
 * hysteresis; falling edge re-arms the original threshold.
 * @param[in,out] c      Driver context.
 * @param[in]     pin    PIN_CRIT or PIN_WARN.
 * @param[in]     rising true for rising edge, false for falling edge.
 * @return First error encountered, or NULL.
 */
static err_h on_inverted(ina_t* c, int pin, bool rising) {
  inverted_t* inv = &c->inv[pin];
  const uint8_t ch = (uint8_t)inv->channel;
  if (rising == inv->over) {
    return NULL;  // arming pulls the pin low: that fall is no event
  }
  inv->over = rising;
  if (!rising) {
    return chip_set_limit(c, ch, pin, -inv->threshold_mA);
  }
  int32_t hysteresis = inv->threshold_mA * ALERT_HYSTERESIS_PCT / 100;
  hysteresis = hysteresis < 1 ? 1 : hysteresis >= inv->threshold_mA ? inv->threshold_mA - 1 : hysteresis;
  int32_t mA = 0;
  err_h err = chip_read_current_mA(c, ch, &mA);
  ERR_KEEP_FIRST(err, publish(c, pin, ch, mA));
  ERR_KEEP_FIRST(err, chip_set_limit(c, ch, pin, -(inv->threshold_mA - hysteresis)));
  return err;
}

/** @brief OWN_INA3221 OP_ALERT_PIN (event, LOCAL | ALWAYS | TAIL): processes alert pin edges (no-op while suspended). */
OP_DECLARE_EVENT(OWN_INA3221, OP_ALERT_PIN) {
  if (sys_device_self_suspended()) {
    return NULL;
  }
  const bool rising = event->key.tag == IO_EV_RISING;
  for (int pin = 0; pin < 2; pin++) {
    const sys_io_pin_t p = c->pin[pin].pin;
    if (event->key.source != p.device || event->key.channel != p.pin) {
      continue;
    }
    if (c->inv[pin].channel >= 0) {
      return on_inverted(c, pin, rising);
    }
    return rising ? NULL : on_flags(c);
  }
  return NULL;
}

/* ---- Lifecycle ---- */

/** @brief CONTRACT_SYS_DEVICE OP_RESET (write): restores chip defaults (limits off, alerts latched, measuring). */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  return chip_reset(c);
}

/**
 * @brief Suspends the INA3221 into power-down mode (readings return the last conversion).
 * @param[in] c Driver context.
 * @return NULL on success, or I2C error.
 */
static err_h suspend(ina_t* c) {
  return chip_set_measuring(c, false);
}

/**
 * @brief Resumes continuous shunt and bus conversions. The alert latches are cleared first (MASK read): an alert that
 * was not handled while suspended holds its pin low, and no later one would give an edge.
 * @param[in] c Driver context.
 * @return NULL on success, or I2C error.
 */
static err_h resume(ina_t* c) {
  uint16_t flags;
  ERR_TRY(chip_read(c, REG_MASK, &flags));
  return chip_set_measuring(c, true);
}

/**
 * @brief Creates an INA3221 monitor: attaches I2C, resets the chip and claims optional alert pins on both edges.
 * @param[in]  id  Device ID.
 * @param[out] c   Driver context.
 * @param[in]  cfg Configuration struct.
 * @return NULL on success, or init error.
 */
static err_h create(uint8_t id, ina_t* c, const ina3221_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->i2c_addr, INA3221_I2C_ADDR_MIN, INA3221_I2C_ADDR_MAX);
  ERR_CHECK_RANGE(cfg->inverted_mask, 0, 0x07);
  ERR_CHECK_RANGE(cfg->shunt_mohm, 1, UINT16_MAX);
  c->id = id;
  c->inverted_mask = cfg->inverted_mask;
  c->shunt_mohm = cfg->shunt_mohm;
  ERR_TRY(sys_i2c_dev_attach(id, &c->i2c, cfg->i2c_bus, cfg->i2c_addr, I2C_SPEED_HZ));
  ERR_TRY(chip_reset(c));
  // Alert pins: inputs, both edges of either to OP_ALERT_PIN (inline: an I2C read), locked.
  const sys_io_pin_t pins[2] = {cfg->crit_pin, cfg->warn_pin};
  for (int pin = 0; pin < 2; pin++) {
    ERR_TRY(sys_io_claim_input(id, &c->pin[pin], pins[pin], EVT_TAG(IO_EV_MODULE, SYS_EVENT_ANY_CODE),
                               OWN_INA3221_OP_ALERT_PIN, SYS_IO_INTR_MODE_BOTH_EDGES));
  }
  return NULL;
}

/** @brief Operations supported by INA3221: lifecycle reset, PMON contract and OWN_INA3221 OP_ALERT_PIN. */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_R(CONTRACT_PMON, OP_VOLTAGE),  OP_ENTRY_R(CONTRACT_PMON, OP_CURRENT),  OP_ENTRY_R(CONTRACT_PMON, OP_POWER),
    OP_ENTRY_W(CONTRACT_PMON, OP_ALERT),
    OP_ENTRY_W(OWN_INA3221, OP_ALERT_PIN),
};

SYS_DEVICE_TYPE_DEFINE(INA3221, ina3221_cfg_t, create, suspend, resume, k_ops)
