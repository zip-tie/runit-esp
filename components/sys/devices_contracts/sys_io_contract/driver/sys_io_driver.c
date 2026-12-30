/**
 * @file sys_io_driver.c
 * @brief The driver side of IO: the pin state of a device with pins (lock, checks, the LEVELS / VOLTAGES reads) and the
 * pin claims of a device that uses another device's pin (take, drive, release). The declarations are in sys_io_driver.h.
 */
#include "sys_io_driver.h"

#include <string.h>

#include "sys_device_event_contract.h"

_Static_assert(SYS_IO_PINS_MAX == 64, "the masks are u64");

/**
 * @brief Whether a pin is locked.
 * @param[in] s   The device's state
 * @param[in] pin Pin index
 * @return true when the pin is locked, by any owner
 */
static bool is_locked(const sys_io_pins_t* s, uint8_t pin) {
  return (s->locked & (1ULL << pin)) != 0;
}

void sys_io_pins_init(sys_io_pins_t* s, uint8_t count) {
  s->available = count >= SYS_IO_PINS_MAX ? ~(uint64_t)0 : (1ULL << count) - 1u;
  s->locked = 0;
  memset(s->owner, SYS_DEVICE_ID_NONE, sizeof(s->owner));
}

err_h sys_io_pins_check(const sys_io_pins_t* s, uint8_t dev, uint8_t pin) {
  ERR_CHECK(pin < SYS_IO_PINS_MAX && (s->available & (1ULL << pin)) != 0, ERR_DEV_BAD_PIN, .id = dev, .pin = pin);
  return NULL;
}

// A locked pin is its owner's to write; one locked for no device is nobody's.
err_h sys_io_pins_check_free(const sys_io_pins_t* s, uint8_t dev, uint8_t pin) {
  ERR_TRY(sys_io_pins_check(s, dev, pin));
  const uint8_t owner = s->owner[pin];
  const bool mine = owner != SYS_DEVICE_ID_NONE && owner == sys_device_caller();
  ERR_CHECK(!is_locked(s, pin) || mine, ERR_DEV_PIN_LOCKED, .id = dev, .pin = pin, .owner = owner);
  return NULL;
}

err_h sys_io_pins_lock(sys_io_pins_t* s, uint8_t dev, uint8_t pin) {
  ERR_TRY(sys_io_pins_check(s, dev, pin));
  ERR_CHECK(!is_locked(s, pin), ERR_DEV_PIN_LOCKED, .id = dev, .pin = pin, .owner = s->owner[pin]);
  s->locked |= (1ULL << pin);
  s->owner[pin] = sys_device_caller();
  return NULL;
}

err_h sys_io_pins_unlock(sys_io_pins_t* s, uint8_t dev, uint8_t pin) {
  ERR_TRY(sys_io_pins_check(s, dev, pin));
  if (!is_locked(s, pin)) {
    return NULL;
  }
  ERR_CHECK(s->owner[pin] == sys_device_caller(), ERR_DEV_PIN_NOT_OWNED, .id = dev, .pin = pin,
            .owner = s->owner[pin]);
  s->locked &= ~(1ULL << pin);
  s->owner[pin] = SYS_DEVICE_ID_NONE;
  return NULL;
}

/* ---- Many pins in one read ---- */

err_h sys_io_pins_check_mask(const sys_io_pins_t* s, uint8_t dev, uint64_t pins) {
  const uint64_t missing = pins & ~s->available;
  ERR_CHECK(missing == 0, ERR_DEV_BAD_PIN, .id = dev, .pin = (uint8_t)__builtin_ctzll(missing));
  return NULL;
}

/**
 * @brief Reads one pin with the device's own read into `answer`. A pin not set up for the op (ERR_IO_PIN_UNCONFIGURED,
 * ERR_IO_WRONG_MODE) is no error: `*got` is false then.
 * @param[in]  ctx    The driver's struct, given to `read`
 * @param[in]  read   The device's read of the op
 * @param[in]  pin    Pin index
 * @param[out] answer The answer's storage
 * @param[in]  size  The answer's size in bytes
 * @param[out] got    true when the read answered exactly `size` bytes
 * @return The error of the read, except the two above
 */
static err_h read_pin(void* ctx, cmd_f read, uint8_t pin, void* answer, uint32_t size, bool* got) {
  cmd_out_t one = {.data = answer, .cap = size};
  err_h err = read(ctx, (cmd_in_t){.data = &pin, .len = sizeof(pin)}, &one);
  *got = err == NULL && one.len == size;
  if (err_drop(&err, ERR_IO_PIN_UNCONFIGURED) || err_drop(&err, ERR_IO_WRONG_MODE)) {
    return NULL;
  }
  return err;
}

err_h sys_io_read_levels(void* ctx, const sys_io_pins_t* s, uint8_t dev, cmd_f level, uint64_t pins,
                         cmd_out_t* out) {
  ERR_TRY(sys_io_pins_check_mask(s, dev, pins));
  io_levels_t levels = {0};
  for (uint64_t left = pins; left != 0; left &= left - 1u) {
    const uint8_t pin = (uint8_t)__builtin_ctzll(left);
    io_level_args_t one;
    bool got;
    ERR_TRY(read_pin(ctx, level, pin, &one, sizeof(one), &got));
    if (got) {
      levels.read |= 1ULL << pin;
      levels.high |= one.level ? 1ULL << pin : 0u;
    }
  }
  return cmd_reply(out, &levels, sizeof(levels));
}

err_h sys_io_read_voltages(void* ctx, const sys_io_pins_t* s, uint8_t dev, cmd_f voltage, uint64_t pins,
                           cmd_out_t* out) {
  ERR_TRY(sys_io_pins_check_mask(s, dev, pins));
  out->len = 0;
  for (uint64_t left = pins; left != 0; left &= left - 1u) {
    const uint8_t pin = (uint8_t)__builtin_ctzll(left);
    io_voltage_args_t row;
    bool got;
    ERR_TRY(read_pin(ctx, voltage, pin, &row, sizeof(row), &got));
    if (got) {
      ERR_TRY(cmd_append(out, &row, sizeof(row)));
    }
  }
  return NULL;
}

/* ---- Claiming another device's pin ---- */

/* A device's own pins: take / drive in one order for every driver; the release is the registry's (a resource of the
 * owner). */

/**
 * @brief The owner's resource: undoes what was done to the pin (unsubscribe, edges, unlock, reset; not the reset with `keep`).
 * @param[in,out] arg The pin's sys_io_claim_t
 * @return The first error of the undo steps, or NULL
 */
static err_h release(void* arg) {
  sys_io_claim_t* p = arg;
  err_h err = NULL;
  if (p->subscribed) {
    ERR_KEEP_FIRST(err, sys_event_unsubscribe(p->sub));
    p->subscribed = false;
  }
  if (p->edges) {
    ERR_KEEP_FIRST(err, sys_io_claim_edges(p, NULL));  // also with `keep`: they go into the owner's memory
  }
  if (p->locked) {
    ERR_KEEP_FIRST(err, SYS_IO_WRITE(p->pin, OP_UNLOCK));
    p->locked = false;
  }
  if (p->used) {
    if (!p->keep) {
      ERR_KEEP_FIRST(err, sys_io_release(p->pin));
    }
    p->used = false;
  }
  return err;
}

/**
 * @brief Declares the use of the pin's device and makes the pin a resource of `owner`, before anything is done to it.
 * @param[in]  owner The owner's device ID
 * @param[out] p     The pin's claim; its `pin` is set
 * @param[in]  pin   The pin
 * @return The error of sys_device_use or of sys_device_res_add
 */
static err_h take(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin) {
  p->pin = pin;
  ERR_TRY(sys_device_use(owner, pin.device));
  return sys_device_res_add(owner, &p->res, release, p);
}

/**
 * @brief Subscribes the pin's `event` to the owner's own op `op`, inline: in the publisher's task (an I2C read, no
 * delay). Does nothing for `event` 0.
 * @param[in]  owner The owner's device ID
 * @param[out] p     The pin's claim; `sub` and `subscribed` are set on success
 * @param[in]  event Event tag (IO_EV_*), 0: none
 * @param[in]  op    The owner's own op (its SYS_DEVICE_OWN table)
 * @return ERR_BAD_ARG for an `op` that is not an own op, or the error of the subscription
 */
static err_h subscribe(uint8_t owner, sys_io_claim_t* p, uint32_t event, uint16_t op) {
  if (event == 0) {
    return NULL;
  }
  ERR_CHECK((op >> 8) == SYS_DEVICE_CONTRACT_OWN, ERR_BAD_ARG);
  const sys_event_key_t key = {.tag = event, .source = p->pin.device, .channel = p->pin.pin};
  ERR_TRY(sys_device_event_subscribe_op(key, owner, op, &p->sub));
  p->subscribed = true;
  return NULL;
}

err_h sys_io_claim(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin, sys_io_mode_e mode, uint32_t event,
                   uint16_t op) {
  p->pin = pin;  // p->pin keeps SYS_IO_PIN_NONE: nothing below is done for it
  if (!sys_io_pin_valid(pin)) {
    return NULL;
  }
  ERR_TRY(take(owner, p, pin));
  ERR_TRY(sys_io_prepare(pin, mode));
  p->used = true;
  ERR_TRY(SYS_IO_WRITE(pin, OP_LOCK));
  p->locked = true;
  return subscribe(owner, p, event, op);
}

err_h sys_io_claim_output(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin, bool level) {
  ERR_TRY(sys_io_claim(owner, p, pin, SYS_IO_MODE_OUTPUT_PUSH_PULL, 0, 0));
  return sys_io_claim_drive(p, level);  // SYS_IO_PIN_NONE: not locked, nothing done
}

err_h sys_io_claim_input(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin, uint32_t event, uint16_t op,
                         sys_io_intr_mode_e mode) {
  p->pin = pin;
  if (!sys_io_pin_valid(pin)) {
    return NULL;
  }
  ERR_TRY(take(owner, p, pin));
  ERR_TRY(sys_io_prepare_input(pin));
  p->used = true;
  ERR_TRY(subscribe(owner, p, event, op));
  ERR_TRY(SYS_IO_WRITE(pin, OP_INTR, .cfg = {.mode = mode}));
  ERR_TRY(SYS_IO_WRITE(pin, OP_LOCK));
  p->locked = true;
  return NULL;
}

err_h sys_io_claim_peripheral(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin) {
  p->pin = pin;
  if (!sys_io_pin_valid(pin)) {
    return NULL;
  }
  ERR_TRY(take(owner, p, pin));
  ERR_TRY(SYS_IO_WRITE(pin, OP_LOCK));
  p->locked = true;  // not `used`: the release unlocks it and leaves its mode to the peripheral
  return NULL;
}

err_h sys_io_claim_drive(const sys_io_claim_t* p, bool level) {
  return p->locked ? SYS_IO_WRITE(p->pin, OP_LEVEL, .level = level) : NULL;  // the pin's device lets its owner write
}

bool sys_io_claim_fast_drive(const sys_io_claim_t* p, io_fast_drive_t* out) {
  *out = (io_fast_drive_t){0};
  if (!p->locked) {
    return false;
  }
  err_h err = SYS_DEVICE_GET(p->pin.device, CONTRACT_IO, OP_FAST_DRIVE, out, .pin = p->pin.pin);
  if (err != NULL) {
    err_free(err);
    *out = (io_fast_drive_t){0};
    return false;
  }
  return out->set_low != NULL && out->set_high != NULL;
}

/* ---- A pin on time ---- */

err_h sys_io_claim_timed(uint8_t owner, sys_io_claim_t* p, sys_io_pin_t pin, sys_io_mode_e mode, bool level) {
  if (sys_io_pin_valid(pin)) {
    ERR_TRY(sys_device_require_op(owner, pin.device, CONTRACT_IO_OP_PULSE, CMD_DIR_READ));
  }
  ERR_TRY(sys_io_claim(owner, p, pin, mode, 0, 0));
  return sys_io_claim_drive(p, level);
}

err_h sys_io_claim_pulse(const sys_io_claim_t* p, bool level, uint16_t drive_us, uint16_t sample_us, bool* high) {
  io_level_args_t then = {0};
  if (p->locked) {
    ERR_TRY(SYS_DEVICE_GET(p->pin.device, CONTRACT_IO, OP_PULSE, &then, .pin = p->pin.pin, .level = level,
                           .drive_us = drive_us, .sample_us = sample_us));
  }
  if (high != NULL) {
    *high = then.level != 0;
  }
  return NULL;
}

err_h sys_io_claim_edges(sys_io_claim_t* p, sys_io_edges_t* edges) {
  if (!p->locked) {
    return NULL;
  }
  ERR_TRY(SYS_IO_WRITE(p->pin, OP_EDGES, .edges = edges));
  p->edges = edges != NULL;
  return NULL;
}
