/**
 * @file sys_io_driver.h
 * @brief The driver side of IO (analogous to sys_device_driver.h): both for a device with pins (its sys_io_pins_t
 * state, checks, and lock ops) and for a device that claims another device's pin (sys_io_claim_t, take/drive, and
 * automatic release as a resource of its owner).
 *
 * A device with pins keeps one sys_io_pins_t and calls sys_io_pins_check_free() before every write of the contract
 * (the registry has refused it already while the device is suspended): it lets the write through on a pin that is not
 * locked and on one the caller of the op locked, so the owner of a pin uses it with the contract's ordinary ops. A
 * read handler calls sys_io_pins_check() and fills `value` (OP_DECLARE_READ, sys_device_driver.h).
 *
 * A device that uses another device's pin (a chip's RST or OE, an alert line) calls sys_io_claim*() from its create()
 * (its slot locked). A zeroed sys_io_claim_t is an unused pin (the registry allocates the device zeroed). The take
 * functions do nothing for SYS_IO_PIN_NONE, so an optional pin needs no check at the call site. Take: declare the use,
 * mode, lock, then the level or the interrupt. Every taken pin is locked, so no one else writes it and a RESET of its
 * device leaves it. The taken pin is a resource of its owner (sys_device_res_add): the registry releases
 * it when the owner is removed or its create() fails (unsubscribe, unlock, reset; not the reset with `keep`), so a
 * driver never releases a pin itself.
 *
 * The caller's side (contract ops, wrappers, events) is sys_io_contract.h.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "sys_device_driver.h"
#include "sys_io_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Pin state of a device with pins ---- */

/** @brief Most pins a device has: one bit per pin in the u64 masks. */
#define SYS_IO_PINS_MAX 64u  // a mask has one bit per pin

/** @brief The pin state a device keeps: which pins exist, which are locked and by whom */
typedef struct {
  uint64_t available;              /**< Bit n: pin n exists */
  uint64_t locked;                 /**< Bit n: pin n is locked */
  uint8_t owner[SYS_IO_PINS_MAX];  /**< Of a locked pin: the device that locked it (sys_device_caller() of its LOCK),
                                        SYS_DEVICE_ID_NONE for no device (the chip's own peripheral, a module) */
} sys_io_pins_t;

/**
 * @brief Pins 0 .. count-1 exist, none is locked.
 * @param[out] s     The state to fill
 * @param[in]  count Number of pins, at most 64
 */
void sys_io_pins_init(sys_io_pins_t* s, uint8_t count);

/**
 * @brief Checks that a pin exists; a read of a locked pin is fine.
 * @param[in] s   The device's state
 * @param[in] dev Device ID, for the error
 * @param[in] pin Pin index
 * @return ERR_DEV_BAD_PIN unless the pin exists
 */
MUST_USE err_h sys_io_pins_check(const sys_io_pins_t* s, uint8_t dev, uint8_t pin);

/**
 * @brief Before a write: checks that a pin exists and that the caller of this op (sys_device_caller()) may write it:
 * the pin is not locked, or the caller is the device that locked it. A pin locked for no device
 * (SYS_DEVICE_ID_NONE) is nobody's to write.
 * @param[in] s   The device's state
 * @param[in] dev Device ID, for the error
 * @param[in] pin Pin index
 * @return ERR_DEV_BAD_PIN unless the pin exists, ERR_DEV_PIN_LOCKED{owner} if another owner has it
 */
MUST_USE err_h sys_io_pins_check_free(const sys_io_pins_t* s, uint8_t dev, uint8_t pin);

/**
 * @brief Locks a pin in the state for the caller of this op, sys_device_caller() (the LOCK op's body)
 * @param[in,out] s   The device's state
 * @param[in]     dev Device ID, for the error
 * @param[in]     pin Pin index
 * @return ERR_DEV_BAD_PIN unless the pin exists, ERR_DEV_PIN_LOCKED{owner} if it is locked already (by the caller
 *         too: a lock is taken once)
 */
MUST_USE err_h sys_io_pins_lock(sys_io_pins_t* s, uint8_t dev, uint8_t pin);

/**
 * @brief Unlocks a pin the caller of this op locked (the UNLOCK op's body); a pin that is not locked stays so.
 * @param[in,out] s   The device's state
 * @param[in]     dev Device ID, for the error
 * @param[in]     pin Pin index
 * @return ERR_DEV_BAD_PIN unless the pin exists, ERR_DEV_PIN_NOT_OWNED{owner} when another caller locked it
 */
MUST_USE err_h sys_io_pins_unlock(sys_io_pins_t* s, uint8_t dev, uint8_t pin);

/**
 * @brief AVAILABLE, LOCKED, LOCK and UNLOCK of a device whose struct (SYS_DEVICE_CTX) has the member `pins`
 * (sys_io_pins_t): they only read or change that state, so they are the same on every such device. SYS_IO_PINS_ENTRIES
 * are their op table rows.
 * @usage SYS_IO_PINS_HANDLERS
 *        static const sys_device_op_t k_ops[] = {..., SYS_IO_PINS_ENTRIES};
 */
#define SYS_IO_PINS_HANDLERS                                             \
  OP_DECLARE_READ(CONTRACT_IO, OP_AVAILABLE) {                           \
    *value = c->pins.available;                                          \
    return NULL;                                                         \
  }                                                                      \
  OP_DECLARE_READ(CONTRACT_IO, OP_LOCKED) {                              \
    *value = c->pins.locked;                                             \
    return NULL;                                                         \
  }                                                                      \
  OP_DECLARE_WRITE(CONTRACT_IO, OP_LOCK) {                               \
    return sys_io_pins_lock(&c->pins, c->id, args->pin);                 \
  }                                                                      \
  OP_DECLARE_WRITE(CONTRACT_IO, OP_UNLOCK) {                             \
    return sys_io_pins_unlock(&c->pins, c->id, args->pin);               \
  }

/** @brief The op table rows of SYS_IO_PINS_HANDLERS (for the device's op table). */
#define SYS_IO_PINS_ENTRIES                                                    \
  OP_ENTRY_R(CONTRACT_IO, OP_AVAILABLE), OP_ENTRY_R(CONTRACT_IO, OP_LOCKED),   \
  OP_ENTRY_W(CONTRACT_IO, OP_LOCK),      OP_ENTRY_W(CONTRACT_IO, OP_UNLOCK)

/* ---- Many pins in one read: LEVELS and VOLTAGES ---- */

/**
 * @brief Checks that every pin of a mask exists (the key of LEVELS and VOLTAGES).
 * @param[in] s    The device's state
 * @param[in] dev  Device ID, for the error
 * @param[in] pins Bit n: pin n
 * @return ERR_DEV_BAD_PIN{lowest pin of `pins` that does not exist}
 */
MUST_USE err_h sys_io_pins_check_mask(const sys_io_pins_t* s, uint8_t dev, uint64_t pins);

/**
 * @brief LEVELS' answer from the device's own LEVEL read, run for every pin of `pins` (the body of
 * SYS_IO_LEVELS_HANDLER). A pin not set up for a level (ERR_IO_PIN_UNCONFIGURED, ERR_IO_WRONG_MODE) is left out of
 * `read`; any other error ends the read.
 * @param[in]  ctx   The driver's struct, given to `level`
 * @param[in]  s     The device's state
 * @param[in]  dev   Device ID, for the error
 * @param[in]  level The device's LEVEL read (CONTRACT_IO_r_OP_LEVEL)
 * @param[in]  pins  The pins to read
 * @param[out] out   The answer, io_levels_t
 * @return ERR_DEV_BAD_PIN for a pin that does not exist, or the error of a pin's read
 */
MUST_USE err_h sys_io_read_levels(void* ctx, const sys_io_pins_t* s, uint8_t dev, cmd_f level, uint64_t pins,
                                  cmd_out_t* out);

/**
 * @brief VOLTAGES' answer from the device's own VOLTAGE read, run for every pin of `pins` (the body of
 * SYS_IO_VOLTAGES_HANDLER): an io_voltage_args_t row per pin read, lowest pin first. A pin not set up for a voltage
 * (ERR_IO_PIN_UNCONFIGURED, ERR_IO_WRONG_MODE) has no row; any other error ends the read.
 * @param[in]  ctx     The driver's struct, given to `voltage`
 * @param[in]  s       The device's state
 * @param[in]  dev     Device ID, for the error
 * @param[in]  voltage The device's VOLTAGE read (CONTRACT_IO_r_OP_VOLTAGE)
 * @param[in]  pins    The pins to read
 * @param[out] out     The answer, the rows
 * @return ERR_DEV_BAD_PIN for a pin that does not exist, ERR_CMD_OUT_FULL, or the error of a pin's read
 */
MUST_USE err_h sys_io_read_voltages(void* ctx, const sys_io_pins_t* s, uint8_t dev, cmd_f voltage, uint64_t pins,
                                    cmd_out_t* out);

/**
 * @brief LEVELS / VOLTAGES of a device with the member `pins` (sys_io_pins_t) and its own LEVEL / VOLTAGE read,
 * written after that read: each runs the one-pin read for every pin asked. A device that reads all its pins at once
 * (an expander's input register) writes its own LEVELS instead.
 * @usage OP_DECLARE_READ(CONTRACT_IO, OP_LEVEL) { ... }
 *        SYS_IO_LEVELS_HANDLER
 *        static const sys_device_op_t k_ops[] = {..., OP_ENTRY_R(CONTRACT_IO, OP_LEVELS)};
 */
#define SYS_IO_LEVELS_HANDLER                                                                   \
  OP_DECLARE_READ_OUT(CONTRACT_IO, OP_LEVELS) {                                                 \
    return sys_io_read_levels(c, &c->pins, c->id, CONTRACT_IO_r_OP_LEVEL, args->pins, out);     \
  }

/** @brief The VOLTAGES read handler, built on the device's own VOLTAGE read (see SYS_IO_LEVELS_HANDLER). */
#define SYS_IO_VOLTAGES_HANDLER                                                                \
  OP_DECLARE_READ_OUT(CONTRACT_IO, OP_VOLTAGES) {                                               \
    return sys_io_read_voltages(c, &c->pins, c->id, CONTRACT_IO_r_OP_VOLTAGE, args->pins, out); \
  }

/* ---- Claiming another device's pin ---- */

/** @brief A pin a device took: what it did to it, so the release undoes exactly that */
typedef struct {
  sys_device_res_t res;    /**< The pin as a resource of its owner: the registry's */
  uint16_t sub;            /**< sys_event handle, while subscribed */
  sys_io_pin_t pin;        /**< The pin */
  uint8_t used : 1;        /**< Its mode is ours: release resets it */
  uint8_t locked : 1;      /**< Locked on its device: only its owner writes it (the IO ops, sys_io_claim_drive) */
  uint8_t subscribed : 1;  /**< Its events reach the owner's subscribed op */
  uint8_t edges : 1;       /**< Its edges are noted in the owner's memory */
  uint8_t keep : 1;        /**< Release leaves it as it is (an output the chip needs at a level): set after the take */
} sys_io_claim_t;

/**
 * @brief A pin in `mode`, locked: its owner writes it with the IO ops (a PWM duty, a DAC voltage, an ADC pin's
 * thresholds). Its event `event` (0 = no subscription) reaches the owner's own op `op` (an op of its SYS_DEVICE_OWN
 * table). A device without MODE (fixed-function pins: PCA9685 channels, DAC outputs) is fine.
 * @param[in]  owner The owner's device ID
 * @param[out] p     What was done to the pin
 * @param[in]  pin   The pin; SYS_IO_PIN_NONE: nothing is done
 * @param[in]  mode  sys_io_mode_e
 * @param[in]  event Event tag (IO_EV_*) to subscribe the owner to, 0: none
 * @param[in]  op    Owner's own op receiving the event (ignored when `event` is 0)
 * @return ERR_DEV_NOT_FOUND{pin's device}, the error of the pin's device, or of the subscription
 */
MUST_USE err_h sys_io_claim(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin, sys_io_mode_e mode, uint32_t event,
                            uint16_t op);

/**
 * @brief sys_io_claim of a push-pull output, driven to `level`.
 * @param[in]  owner The owner's device ID
 * @param[out] p     What was done to the pin
 * @param[in]  pin   The pin; SYS_IO_PIN_NONE: nothing is done
 * @param[in]  level Initial level, true: high
 * @return The error of the pin's device
 */
MUST_USE err_h sys_io_claim_output(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin, bool level);

/**
 * @brief An input watched in `mode` (sys_io_intr_mode_e); its edges raise `event` (0 = no subscription) to the owner's
 * own op `op`. Locked.
 * @param[in]  owner The owner's device ID
 * @param[out] p     What was done to the pin
 * @param[in]  pin   The pin; SYS_IO_PIN_NONE: nothing is done
 * @param[in]  event Event tag (IO_EV_*) to subscribe the owner to, 0: none
 * @param[in]  op    Owner's own op receiving the event (ignored when `event` is 0)
 * @param[in]  mode  sys_io_intr_mode_e
 * @return The error of the pin's device, or of the subscription
 */
MUST_USE err_h sys_io_claim_input(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin, uint32_t event, uint16_t op,
                                  sys_io_intr_mode_e mode);

/**
 * @brief A pin a peripheral of the pin's own chip drives (the ESP32-S3's I2C or SPI controller through its GPIO
 * matrix): declared and locked, its mode left to the peripheral. The IO writes of anyone else are refused.
 * @param[in]  owner The owner's device ID
 * @param[out] p     What was done to the pin
 * @param[in]  pin   The pin; SYS_IO_PIN_NONE: nothing is done
 * @return ERR_DEV_NOT_FOUND{pin's device}, ERR_DEV_PIN_LOCKED when another owner has it, the error of the pin's device
 */
MUST_USE err_h sys_io_claim_peripheral(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin);

/**
 * @brief Drives a pin its owner locked to `level` (the IO contract's LEVEL, which the pin's device lets its owner
 * write); a pin that is not locked is left alone, so an optional pin (SYS_IO_PIN_NONE) needs no check at the call
 * site. Called from an op of the owner (its create(), suspend() and resume() too). Any other write of a taken pin (an
 * interrupt mode, a PWM duty) is the IO op itself: SYS_IO_WRITE(p->pin, OP_INTR, ...).
 * @param[in] p     The taken pin
 * @param[in] level true: high
 * @return The error of the pin's device
 */
MUST_USE err_h sys_io_claim_drive(const sys_io_claim_t* p, bool level);

/**
 * @brief Queries optional ISR-safe fast drive callbacks (OP_FAST_DRIVE) for a locked output pin.
 *        Returns false (with `*out` zeroed) if the pin is not locked or its IO device does not implement OP_FAST_DRIVE
 *        (e.g. an I2C GPIO expander or a remote device).
 * @param[in]  p   The taken pin
 * @param[out] out Fast low/high callbacks and their context
 * @return true when both callbacks are available
 */
bool sys_io_claim_fast_drive(const sys_io_claim_t* p, io_fast_drive_t* out);

/* ---- A pin on time ---- */

/**
 * @brief sys_io_claim of an output for exact pulses (sys_io_claim_pulse), at rest at `level`. Only the ESP's own pins have them.
 * @param[in]  owner The owner's device ID
 * @param[out] p     What was done to the pin
 * @param[in]  pin   The pin; SYS_IO_PIN_NONE: nothing is done
 * @param[in]  mode  SYS_IO_MODE_OUTPUT_PUSH_PULL, or an open drain for a wire both sides pull low
 * @param[in]  level Its level between the pulses, true: high
 * @return ERR_DEV_UNKNOWN_OP for a pin of an expander, or the error of the pin's device
 */
MUST_USE err_h sys_io_claim_timed(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin, sys_io_mode_e mode, bool level);

/**
 * @brief One pulse on a pin taken with sys_io_claim_timed, right to about a microsecond: `level` for `drive_us`, then the other one.
 * Of a pulse over 100 us only the end is as exact: another task may start it late, never cut it short. Returns when it is over.
 * @param[in]  p         The taken pin; one that is not taken is left alone, and `high` false
 * @param[in]  level     What the pulse drives, true: high
 * @param[in]  drive_us  How long, 1 to IO_PULSE_MAX_US
 * @param[in]  sample_us When to look at the pin, from the pulse's start: 0 at its end, else at most IO_SAMPLE_MAX_US after it
 * @param[out] high      The pin's level then; NULL: not wanted
 * @return ERR_RANGE, or the error of the pin's device
 * @usage ERR_TRY(sys_io_claim_pulse(&c->trig, true, 10, 0, NULL));          // 10 us high
 *        ERR_TRY(sys_io_claim_pulse(&c->bus, false, 3, 12, &bit));         // 3 us low, looked at 12 us after its start
 */
MUST_USE err_h sys_io_claim_pulse(const sys_io_claim_t* p, bool level, uint16_t drive_us, uint16_t sample_us, bool* high);

/**
 * @brief Notes when a taken pin's edges come, from now on, and nobody waits. Its interrupt does it: right to a few microseconds, but
 * now and then 60 late. A frame of bits needs `frame_us`: the hardware times it.
 * Ended with NULL, and by itself when the owner goes. The pin's events (INTR) end with it.
 * @param[in,out] p     The taken pin
 * @param[in,out] edges Where to, in the owner's struct: `us`, `max` and `mode` set, `count` is 0 from here on. NULL: no more
 * @return ERR_DEV_UNKNOWN_OP for a pin of an expander, or the error of the pin's device
 * @usage c->edges = (sys_io_edges_t){.us = c->edge_us, .max = 2, .mode = SYS_IO_INTR_MODE_BOTH_EDGES};
 *        ERR_TRY(sys_io_claim_edges(&c->echo, &c->edges));   // a step later: c->edges.count, c->edge_us[1] - c->edge_us[0]
 */
MUST_USE err_h sys_io_claim_edges(sys_io_claim_t* p, sys_io_edges_t* edges);

#ifdef __cplusplus
}
#endif
