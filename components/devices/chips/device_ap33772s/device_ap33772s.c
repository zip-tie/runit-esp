/**
 * @file device_ap33772s.c
 * @brief AP33772S: USB-C Power Delivery sink over I2C. The whole device is this file: nothing includes it, the rest
 * of the firmware reaches it by its ID and three contracts: POWER_USB_PD (PD: the charger's offers, the profile asked
 * for), POWER_VREG (VREG: the sink's output switch, a wanted voltage and current) and POWER_MONITOR (PMON: the output,
 * one channel). A request takes the charger's PPS profile when it fits, else the highest fixed profile at or below it.
 *
 * INT is high while an enabled event waits in STATUS (the read clears it): its rising edge runs the INT op, which
 * publishes the protections that tripped (VREG: OVP, UVP, OCP, OTP) and new offers of the charger (PD:
 * OPTIONS_CHANGED). A protection leaves the chip's output switch off until the next request. Without the pin there are
 * no events.
 *
 * The output is the board's own supply, so reset, suspend and resume leave it as it is: switching it off in a fault
 * would cut the power of the ESP.
 */
#include "board_time.h"
#include "sys_device_driver.h"
#include "sys_device_event_contract.h"
#include "sys_i2c_contract.h"
#include "sys_io_driver.h"
#include "sys_power_monitor_contract.h"
#include "sys_power_usb_pd_contract.h"
#include "sys_power_vreg_contract.h"

SYS_DEVICE_TYPE_DECLARE(AP33772S, 0x0045)

#define AP33772S_I2C_ADDR 0x52u  // fixed 7-bit I2C address

/*******************************************************************************
 * OWN_AP33772S : own operations (0xFFxx)
 *   OP_INT - INT rising edge event (LOCAL | ALWAYS | TAIL)
 ******************************************************************************/
#define OWN_AP33772S_OPERATIONS(X, P)     \
  X(P, OP_INT, 0x00, cmd_none_t, sys_event_t, \
    SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)

SYS_DEVICE_OWN_DECLARE(OWN_AP33772S)

/** @brief CREATE's struct (wire format). The interrupt pin not wired is SYS_IO_PIN_NONE. */
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;        /**< The bus's device ID (an I2C contract device) */
  uint8_t i2c_addr;       /**< 7-bit I2C address (0x52) */
  sys_io_pin_t intr_pin;  /**< INT, high while an event waits (optional) */
} ap33772s_cfg_t;

#define I2C_SPEED_HZ       400000u
#define PDO_COUNT          SYS_POWER_USB_PD_OPTIONS_MAX  // slots 1-7 SPR, 8-13 EPR
#define MAX_VOLTAGE_MV     22000u  // software limit, whatever the charger offers
#define MAX_CURRENT_MA     5000u
#define PPS_MIN_MV         3300u
#define PDO_WAIT_MS        100u    // the chip has the source PDOs this long after power-up
#define DEFAULT_VOLTAGE_MV 5000u
#define DEFAULT_CURRENT_MA 500u
#define VSAFE_5V_MV        5000u   // the 5 V every USB-PD source offers

#define CMD_STATUS    0x01u  // read clears it
#define CMD_MASK      0x02u  // which STATUS bits raise INT, the same bit positions
#define CMD_SYSTEM    0x06u
#define CMD_VOLTAGE   0x11u
#define CMD_CURRENT   0x12u
#define CMD_SRCPDO    0x20u
#define CMD_PD_REQMSG 0x31u

#define STATUS_NEWPDO (1u << 2)
#define STATUS_UVP    (1u << 3)
#define STATUS_OVP    (1u << 4)
#define STATUS_OCP    (1u << 5)
#define STATUS_OTP    (1u << 6)
// What raises INT. READY and STARTED (on at power-up) are left out: nothing waits for them.
#define INT_EVENTS    (STATUS_NEWPDO | STATUS_UVP | STATUS_OVP | STATUS_OCP | STATUS_OTP)

#define OUTPUT_ON  0x12u
#define OUTPUT_OFF 0x11u

#define VOLTAGE_MV_PER_LSB 80
#define CURRENT_MA_PER_LSB 24

/* A source PDO as the chip reports it (2 bytes per slot, little endian): bits 0-7 voltage max (100 mV SPR, 200 mV
 * EPR), 8-9 peak current (fixed) / voltage-min flag (PPS, AVS), 10-13 current max, 14 type (0 fixed, 1 PPS in slots
 * 1-7 / AVS in slots 8-13). */
/**
 * @brief Voltage max field of a PDO (bits 0-7): in 100 mV steps for slots 1-7, 200 mV for slots 8-13.
 * @param p Raw 16-bit PDO
 * @return The field, not yet scaled to mV
 */
static inline uint8_t pdo_vmax(uint16_t p) { return (uint8_t)(p & 0xFFu); }

/**
 * @brief Whether the voltage-min flag is set (either of bits 8-9; PPS and AVS PDOs).
 * @param p Raw 16-bit PDO
 * @return true when the flag is set
 */
static inline bool pdo_has_vmin(uint16_t p) { return ((p >> 8) & 0x3u) > 0; }

/**
 * @brief Current max code of a PDO (bits 10-13), see current_code.
 * @param p Raw 16-bit PDO
 * @return The code, 0 .. 15
 */
static inline uint8_t pdo_imax_code(uint16_t p) { return (uint8_t)((p >> 10) & 0xFu); }

/**
 * @brief Whether the PDO is augmented (bit 14): PPS in slots 1-7, AVS in slots 8-13.
 * @param p Raw 16-bit PDO
 * @return true for a PPS or AVS PDO
 */
static inline bool pdo_augmented(uint16_t p) { return ((p >> 14) & 1u) != 0; }

/** @brief Driver context of the sink: the I2C device, the INT claim, the source PDOs as read, and the last request. */
typedef struct {
  uint8_t id;
  sys_i2c_dev_t i2c;
  sys_io_claim_t intr;
  uint16_t pdo[PDO_COUNT];   // slot - 1
  uint32_t last_voltage_mV;  // the last request the charger took
  uint32_t last_current_mA;
} ap_t;

#define SYS_DEVICE_CTX ap_t

/* ---- PDOs ---- */

/**
 * @brief Code of a PDO current range: 0 = below 1.25 A, n = 1.00 + 0.25n A up to the next code, 15 = the top range.
 * @param mA Current in mA
 * @return The code, 0 .. 15
 */
static unsigned current_code(uint32_t mA) {
  const unsigned code = mA < 1250 ? 0u : ((mA - 1250) / 250) + 1;
  return code > 15u ? 15u : code;
}

/**
 * @brief The most a request may ask of a PDO with current code `code`: the top of its range
 * (15: up to MAX_CURRENT_MA).
 * @param code Current code, see current_code
 * @return Maximum current in mA
 */
static uint16_t pdo_max_mA(unsigned code) {
  return code >= 15 ? (uint16_t)MAX_CURRENT_MA : (uint16_t)(code * 250 + 1249);
}

/**
 * @brief Voltage max of a PDO in mV: the voltage field times 100 mV (slots 1-7) or 200 mV (slots 8-13).
 * @param pdo  Raw 16-bit PDO
 * @param slot Slot number, 1-based
 * @return Voltage max in mV
 */
static uint32_t pdo_mV(uint16_t pdo, uint8_t slot) {
  return pdo_vmax(pdo) * (slot >= 8 ? 200u : 100u);
}

/**
 * @brief Reads all source PDOs into c->pdo. Called before each request and each read of the offers, so a charger
 * attached after power-up is seen.
 * @param c Driver context
 * @return NULL on success, else the I2C error
 */
static err_h read_pdos(ap_t* c) {
  uint8_t raw[2 * PDO_COUNT];
  ERR_TRY(sys_i2c_reg_read(&c->i2c, CMD_SRCPDO, raw, sizeof(raw)));
  for (int i = 0; i < PDO_COUNT; i++) {
    c->pdo[i] = (uint16_t)(raw[2 * i] | (raw[2 * i + 1] << 8));
  }
  return NULL;
}

/**
 * @brief Source PDO `slot` as an option (type, voltage and current limits).
 * @param c        Driver context, with the PDOs read
 * @param slot     Slot number, 1-based
 * @param[out] out Option built from the PDO
 * @return true when the slot holds a PDO, false for an empty slot
 */
static bool pdo_option(const ap_t* c, uint8_t slot, sys_power_usb_pd_option_t* out) {
  const uint16_t pdo = c->pdo[slot - 1];
  if (pdo == 0) {
    return false;
  }
  out->slot = slot;
  out->max_mA = pdo_max_mA(pdo_imax_code(pdo));
  out->max_mV = (uint16_t)pdo_mV(pdo, slot);
  if (!pdo_augmented(pdo)) {
    out->type = SYS_POWER_USB_PD_OPTION_FIXED;
    out->min_mV = out->max_mV;
  } else if (slot < 8) {
    out->type = SYS_POWER_USB_PD_OPTION_PPS;
    out->min_mV = pdo_has_vmin(pdo) ? PPS_MIN_MV : 0;
  } else {
    out->type = SYS_POWER_USB_PD_OPTION_AVS;
    out->min_mV = pdo_has_vmin(pdo) ? 15000 : 0;
  }
  return true;
}

/**
 * @brief Writes the request message (one 2-byte RDO): voltage field, current code and PDO slot.
 * @param c           Driver context
 * @param voltage_sel Voltage field (PPS only, 0 for a fixed profile)
 * @param current_sel Current code, see current_code
 * @param slot        PDO slot the request is for, 1-based
 * @return NULL on success, else the I2C error
 */
static err_h send_request(ap_t* c, unsigned voltage_sel, unsigned current_sel, unsigned slot) {
  const uint16_t rdo = (uint16_t)((voltage_sel & 0xFFu) | ((current_sel & 0xFu) << 8) | ((slot & 0xFu) << 12));
  const uint8_t payload[2] = {(uint8_t)rdo, (uint8_t)(rdo >> 8)};
  return sys_i2c_reg_write(&c->i2c, CMD_PD_REQMSG, payload, sizeof(payload));
}

/**
 * @brief Asks the charger for a voltage and current: its PPS profile when the voltage is in its range, else the
 * highest fixed profile at or below the voltage. A current above what the chosen profile offers is refused.
 * @param c          Driver context
 * @param voltage_mV Wanted voltage, 0 .. MAX_VOLTAGE_MV
 * @param current_mA Wanted current, 1 .. MAX_CURRENT_MA
 * @return NULL when the request is sent, ERR_POWER_NO_PROFILE when no profile fits, ERR_RANGE for a bad value,
 * else the I2C error
 */
static err_h negotiate(ap_t* c, uint32_t voltage_mV, uint32_t current_mA) {
  ERR_CHECK_RANGE(voltage_mV, 0, MAX_VOLTAGE_MV);
  ERR_CHECK_RANGE(current_mA, 1, MAX_CURRENT_MA);
  ERR_TRY(read_pdos(c));
  int pps = -1, fixed = -1;
  uint32_t fixed_mV = 0, lowest_mV = 0;
  for (uint8_t slot = 1; slot <= PDO_COUNT; slot++) {
    const uint16_t pdo = c->pdo[slot - 1];
    const uint32_t mV = pdo_mV(pdo, slot);
    if (pdo == 0) {
      continue;
    }
    if (pdo_augmented(pdo)) {
      if (slot < 8 && voltage_mV >= (pdo_has_vmin(pdo) ? PPS_MIN_MV : 0u) && voltage_mV <= mV) {
        pps = slot;
      }
      continue;
    }
    lowest_mV = lowest_mV == 0 || mV < lowest_mV ? mV : lowest_mV;
    if (mV <= voltage_mV && mV >= fixed_mV) {
      fixed = slot;
      fixed_mV = mV;
    }
  }
  const int slot = pps > 0 ? pps : fixed;
  ERR_CHECK(slot > 0, ERR_POWER_NO_PROFILE, .id = c->id, .voltage_mV = voltage_mV,
            .lowest_mV = lowest_mV != 0 ? lowest_mV : VSAFE_5V_MV);
  const unsigned imax = pdo_imax_code(c->pdo[slot - 1]);
  ERR_CHECK_RANGE(current_mA, 1, pdo_max_mA(imax));
  return send_request(c, pps > 0 ? voltage_mV / 100u : 0u, current_code(current_mA), (unsigned)slot);
}

/**
 * @brief Negotiates a request and, when the charger takes it, remembers it as the last request.
 * @param c          Driver context
 * @param voltage_mV Wanted voltage in mV
 * @param current_mA Wanted current in mA
 * @return NULL on success, else the error of negotiate
 */
static err_h request(ap_t* c, uint32_t voltage_mV, uint32_t current_mA) {
  ERR_TRY(negotiate(c, voltage_mV, current_mA));
  c->last_voltage_mV = voltage_mV;
  c->last_current_mA = current_mA;
  return NULL;
}

/* ---- POWER_VREG ---- */

/**
 * @brief CONTRACT_VREG OP_ENABLE write: the output switch on (1) or off (0).
 * @param c    Driver context
 * @param args Enable flag
 * @param[out] out Unused
 * @return NULL on success, ERR_BAD_ARG for a flag above 1, else the I2C error
 */
OP_DECLARE_WRITE(CONTRACT_VREG, OP_ENABLE) {
  ERR_CHECK(args->enable <= 1, ERR_BAD_ARG);
  const uint8_t flag = args->enable ? OUTPUT_ON : OUTPUT_OFF;
  return sys_i2c_reg_write(&c->i2c, CMD_SYSTEM, &flag, 1);
}

/**
 * @brief CONTRACT_VREG OP_VOLTAGE write: requests the voltage, keeping the last current.
 * @param c    Driver context
 * @param args New voltage_mV
 * @param[out] out Unused
 * @return NULL on success, else the error of request
 */
OP_DECLARE_WRITE(CONTRACT_VREG, OP_VOLTAGE) {
  return request(c, args->voltage_mV, c->last_current_mA);
}

/**
 * @brief CONTRACT_VREG OP_CURRENT write: requests the current, keeping the last voltage.
 * @param c    Driver context
 * @param args New current_mA
 * @param[out] out Unused
 * @return NULL on success, else the error of request
 */
OP_DECLARE_WRITE(CONTRACT_VREG, OP_CURRENT) {
  return request(c, c->last_voltage_mV, args->current_mA);
}

/* ---- POWER_USB_PD ---- */

/**
 * @brief CONTRACT_PD OP_SETTINGS write: requests a voltage and a current.
 * @param c    Driver context
 * @param args Voltage and current wanted
 * @param[out] out Unused
 * @return NULL on success, else the error of request
 */
OP_DECLARE_WRITE(CONTRACT_PD, OP_SETTINGS) {
  return request(c, args->voltage_mV, args->current_mA);
}

/**
 * @brief CONTRACT_PD OP_SETTINGS read: the last request the charger took (a refused one is not kept).
 * @param c    Driver context
 * @param args Unused
 * @param[out] out Reply: voltage_mV and current_mA
 * @return The reply from CMD_REPLY
 */
OP_DECLARE_READ(CONTRACT_PD, OP_SETTINGS) {
  return CMD_REPLY(CONTRACT_PD, OP_SETTINGS, .voltage_mV = c->last_voltage_mV, .current_mA = c->last_current_mA);
}

/**
 * @brief CONTRACT_PD OP_OPTIONS read: the offers of the charger, the filled slots in slot order.
 * @param c    Driver context
 * @param args Unused
 * @param[out] out Reply: the array of options
 * @return NULL on success, else the I2C error
 */
OP_DECLARE_READ(CONTRACT_PD, OP_OPTIONS) {
  ERR_TRY(read_pdos(c));
  sys_power_usb_pd_option_t options[PDO_COUNT];
  uint32_t count = 0;
  for (uint8_t slot = 1; slot <= PDO_COUNT; slot++) {
    count += pdo_option(c, slot, &options[count]) ? 1u : 0u;
  }
  return cmd_reply(out, options, count * (uint32_t)sizeof(options[0]));
}

/**
 * @brief CONTRACT_PD OP_LIMITS read: the highest-voltage offer and its maximum current.
 * @param c    Driver context
 * @param args Unused
 * @param[out] out Reply: voltage_mV and current_mA
 * @return NULL on success, else the I2C error
 */
OP_DECLARE_READ(CONTRACT_PD, OP_LIMITS) {
  ERR_TRY(read_pdos(c));
  sys_power_usb_pd_limits_t limits = {0};
  for (uint8_t slot = 1; slot <= PDO_COUNT; slot++) {
    sys_power_usb_pd_option_t o;
    if (pdo_option(c, slot, &o) && o.max_mV > limits.voltage_mV) {
      limits = (sys_power_usb_pd_limits_t){.voltage_mV = o.max_mV, .current_mA = o.max_mA};
    }
  }
  return CMD_REPLY(CONTRACT_PD, OP_LIMITS, .voltage_mV = limits.voltage_mV, .current_mA = limits.current_mA);
}

/* ---- POWER_MONITOR: the output, channel 0 ---- */

/**
 * @brief Reads the output voltage and current; only channel 0 exists.
 * @param c            Driver context
 * @param channel      Channel number, must be 0
 * @param[out] mV      Output voltage in mV
 * @param[out] mA      Output current in mA
 * @return NULL on success, ERR_POWER_BAD_CHANNEL for another channel, else the I2C error
 */
static err_h read_output(ap_t* c, uint8_t channel, int32_t* mV, int32_t* mA) {
  ERR_CHECK(channel == 0, ERR_POWER_BAD_CHANNEL, .id = c->id, .channel = channel);
  uint8_t v[2], i;
  ERR_TRY(sys_i2c_reg_read(&c->i2c, CMD_VOLTAGE, v, sizeof(v)));
  ERR_TRY(sys_i2c_reg_read(&c->i2c, CMD_CURRENT, &i, 1));
  *mV = ((v[1] << 8) | v[0]) * VOLTAGE_MV_PER_LSB;
  *mA = i * CURRENT_MA_PER_LSB;
  return NULL;
}

/**
 * @brief CONTRACT_PMON OP_VOLTAGE read: the output voltage.
 * @param c    Driver context
 * @param args Channel
 * @param[out] out Reply: voltage in mV
 * @return The reply from CMD_REPLY, or the error of read_output
 */
OP_DECLARE_READ(CONTRACT_PMON, OP_VOLTAGE) {
  int32_t mV, mA;
  ERR_TRY(read_output(c, args->channel, &mV, &mA));
  return CMD_REPLY(CONTRACT_PMON, OP_VOLTAGE, mV);
}

/**
 * @brief CONTRACT_PMON OP_CURRENT read: the output current.
 * @param c    Driver context
 * @param args Channel
 * @param[out] out Reply: current in mA
 * @return The reply from CMD_REPLY, or the error of read_output
 */
OP_DECLARE_READ(CONTRACT_PMON, OP_CURRENT) {
  int32_t mV, mA;
  ERR_TRY(read_output(c, args->channel, &mV, &mA));
  return CMD_REPLY(CONTRACT_PMON, OP_CURRENT, mA);
}

/**
 * @brief CONTRACT_PMON OP_POWER read: the output power, from voltage and current.
 * @param c    Driver context
 * @param args Channel
 * @param[out] out Reply: power in mW
 * @return The reply from CMD_REPLY, or the error of read_output
 */
OP_DECLARE_READ(CONTRACT_PMON, OP_POWER) {
  int32_t mV, mA;
  ERR_TRY(read_output(c, args->channel, &mV, &mA));
  return CMD_REPLY(CONTRACT_PMON, OP_POWER, sys_power_mW(mV, mA));
}

/* ---- INT ---- */

/**
 * @brief Own OP_INT, on the INT rising edge: reads STATUS (which clears it) and publishes one event per flag set:
 * NEWPDO as PD options changed, OVP and UVP with the last voltage, OCP with the last current, OTP without a value.
 * @param c    Driver context
 * @param args Unused
 * @param[out] out Unused
 * @return NULL on success, else the first error
 */
OP_DECLARE_EVENT(OWN_AP33772S, OP_INT) {
  uint8_t status;
  ERR_TRY(sys_i2c_reg_read(&c->i2c, CMD_STATUS, &status, 1));  // clears it, INT falls
  err_h err = NULL;
  if (status & STATUS_NEWPDO) {
    ERR_KEEP_FIRST(err, SYS_EVENT_PUBLISH(PD_EV_OPTIONS_CHANGED, c->id, 0));
  }
  if (status & STATUS_OVP) {
    ERR_KEEP_FIRST(err, SYS_EVENT_PUBLISH(VREG_EV_OVP, c->id, 0, .mV = (int32_t)c->last_voltage_mV));
  }
  if (status & STATUS_UVP) {
    ERR_KEEP_FIRST(err, SYS_EVENT_PUBLISH(VREG_EV_UVP, c->id, 0, .mV = (int32_t)c->last_voltage_mV));
  }
  if (status & STATUS_OCP) {
    ERR_KEEP_FIRST(err, SYS_EVENT_PUBLISH(VREG_EV_OCP, c->id, 0, .mA = (int32_t)c->last_current_mA));
  }
  if (status & STATUS_OTP) {
    ERR_KEEP_FIRST(err, SYS_EVENT_PUBLISH(VREG_EV_OTP, c->id, 0));
  }
  return err;
}

/* ---- Lifecycle: the board's own supply is left alone ---- */

/**
 * @brief Suspends: nothing to do, the output is the board's own supply and stays as it is.
 * @param c Driver context (unused)
 * @return NULL
 */
static err_h suspend(ap_t* c CMD_UNUSED) {
  return NULL;
}

/**
 * @brief Resumes: nothing to do, the output stays as it is.
 * @param c Driver context (unused)
 * @return NULL
 */
static err_h resume(ap_t* c CMD_UNUSED) {
  return NULL;
}

/**
 * @brief Creates the sink: checks the fixed I2C address, sets the default request, attaches to the bus, claims the INT
 * pin as a rising-edge event, waits for the source PDOs, then unmasks the INT events and clears STATUS.
 * @param id  Device ID
 * @param c   Driver context to fill
 * @param cfg Config: I2C bus device, address and INT pin
 * @return NULL on success, else ERR_RANGE for a wrong address, or the first I2C or IO error
 */
static err_h create(uint8_t id, ap_t* c, const ap33772s_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->i2c_addr, AP33772S_I2C_ADDR, AP33772S_I2C_ADDR);
  c->id = id;
  c->last_voltage_mV = DEFAULT_VOLTAGE_MV;
  c->last_current_mA = DEFAULT_CURRENT_MA;
  ERR_TRY(sys_i2c_dev_attach(id, &c->i2c, cfg->i2c_bus, cfg->i2c_addr, I2C_SPEED_HZ));
  ERR_TRY(sys_io_claim_input(id, &c->intr, cfg->intr_pin, IO_EV_RISING, OWN_AP33772S_OP_INT,
                             SYS_IO_INTR_MODE_RISING_EDGE));
  board_time_delay_ms(PDO_WAIT_MS);
  ERR_TRY(read_pdos(c));
  const uint8_t mask = INT_EVENTS;
  ERR_TRY(sys_i2c_reg_write(&c->i2c, CMD_MASK, &mask, 1));
  /* What waits already (the power-up's own flags) is dropped: INT may be high now, and only a new rise is seen. */
  uint8_t status;
  return sys_i2c_reg_read(&c->i2c, CMD_STATUS, &status, 1);
}

/** @brief Op table: the VREG, PD and PMON contract rows, and the own INT event. */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_VREG, OP_ENABLE),   OP_ENTRY_W(CONTRACT_VREG, OP_VOLTAGE),  OP_ENTRY_W(CONTRACT_VREG, OP_CURRENT),
    OP_ENTRY(CONTRACT_PD, OP_SETTINGS),     OP_ENTRY_R(CONTRACT_PD, OP_OPTIONS),    OP_ENTRY_R(CONTRACT_PD, OP_LIMITS),
    OP_ENTRY_R(CONTRACT_PMON, OP_VOLTAGE),  OP_ENTRY_R(CONTRACT_PMON, OP_CURRENT),  OP_ENTRY_R(CONTRACT_PMON, OP_POWER),
    OP_ENTRY_W(OWN_AP33772S, OP_INT),
};

SYS_DEVICE_TYPE_DEFINE(AP33772S, ap33772s_cfg_t, create, suspend, resume, k_ops)
