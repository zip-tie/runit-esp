/**
 * @file device_drv8962.c
 * @brief DRV8962: quad half-bridge motor driver (pin-mapped, no bus), type 0x0049.
 *
 * The whole device is this file: nothing includes it, the rest of the firmware reaches it by its ID, the HBRIDGE
 * contract, POWER_MONITOR (PMON: a channel's current, only with its IPROPI pins wired) and its own ops (the current
 * limit, a channel's fault, the live settings).
 *
 * The half bridges are two full bridges (channel 0 = OUT1+OUT2, channel 1 = OUT3+OUT4) or four half bridges, by
 * `topology`. IN1..IN4 carry the PWM, EN1..EN4 enable the half bridges, IPROPI1..IPROPI4 are the current sense outputs
 * (ADC pins, each armed at the current limit), nSLEEP wakes and resets the chip, nFAULT reports a fault and VREF (a DAC
 * pin) sets the chopping current of the whole chip. A fault is latched per channel until CLEAR_FAULT: with
 * `turn_off_at_ocp` the channel brakes, and HBRIDGE_EV_* is published once.
 */
#include <string.h>

#include "board_time.h"
#include "sys_device_driver.h"
#include "sys_device_event_contract.h"
#include "sys_event.h"
#include "sys_hbridge_contract.h"
#include "sys_io_driver.h"
#include "sys_power_monitor_contract.h"

SYS_DEVICE_TYPE_DECLARE(DRV8962, 0x0049)

/** @brief Maximum programmable chopping current limit in mA. */
#define DRV8962_CURRENT_LIMIT_MAX_MA 10000u

/** @brief Half-bridge pairing topology. */
//#ref-enum @alias DRV8962 Topology
typedef enum drv8962_topology_e {
  DRV8962_TOPOLOGY_2_FULL_BRIDGES = 0,  //@alias Two full bridges @description Two full bridges: ch0 (OUT1+OUT2), ch1 (OUT3+OUT4)
  DRV8962_TOPOLOGY_4_HALF_BRIDGES = 1,  //@alias Four half bridges @description Four half bridges: ch0..ch3 (OUT1..OUT4)
} drv8962_topology_e;

/** @brief LIMIT's value. */
typedef struct __attribute__((packed)) {
  uint32_t limit_mA;  /**< Current limit in mA, every channel (0 = no limit) */
} drv8962_limit_t;

/** @brief FAULT's answer. */
typedef struct __attribute__((packed)) {
  uint8_t fault;   /**< 1 = fault present, 0 = no fault */
  uint8_t reason;  /**< Fault reason (sys_hbridge_fault_reason_e) */
} drv8962_fault_t;

/** @brief SETTINGS' value, both sides: the settings of drv8962_cfg_t that change live, with the same names. */
typedef struct __attribute__((packed)) {
  uint8_t topology;           /**< drv8962_topology_e */
  uint32_t current_limit_mA;  /**< The chip's current limit, every channel; 0 = disabled */
  uint8_t turn_off_at_ocp;    /**< 1 = brake a channel over the limit */
} drv8962_settings_t;

/**
 * @brief OWN_DRV8962 operations:
 * - OP_CURRENT_LIMIT: chip chopping limit (VREF) across all channels
 * - OP_CLEAR_FAULT: nSLEEP reset pulse clearing latches and braking the channel
 * - OP_FAULT: read a channel's latched fault state
 * - OP_SETTINGS: live topology/limit/OCP-brake settings (R/W)
 * - OP_PIN: nFAULT falling edge or IPROPI rising edge (LOCAL | ALWAYS | TAIL)
 */
#define OWN_DRV8962_OPERATIONS(X, P)                                                       \
  X(P, OP_CURRENT_LIMIT, 0x00, cmd_none_t,             drv8962_limit_t,        0)          \
  X(P, OP_CLEAR_FAULT,   0x01, cmd_none_t,             hbridge_channel_args_t, 0)          \
  X(P, OP_FAULT,         0x02, hbridge_channel_args_t, drv8962_fault_t,        0)          \
  X(P, OP_SETTINGS,      0x03, cmd_none_t,             drv8962_settings_t,     0)          \
  X(P, OP_PIN,           0x04, cmd_none_t,             sys_event_t,                        \
    SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)

SYS_DEVICE_OWN_DECLARE(OWN_DRV8962)

/** @brief Indices into drv8962_cfg_t::pin and drv_t::pin. */
enum {
  PIN_IN1 = 0,     /**< First PWM input pin (IN1..IN4) */
  PIN_EN1 = 4,     /**< First half-bridge enable pin (EN1..EN4) */
  PIN_IPROPI1 = 8, /**< First current-sense ADC pin (IPROPI1..IPROPI4) */
  PIN_NSLEEP = 12, /**< Sleep/reset output pin */
  PIN_NFAULT = 13, /**< Fault open-drain input pin */
  PIN_VREF = 14,   /**< Current-limit DAC reference pin */
  DRV8962_PINS = 15,
};

/** @brief CREATE's struct (wire format). A signal not wired is SYS_IO_PIN_NONE. */
typedef struct __attribute__((packed)) {
  uint8_t topology;                /**< Half-bridge topology (drv8962_topology_e) */
  sys_io_pin_t pin[DRV8962_PINS];  /**< Signals mapped to external device pins */
  uint32_t pwm_freq_Hz;            /**< PWM frequency (0 selects 20 kHz default) */
  uint32_t ripropi_ohms[4];        /**< Current-sense resistor for each half bridge */
  uint32_t current_limit_mA;       /**< The chip's current limit, every channel (one VREF); 0 = disabled */
  uint8_t turn_off_at_ocp;         /**< 1 = brake channel upon overcurrent, 0 = continue */
} drv8962_cfg_t;

/** @brief Hardware constants, timing delays and current-sensing parameters. */
#define HALF_BRIDGES          4u
#define PWM_FREQ_DEFAULT_HZ   20000u
#define RIPROPI_DEFAULT_OHMS  3090u
#define DRIVE_DEADBAND        20     /**< Full-bridge drive below this (0.5%) brakes */
#define WAKE_DELAY_MS         2u     /**< tWAKE: 1.2 ms max before inputs are sampled */
#define SLEEP_PULSE_US        30u    /**< nSLEEP low pulse width to clear fault latches */
#define SLEEP_WAKE_US         1000u  /**< Wake delay after nSLEEP pulse */
#define VREF_MIN_MV           50u    /**< Floating VREF sets an undefined threshold: always 50..3300 mV */
#define VREF_MAX_MV           3300u  /**< Maximum VREF DAC voltage */
#define AIPROPI_UA_PER_A      212u   /**< IPROPI gain: 212 uA/A, so I(mA) = V(mV) * 10^6 / (212 * R) */
#define IPROPI_HYSTERESIS_PCT 10u    /**< IPROPI ADC window hysteresis (% below threshold) */
#define IPROPI_SAMPLES        2u     /**< Consecutive over-limit samples before tripping (filters PWM spikes) */

/** @brief Per-channel drive and latched fault state. */
typedef struct {
  int16_t drive;   /**< Last commanded drive */
  int32_t last_mA; /**< Last sampled channel current in mA */
  bool fault;      /**< True when a fault is latched on this channel */
  uint8_t reason;  /**< sys_hbridge_fault_reason_e */
} channel_t;

/** @brief Driver context of one DRV8962: topology, pin claims, sense resistors and per-channel state. */
typedef struct {
  uint8_t id;                         /**< Device ID */
  uint8_t topology;                   /**< drv8962_topology_e */
  bool turn_off_at_ocp;               /**< Brake channel automatically on fault/OCP */
  /** Every signal, each locked: EN and nSLEEP outputs, nFAULT an input, IN (PWM), IPROPI (ADC) and VREF (DAC). */
  sys_io_claim_t pin[DRV8962_PINS];
  uint32_t ripropi_ohms[HALF_BRIDGES]; /**< Sense resistor value per half bridge (ohms) */
  uint32_t current_limit_mA;          /**< Active chopping limit across all channels (0 = none) */
  channel_t ch[HALF_BRIDGES];         /**< Per-channel state */
} drv_t;

/** @brief Device context type for OP_DECLARE_* handlers. */
#define SYS_DEVICE_CTX drv_t

/**
 * @brief Checks whether pin slot `idx` is wired (not SYS_IO_PIN_NONE).
 * @param[in] c   Driver context.
 * @param[in] idx Pin slot index (PIN_*).
 * @return true if wired.
 */
static bool has_pin(const drv_t* c, uint8_t idx) {
  return sys_io_pin_valid(c->pin[idx].pin);
}

/**
 * @brief Number of logical channels in the active topology (2 full bridges or 4 half bridges).
 * @param[in] c Driver context.
 * @return Channel count (2 or 4).
 */
static uint8_t channel_count(const drv_t* c) {
  return c->topology == DRV8962_TOPOLOGY_2_FULL_BRIDGES ? 2 : 4;
}

/**
 * @brief First half-bridge index belonging to logical channel `ch`.
 * @param[in] c  Driver context.
 * @param[in] ch Logical channel index.
 * @return Half-bridge index (0..3).
 */
static uint8_t first_bridge(const drv_t* c, uint8_t ch) {
  return c->topology == DRV8962_TOPOLOGY_2_FULL_BRIDGES ? (uint8_t)(ch * 2u) : ch;
}

/**
 * @brief Last half-bridge index belonging to logical channel `ch`.
 * @param[in] c  Driver context.
 * @param[in] ch Logical channel index.
 * @return Half-bridge index (0..3).
 */
static uint8_t last_bridge(const drv_t* c, uint8_t ch) {
  return (uint8_t)(first_bridge(c, ch) + (c->topology == DRV8962_TOPOLOGY_2_FULL_BRIDGES ? 1u : 0u));
}

/**
 * @brief Validates that logical channel `ch` exists in the current topology.
 * @param[in] c  Driver context.
 * @param[in] ch Logical channel index.
 * @return NULL when valid, or ERR_DEV_BAD_PIN.
 */
static err_h check_channel(const drv_t* c, uint8_t ch) {
  ERR_CHECK(ch < channel_count(c), ERR_DEV_BAD_PIN, .id = c->id, .pin = ch);
  return NULL;
}

/* ---- Current ---- */

/**
 * @brief Converts `c->current_limit_mA` into the corresponding IPROPI/VREF voltage in mV for sense resistor `ohms`.
 * @param[in] c    Driver context.
 * @param[in] ohms IPROPI sense resistor value in ohms.
 * @return Voltage in mV, clamped to UINT16_MAX.
 */
static uint32_t limit_mV(const drv_t* c, uint32_t ohms) {
  const uint64_t mV = (uint64_t)c->current_limit_mA * AIPROPI_UA_PER_A * ohms / 1000000u;
  return mV > UINT16_MAX ? UINT16_MAX : (uint32_t)mV;
}

/**
 * @brief Reads a channel's current in mA (for a full bridge, the larger half bridge; 0 if no IPROPI wired) and caches
 * it in `c->ch[ch].last_mA`.
 * @param[in,out] c      Driver context.
 * @param[in]     ch     Logical channel index.
 * @param[out]    out_mA Measured current in mA.
 * @return NULL on success, or ADC read error.
 */
static err_h read_current_mA(drv_t* c, uint8_t ch, int32_t* out_mA) {
  *out_mA = 0;
  for (uint8_t b = first_bridge(c, ch); b <= last_bridge(c, ch); b++) {
    if (!has_pin(c, PIN_IPROPI1 + b)) {
      continue;
    }
    int32_t mV = 0;
    ERR_TRY(sys_io_get_voltage(c->pin[PIN_IPROPI1 + b].pin, &mV));
    const int32_t mA = (int32_t)(((int64_t)mV * 1000000) / ((int64_t)AIPROPI_UA_PER_A * c->ripropi_ohms[b]));
    *out_mA = mA > *out_mA ? mA : *out_mA;
  }
  c->ch[ch].last_mA = *out_mA;
  return NULL;
}

/**
 * @brief Checks whether `mA` meets or exceeds the configured `current_limit_mA`.
 * @param[in] c  Driver context.
 * @param[in] mA Measured current in mA.
 * @return true when a limit is active and `mA >= current_limit_mA`.
 */
static bool over_limit(const drv_t* c, int32_t mA) {
  return c->current_limit_mA > 0 && mA >= 0 && (uint32_t)mA >= c->current_limit_mA;
}

/**
 * @brief Drives VREF from `c->current_limit_mA` using the smallest IPROPI resistor so no half bridge exceeds the limit;
 * drives VREF_MAX_MV when no limit is set.
 * @param[in] c Driver context.
 * @return NULL on success, or DAC write error.
 */
static err_h apply_vref(drv_t* c) {
  if (!has_pin(c, PIN_VREF)) {
    return NULL;
  }
  uint32_t ohms = c->ripropi_ohms[0];
  for (uint8_t b = 1; b < HALF_BRIDGES; b++) {
    ohms = c->ripropi_ohms[b] < ohms ? c->ripropi_ohms[b] : ohms;
  }
  uint32_t mV = limit_mV(c, ohms);
  mV = mV == 0 || mV > VREF_MAX_MV ? VREF_MAX_MV : mV < VREF_MIN_MV ? VREF_MIN_MV : mV;
  return SYS_IO_WRITE(c->pin[PIN_VREF].pin, OP_VOLTAGE, .voltage_mV = (int32_t)mV);
}

/**
 * @brief Arms or disables the ADC window interrupt on every wired IPROPI pin according to `c->current_limit_mA`.
 * @param[in] c Driver context.
 * @return First IO error encountered, or NULL.
 */
static err_h arm_ipropi(drv_t* c) {
  err_h err = NULL;
  for (uint8_t b = 0; b < HALF_BRIDGES; b++) {
    if (!has_pin(c, PIN_IPROPI1 + b)) {
      continue;
    }
    const uint16_t up = (uint16_t)limit_mV(c, c->ripropi_ohms[b]);
    const sys_io_intr_cfg_t cfg = {
        .mode = up > 0 ? SYS_IO_INTR_MODE_RISING_EDGE : SYS_IO_INTR_DISABLE,
        .adc = {.threshold_up_mV = up, .hysteresis_mV = (uint16_t)(up * IPROPI_HYSTERESIS_PCT / 100u),
                .event_counter_threshold = IPROPI_SAMPLES}};
    ERR_KEEP_FIRST(err, SYS_IO_WRITE(c->pin[PIN_IPROPI1 + b].pin, OP_INTR, .cfg = cfg));
  }
  return err;
}

/**
 * @brief Updates the chopping current limit: applies VREF first (rolling back on failure), then arms IPROPI windows.
 * @param[in,out] c        Driver context.
 * @param[in]     limit_mA New current limit in mA (0 = disabled).
 * @return NULL on success, or IO error.
 */
static err_h set_limit(drv_t* c, uint32_t limit_mA) {
  const uint32_t old = c->current_limit_mA;
  c->current_limit_mA = limit_mA;
  err_h err = apply_vref(c);
  if (err != NULL) {
    c->current_limit_mA = old;
    return err;
  }
  return arm_ipropi(c);
}

/* ---- Outputs ---- */

/**
 * @brief Writes PWM duty to half-bridge input `IN1 + bridge` if wired.
 * @param[in] c      Driver context.
 * @param[in] bridge Half-bridge index (0..3).
 * @param[in] duty   PWM duty value.
 * @return NULL on success, or IO write error.
 */
static err_h set_in(drv_t* c, uint8_t bridge, uint32_t duty) {
  return has_pin(c, PIN_IN1 + bridge) ? SYS_IO_WRITE(c->pin[PIN_IN1 + bridge].pin, OP_PWM_DUTY, .duty = duty) : NULL;
}

/**
 * @brief Halts channel `ch` (brake: EN high, coast: EN low) with IN low; writes every pin even if one fails.
 * @param[in,out] c     Driver context.
 * @param[in]     ch    Logical channel index.
 * @param[in]     brake true to brake, false to coast.
 * @return First IO error encountered, or NULL.
 */
static err_h chip_halt(drv_t* c, uint8_t ch, bool brake) {
  err_h err = NULL;
  for (uint8_t b = first_bridge(c, ch); b <= last_bridge(c, ch); b++) {
    ERR_KEEP_FIRST(err, sys_io_claim_drive(&c->pin[PIN_EN1 + b], brake));
    ERR_KEEP_FIRST(err, set_in(c, b, 0));
  }
  c->ch[ch].drive = 0;
  return err;
}

/**
 * @brief Halts every logical channel (brake or coast), reaching every channel even on error.
 * @param[in,out] c     Driver context.
 * @param[in]     brake true to brake, false to coast.
 * @return First IO error encountered, or NULL.
 */
static err_h halt_all(drv_t* c, bool brake) {
  err_h err = NULL;
  for (uint8_t ch = 0; ch < channel_count(c); ch++) {
    ERR_KEEP_FIRST(err, chip_halt(c, ch, brake));
  }
  return err;
}

/**
 * @brief Drives channel `ch`: full bridges use slow decay (100% + complement PWM); half bridges drive IN directly.
 * @param[in,out] c     Driver context.
 * @param[in]     ch    Logical channel index.
 * @param[in]     drive Signed drive value (`-SYS_HBRIDGE_DRIVE_MAX..SYS_HBRIDGE_DRIVE_MAX`).
 * @return NULL on success, or IO error.
 */
static err_h chip_drive(drv_t* c, uint8_t ch, int16_t drive) {
  const bool full = c->topology == DRV8962_TOPOLOGY_2_FULL_BRIDGES;
  if (full && drive > -DRIVE_DEADBAND && drive < DRIVE_DEADBAND) {
    return chip_halt(c, ch, true);
  }
  const uint8_t b1 = first_bridge(c, ch), b2 = last_bridge(c, ch);
  for (uint8_t b = b1; b <= b2; b++) {
    ERR_TRY(sys_io_claim_drive(&c->pin[PIN_EN1 + b], true));
  }
  const uint32_t duty = (uint32_t)(drive < 0 ? -drive : drive) * IO_PWM_DUTY_MAX / SYS_HBRIDGE_DRIVE_MAX;
  if (full) {
    ERR_TRY(set_in(c, b1, drive > 0 ? IO_PWM_DUTY_MAX : IO_PWM_DUTY_MAX - duty));
    ERR_TRY(set_in(c, b2, drive > 0 ? IO_PWM_DUTY_MAX - duty : IO_PWM_DUTY_MAX));
  } else {
    ERR_TRY(set_in(c, b1, duty));
  }
  c->ch[ch].drive = drive;
  return NULL;
}

/* ---- Faults ---- */

/**
 * @brief Latches a fault on channel `ch` and brakes it when `turn_off_at_ocp` is set; caller publishes the event.
 * @param[in,out] c      Driver context.
 * @param[in]     ch     Logical channel index.
 * @param[in]     reason sys_hbridge_fault_reason_e.
 * @return NULL on success, or halt error.
 */
static err_h mark_fault(drv_t* c, uint8_t ch, uint8_t reason) {
  c->ch[ch].fault = true;
  c->ch[ch].reason = reason;
  return c->turn_off_at_ocp ? chip_halt(c, ch, true) : NULL;
}

/**
 * @brief Publishes the HBRIDGE_EV_* event matching channel `ch`'s latched fault reason.
 * @param[in] c  Driver context.
 * @param[in] ch Logical channel index.
 * @return NULL on success, or event publish error.
 */
static err_h publish_fault(const drv_t* c, uint8_t ch) {
  const int32_t mA = c->ch[ch].last_mA;
  switch (c->ch[ch].reason) {
    case SYS_HBRIDGE_FAULT_OVERCURRENT:
      return SYS_EVENT_PUBLISH(HBRIDGE_EV_OVERCURRENT, c->id, ch, .mA = mA);
    case SYS_HBRIDGE_FAULT_THERMAL_OR_UVLO:
      return SYS_EVENT_PUBLISH(HBRIDGE_EV_THERMAL_OR_UVLO, c->id, ch, .mA = mA);
    default:
      return SYS_EVENT_PUBLISH(HBRIDGE_EV_EXTERNAL, c->id, ch, .mA = mA);
  }
}

/**
 * @brief Latches and publishes an overcurrent fault on channel `ch` once (no-op if already faulted).
 * @param[in,out] c  Driver context.
 * @param[in]     ch Logical channel index.
 * @return First error encountered, or NULL.
 */
static err_h latch_overcurrent(drv_t* c, uint8_t ch) {
  if (c->ch[ch].fault) {
    return NULL;
  }
  err_h err = mark_fault(c, ch, SYS_HBRIDGE_FAULT_OVERCURRENT);
  ERR_KEEP_FIRST(err, publish_fault(c, ch));
  return err;
}

/**
 * @brief Handles nFAULT falling edge: attributes fault to over-limit channels, else the sole driving channel, else
 * all channels as thermal shutdown or UVLO, then publishes events.
 * @param[in,out] c Driver context.
 * @return First error encountered, or NULL.
 */
static err_h on_nfault(drv_t* c) {
  const uint8_t n = channel_count(c);
  uint8_t over = 0, driving = 0, faulted = 0;
  err_h err = NULL;
  for (uint8_t ch = 0; ch < n; ch++) {
    int32_t mA = 0;
    ERR_KEEP_FIRST(err, read_current_mA(c, ch, &mA));  // a failed read counts as 0 mA
    over |= over_limit(c, mA) ? (uint8_t)(1u << ch) : 0u;
    driving |= c->ch[ch].drive >= DRIVE_DEADBAND || c->ch[ch].drive <= -DRIVE_DEADBAND ? (uint8_t)(1u << ch) : 0u;
  }
  const bool one_driving = driving != 0 && (driving & (driving - 1)) == 0;
  const uint8_t reason = over || one_driving ? SYS_HBRIDGE_FAULT_OVERCURRENT : SYS_HBRIDGE_FAULT_THERMAL_OR_UVLO;
  faulted = over ? over : one_driving ? driving : (uint8_t)((1u << n) - 1u);
  for (uint8_t ch = 0; ch < n; ch++) {
    if (faulted & (1u << ch)) {
      ERR_KEEP_FIRST(err, mark_fault(c, ch, reason));
    }
  }
  for (uint8_t ch = 0; ch < n; ch++) {  // last: an inline listener may call back into this device
    if (faulted & (1u << ch)) {
      ERR_KEEP_FIRST(err, publish_fault(c, ch));
    }
  }
  return err;
}

/**
 * @brief OWN_DRV8962 OP_PIN (event, LOCAL | ALWAYS | TAIL): handles an IPROPI window rise or nFAULT fall; ignored while
 * suspended (coasted already and fault line may still be low).
 */
OP_DECLARE_EVENT(OWN_DRV8962, OP_PIN) {
  if (sys_device_self_suspended()) {
    return NULL;
  }
  for (uint8_t b = 0; b < HALF_BRIDGES; b++) {
    const sys_io_pin_t p = c->pin[PIN_IPROPI1 + b].pin;
    if (has_pin(c, PIN_IPROPI1 + b) && event->key.source == p.device && event->key.channel == p.pin) {
      const uint8_t ch = c->topology == DRV8962_TOPOLOGY_2_FULL_BRIDGES ? (uint8_t)(b / 2u) : b;
      int32_t mA = 0;
      err_h err = c->ch[ch].fault ? NULL : read_current_mA(c, ch, &mA);
      ERR_KEEP_FIRST(err, latch_overcurrent(c, ch));
      return err;
    }
  }
  return on_nfault(c);
}

/* ---- HBRIDGE contract ---- */

/** @brief CONTRACT_HBRIDGE OP_DRIVE (write): sets signed drive on channel `ch`. */
OP_DECLARE_WRITE(CONTRACT_HBRIDGE, OP_DRIVE) {
  ERR_TRY(check_channel(c, args->channel));
  ERR_CHECK_RANGE(args->drive, c->topology == DRV8962_TOPOLOGY_2_FULL_BRIDGES ? -SYS_HBRIDGE_DRIVE_MAX : 0,
                  SYS_HBRIDGE_DRIVE_MAX);
  return chip_drive(c, args->channel, args->drive);
}

/** @brief CONTRACT_HBRIDGE OP_BRAKE (write): brakes channel `ch` (EN high, IN low). */
OP_DECLARE_WRITE(CONTRACT_HBRIDGE, OP_BRAKE) {
  ERR_TRY(check_channel(c, args->channel));
  return chip_halt(c, args->channel, true);
}

/** @brief CONTRACT_HBRIDGE OP_COAST (write): coasts channel `ch` (EN low, IN low). */
OP_DECLARE_WRITE(CONTRACT_HBRIDGE, OP_COAST) {
  ERR_TRY(check_channel(c, args->channel));
  return chip_halt(c, args->channel, false);
}

/**
 * @brief CONTRACT_HBRIDGE OP_CURRENT (read): samples channel current in mA and latches overcurrent if a read catches
 * an excursion before the edge-triggered pin does.
 */
OP_DECLARE_READ(CONTRACT_HBRIDGE, OP_CURRENT) {
  ERR_TRY(check_channel(c, args->channel));
  int32_t mA = 0;
  ERR_TRY(read_current_mA(c, args->channel, &mA));
  if (!sys_device_self_suspended() && over_limit(c, mA)) {
    ERR_TRY(latch_overcurrent(c, args->channel));
  }
  return CMD_REPLY(CONTRACT_HBRIDGE, OP_CURRENT, mA);
}

/* ---- POWER_MONITOR: a channel with every IPROPI pin of its half bridges ---- */

/** @brief CONTRACT_PMON OP_CURRENT (read): reads channel current when all of its half-bridge IPROPI pins are wired. */
OP_DECLARE_READ(CONTRACT_PMON, OP_CURRENT) {
  bool sensed = args->channel < channel_count(c);
  for (uint8_t b = first_bridge(c, args->channel); sensed && b <= last_bridge(c, args->channel); b++) {
    sensed = has_pin(c, PIN_IPROPI1 + b);
  }
  ERR_CHECK(sensed, ERR_POWER_BAD_CHANNEL, .id = c->id, .channel = args->channel);
  int32_t mA = 0;
  ERR_TRY(read_current_mA(c, args->channel, &mA));
  return CMD_REPLY(CONTRACT_PMON, OP_CURRENT, mA);
}

/**
 * @brief Reports whether DRV8962 supports `op`: PMON requires at least one wired IPROPI pin; all other ops are always
 * present.
 * @param[in] c  Driver context.
 * @param[in] op Packed op code.
 * @return true if supported on this instance.
 */
static bool has_op(const drv_t* c, uint16_t op) {
  if ((op >> 8) != MODULE_ID_PMON) {
    return true;
  }
  for (uint8_t b = 0; b < HALF_BRIDGES; b++) {
    if (has_pin(c, PIN_IPROPI1 + b)) {
      return true;
    }
  }
  return false;
}

/* ---- Own ops ---- */

/** @brief OWN_DRV8962 OP_CURRENT_LIMIT (write): updates the chopping limit (VREF) and IPROPI windows. */
OP_DECLARE_WRITE(OWN_DRV8962, OP_CURRENT_LIMIT) {
  ERR_CHECK_RANGE(args->limit_mA, 0, DRV8962_CURRENT_LIMIT_MAX_MA);
  return set_limit(c, args->limit_mA);
}

/**
 * @brief OWN_DRV8962 OP_CLEAR_FAULT (write): pulses nSLEEP low for 30 us to reset chip latches, clears channel fault
 * and brakes the channel.
 */
OP_DECLARE_WRITE(OWN_DRV8962, OP_CLEAR_FAULT) {
  ERR_TRY(check_channel(c, args->channel));
  if (c->pin[PIN_NSLEEP].locked) {
    ERR_TRY(sys_io_claim_drive(&c->pin[PIN_NSLEEP], false));
    board_time_delay_us(SLEEP_PULSE_US);
    ERR_TRY(sys_io_claim_drive(&c->pin[PIN_NSLEEP], true));
    board_time_delay_us(SLEEP_WAKE_US);
  }
  c->ch[args->channel].fault = false;
  c->ch[args->channel].reason = SYS_HBRIDGE_FAULT_NONE;
  return chip_halt(c, args->channel, true);
}

/** @brief OWN_DRV8962 OP_FAULT (read): returns whether `channel` has a latched fault and its reason. */
OP_DECLARE_READ(OWN_DRV8962, OP_FAULT) {
  ERR_TRY(check_channel(c, args->channel));
  return CMD_REPLY(OWN_DRV8962, OP_FAULT, .fault = c->ch[args->channel].fault, .reason = c->ch[args->channel].reason);
}

/** @brief OWN_DRV8962 OP_SETTINGS (read): returns live topology, current limit and turn_off_at_ocp flags. */
OP_DECLARE_READ(OWN_DRV8962, OP_SETTINGS) {
  return CMD_REPLY(OWN_DRV8962, OP_SETTINGS, .topology = c->topology, .current_limit_mA = c->current_limit_mA,
                   .turn_off_at_ocp = c->turn_off_at_ocp);
}

/**
 * @brief OWN_DRV8962 OP_SETTINGS (write): updates live settings; topology change coasts old channels, clears state and
 * brakes the new channels.
 */
OP_DECLARE_WRITE(OWN_DRV8962, OP_SETTINGS) {
  ERR_CHECK_RANGE(args->topology, DRV8962_TOPOLOGY_2_FULL_BRIDGES, DRV8962_TOPOLOGY_4_HALF_BRIDGES);
  ERR_CHECK_RANGE(args->current_limit_mA, 0, DRV8962_CURRENT_LIMIT_MAX_MA);
  ERR_CHECK(args->turn_off_at_ocp <= 1, ERR_BAD_ARG);
  c->turn_off_at_ocp = args->turn_off_at_ocp != 0;
  err_h err = set_limit(c, args->current_limit_mA);
  if (args->topology != c->topology) {
    ERR_KEEP_FIRST(err, halt_all(c, false));
    c->topology = args->topology;
    memset(c->ch, 0, sizeof(c->ch));
    ERR_KEEP_FIRST(err, halt_all(c, true));
  }
  return err;
}

/* ---- Lifecycle ---- */

/** @brief CONTRACT_SYS_DEVICE OP_RESET (write): brakes every channel. */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  return halt_all(c, true);
}

/**
 * @brief Suspends the DRV8962 by coasting every channel (also the last state before REMOVE).
 * @param[in,out] c Driver context.
 * @return First IO error encountered, or NULL.
 */
static err_h suspend(drv_t* c) {
  return halt_all(c, false);
}

/**
 * @brief Resumes the DRV8962; channels stay coasted until the next OP_DRIVE.
 * @param[in] c Unused.
 * @return NULL.
 */
static err_h resume(drv_t* c CMD_UNUSED) {
  return NULL;
}

/**
 * @brief Creates a DRV8962 driver: claims PWM/EN/IPROPI/nSLEEP/VREF/nFAULT pins, configures limits and brakes all
 * channels.
 * @param[in]  id  Device ID.
 * @param[out] c   Driver context.
 * @param[in]  cfg Configuration struct.
 * @return NULL on success, or init error.
 */
static err_h create(uint8_t id, drv_t* c, const drv8962_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->topology, DRV8962_TOPOLOGY_2_FULL_BRIDGES, DRV8962_TOPOLOGY_4_HALF_BRIDGES);
  ERR_CHECK(cfg->turn_off_at_ocp <= 1, ERR_BAD_ARG);
  ERR_CHECK_RANGE(cfg->current_limit_mA, 0, DRV8962_CURRENT_LIMIT_MAX_MA);
  c->id = id;
  c->topology = cfg->topology;
  c->turn_off_at_ocp = cfg->turn_off_at_ocp != 0;
  c->current_limit_mA = cfg->current_limit_mA;
  for (uint8_t b = 0; b < HALF_BRIDGES; b++) {
    c->ripropi_ohms[b] = cfg->ripropi_ohms[b] ? cfg->ripropi_ohms[b] : RIPROPI_DEFAULT_OHMS;
  }
  const uint32_t freq = cfg->pwm_freq_Hz ? cfg->pwm_freq_Hz : PWM_FREQ_DEFAULT_HZ;
  for (uint8_t b = 0; b < HALF_BRIDGES; b++) {
    // IN: PWM at the chip's frequency, off. EN: locked outputs, low (coasting until the first brake).
    ERR_TRY(sys_io_claim(id, &c->pin[PIN_IN1 + b], cfg->pin[PIN_IN1 + b], SYS_IO_MODE_PWM, 0, 0));
    if (has_pin(c, PIN_IN1 + b)) {
      ERR_TRY(SYS_IO_WRITE(cfg->pin[PIN_IN1 + b], OP_PWM_FREQ, .frequency_Hz = freq));
      ERR_TRY(set_in(c, b, 0));
    }
    ERR_TRY(sys_io_claim_output(id, &c->pin[PIN_EN1 + b], cfg->pin[PIN_EN1 + b], false));
    // IPROPI: ADC, its window's rise to OP_PIN.
    ERR_TRY(sys_io_claim(id, &c->pin[PIN_IPROPI1 + b], cfg->pin[PIN_IPROPI1 + b], SYS_IO_MODE_ADC, IO_EV_RISING,
                         OWN_DRV8962_OP_PIN));
  }
  // nSLEEP high wakes the chip.
  ERR_TRY(sys_io_claim_output(id, &c->pin[PIN_NSLEEP], cfg->pin[PIN_NSLEEP], true));
  if (has_pin(c, PIN_NSLEEP)) {
    board_time_delay_ms(WAKE_DELAY_MS);
  }
  // VREF driven (a floating VREF sets an undefined threshold), the IPROPI windows at the limit.
  ERR_TRY(sys_io_claim(id, &c->pin[PIN_VREF], cfg->pin[PIN_VREF], SYS_IO_MODE_DAC, 0, 0));
  ERR_TRY(set_limit(c, c->current_limit_mA));
  ERR_TRY(halt_all(c, true));
  // nFAULT last: its fall reaches OP_PIN (inline: ADC reads, no delay).
  return sys_io_claim_input(id, &c->pin[PIN_NFAULT], cfg->pin[PIN_NFAULT], IO_EV_FALLING, OWN_DRV8962_OP_PIN,
                            SYS_IO_INTR_MODE_FALLING_EDGE);
}

/** @brief Operations supported by DRV8962: reset, HBRIDGE contract, PMON current and OWN_DRV8962 ops. */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_W(CONTRACT_HBRIDGE, OP_DRIVE),  OP_ENTRY_W(CONTRACT_HBRIDGE, OP_BRAKE),
    OP_ENTRY_W(CONTRACT_HBRIDGE, OP_COAST),  OP_ENTRY_R(CONTRACT_HBRIDGE, OP_CURRENT),
    OP_ENTRY_R(CONTRACT_PMON, OP_CURRENT),
    OP_ENTRY_W(OWN_DRV8962, OP_CURRENT_LIMIT),  OP_ENTRY_W(OWN_DRV8962, OP_CLEAR_FAULT),
    OP_ENTRY_R(OWN_DRV8962, OP_FAULT),          OP_ENTRY(OWN_DRV8962, OP_SETTINGS),
    OP_ENTRY_W(OWN_DRV8962, OP_PIN),
};

SYS_DEVICE_TYPE_DEFINE_HAS_OP(DRV8962, drv8962_cfg_t, create, suspend, resume, k_ops, has_op)
