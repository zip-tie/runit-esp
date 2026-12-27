/**
 * @file tgpio_impl.h
 * @brief The ops and hooks of tgpio and tfixed (iotest.h), one copy for each: every write checks the pin with
 *        sys_io_pins_check_free and goes to the trace, the reads answer tgpio_pins. With TGPIO_FIXED (tfixed.c) there
 *        is no MODE, RESET, VOLTAGE, LEVELS, VOLTAGES, FAST_DRIVE, PULSE or EDGES (fixed-function pins).
 */
#pragma once

#include <stdio.h>

#include "iotest.h"

/** @brief The driver's struct. */
typedef struct {
  uint8_t id;
  sys_io_pins_t pins;
  tgpio_cfg_t cfg;
} tgpio_t;

#define SYS_DEVICE_CTX tgpio_t

/** @brief Appends "<what><dev>.<pin>" and, when `v` >= 0, "=<v>", to the trace. */
static void trace(char what, const tgpio_t* c, uint8_t pin, int32_t v) {
  const size_t n = strlen(tgpio_trace);
  if (v >= 0) {
    snprintf(tgpio_trace + n, sizeof tgpio_trace - n, "%c%u.%u=%ld ", what, c->id, pin, (long)v);
  } else {
    snprintf(tgpio_trace + n, sizeof tgpio_trace - n, "%c%u.%u ", what, c->id, pin);
  }
}

/** @brief A pin's state (pins past 8 share the last). */
static tgpio_pin_t* pin_state(const tgpio_t* c, uint8_t pin) {
  return &tgpio_pins[c->id][pin < 8u ? pin : 7u];
}

/** @brief A read's failure on a pin of `failing`. */
static err_h failing(const tgpio_t* c, uint8_t pin) {
  return pin < 8u && (c->cfg.failing & (1u << pin)) != 0u ? ERR_NEW(ERR_T_LOW, .a = pin) : NULL;
}

OP_DECLARE_READ(CONTRACT_IO, OP_LEVEL) {
  ERR_TRY(sys_io_pins_check(&c->pins, c->id, args->pin));
  ERR_TRY(failing(c, args->pin));
  const tgpio_pin_t* p = pin_state(c, args->pin);
  ERR_CHECK(p->mode != TGPIO_UNSET, ERR_IO_PIN_UNCONFIGURED, .id = c->id, .pin = args->pin);
  ERR_CHECK(p->mode <= SYS_IO_MODE_OUTPUT_OPEN_DRAIN_PULLUP, ERR_IO_WRONG_MODE, .id = c->id, .pin = args->pin,
            .mode = p->mode);
  if (args->pin < 8u && (c->cfg.short_level & (1u << args->pin)) != 0u) {
    return cmd_reply(out, &args->pin, 1);
  }
  return CMD_REPLY(CONTRACT_IO, OP_LEVEL, .pin = args->pin, .level = p->level);
}

OP_DECLARE_WRITE(CONTRACT_IO, OP_LEVEL) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  ERR_CHECK(!tgpio_fail_level, ERR_T_LOW, .a = args->pin);
  trace('L', c, args->pin, args->level);
  pin_state(c, args->pin)->level = args->level;
  return NULL;
}

#ifndef TGPIO_FIXED
OP_DECLARE_WRITE(CONTRACT_IO, OP_MODE) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  const bool no_pullup = args->pin < 8u && (c->cfg.no_pullup & (1u << args->pin)) != 0u;
  ERR_CHECK(!(no_pullup && args->mode == SYS_IO_MODE_INPUT_PULLUP), ERR_IO_MODE_UNSUPPORTED, .id = c->id,
            .pin = args->pin, .mode = args->mode);
  trace('M', c, args->pin, args->mode);
  pin_state(c, args->pin)->mode = args->mode;
  return NULL;
}
#endif

#ifndef TGPIO_FIXED
OP_DECLARE_WRITE(CONTRACT_IO, OP_RESET) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  trace('R', c, args->pin, -1);
  ERR_TRY(failing(c, args->pin));
  *pin_state(c, args->pin) = (tgpio_pin_t){.mode = TGPIO_UNSET};
  return NULL;
}
#endif

OP_DECLARE_WRITE(CONTRACT_IO, OP_INTR) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  trace('I', c, args->pin, args->cfg.mode);
  pin_state(c, args->pin)->intr = args->cfg.mode;
  return NULL;
}

#ifndef TGPIO_FIXED
OP_DECLARE_READ(CONTRACT_IO, OP_VOLTAGE) {
  ERR_TRY(sys_io_pins_check(&c->pins, c->id, args->pin));
  ERR_CHECK(!tgpio_fail_voltage, ERR_T_LOW, .a = args->pin);
  ERR_TRY(failing(c, args->pin));
  const tgpio_pin_t* p = pin_state(c, args->pin);
  ERR_CHECK(p->mode != TGPIO_UNSET, ERR_IO_PIN_UNCONFIGURED, .id = c->id, .pin = args->pin);
  ERR_CHECK(p->mode == SYS_IO_MODE_ADC, ERR_IO_WRONG_MODE, .id = c->id, .pin = args->pin, .mode = p->mode);
  return CMD_REPLY(CONTRACT_IO, OP_VOLTAGE, .pin = args->pin, .voltage_mV = p->mV);
}

OP_DECLARE_WRITE(CONTRACT_IO, OP_VOLTAGE) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  trace('V', c, args->pin, args->voltage_mV);
  pin_state(c, args->pin)->mV = args->voltage_mV;
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_IO, OP_PWM_DUTY) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  trace('D', c, args->pin, (int32_t)args->duty);
  pin_state(c, args->pin)->duty = args->duty;
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_IO, OP_PWM_FREQ) {
  return sys_io_pins_check_free(&c->pins, c->id, args->pin);
}
#endif

#ifndef TGPIO_FIXED
OP_DECLARE_READ(CONTRACT_IO, OP_FAST_DRIVE) {
  ERR_TRY(sys_io_pins_check(&c->pins, c->id, args->pin));
  return CMD_REPLY(CONTRACT_IO, OP_FAST_DRIVE, .set_low = tgpio_fast_half ? NULL : tgpio_fast_low,
                   .set_high = tgpio_fast_high, .ctx = c);
}
#endif

#ifndef TGPIO_FIXED
OP_DECLARE_READ(CONTRACT_IO, OP_PULSE) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  const bool high = tgpio_pulse == NULL || tgpio_pulse(args->pin, args);
  return CMD_REPLY(CONTRACT_IO, OP_PULSE, .pin = args->pin, .level = high);
}

OP_DECLARE_WRITE(CONTRACT_IO, OP_EDGES) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  tgpio_edges[args->pin & 7u] = args->edges;
  return NULL;
}
#endif

OP_DECLARE_READ(CONTRACT_IO, OP_AVAILABLE) {
  return CMD_REPLY(CONTRACT_IO, OP_AVAILABLE, c->pins.available);
}

OP_DECLARE_READ(CONTRACT_IO, OP_LOCKED) {
  return CMD_REPLY(CONTRACT_IO, OP_LOCKED, c->pins.locked);
}

OP_DECLARE_WRITE(CONTRACT_IO, OP_LOCK) {
  ERR_TRY(sys_io_pins_lock(&c->pins, c->id, args->pin));
  trace('K', c, args->pin, -1);
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_IO, OP_UNLOCK) {
  ERR_TRY(sys_io_pins_unlock(&c->pins, c->id, args->pin));
  trace('U', c, args->pin, -1);
  return NULL;
}

#ifndef TGPIO_FIXED
SYS_IO_LEVELS_HANDLER
SYS_IO_VOLTAGES_HANDLER
#endif

static err_h create(uint8_t id, tgpio_t* c, const tgpio_cfg_t* cfg) {
  c->id = id;
  c->cfg = *cfg;
  sys_io_pins_init(&c->pins, cfg->count);
  return NULL;
}

static err_h suspend(tgpio_t* c) {
  (void)c;
  return NULL;
}

static err_h resume(tgpio_t* c) {
  (void)c;
  return NULL;
}

