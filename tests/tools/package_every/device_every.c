/**
 * @file device_every.c
 * @brief A device that is no device: it calls every function the firmware gives to packages, and what other drivers of
 * users need besides (each bus, pins of its own, text, floating point, 64-bit and double arithmetic). The test builds
 * it (tests/tools/test_package.py); it is not for a board.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_mem.h"
#include "board_random.h"
#include "board_time.h"
#include "sys_device_driver.h"
#include "sys_device_event_contract.h"
#include "sys_device_timer.h"
#include "sys_event.h"
#include "sys_hbridge_contract.h"
#include "sys_i2c_contract.h"
#include "sys_io_contract.h"
#include "sys_io_driver.h"
#include "sys_power_monitor_contract.h"
#include "sys_spi_contract/sys_spi_contract.h"
#include "sys_uart_contract.h"

SYS_DEVICE_TYPE_DECLARE(EVERY, 0x55C2)

#define OWN_EVERY_OPERATIONS(X, P)                                                                      \
  X(P, OP_VALUE,  0x00, cmd_none_t, int32_t, 0)                                                         \
  X(P, OP_TICK,   0x01, cmd_none_t, cmd_none_t, SYS_DEVICE_OP_LOCAL)                                    \
  X(P, OP_PIN,    0x02, cmd_none_t, sys_event_t, SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL) \
  X(P, OP_RX,     0x03, cmd_none_t, sys_uart_rx_t, SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)
SYS_DEVICE_OWN_DECLARE(OWN_EVERY)

typedef struct __attribute__((packed)) {
  uint8_t i2c_bus, spi_bus, uart, other;
  sys_io_pin_t in, out, cs;
} every_cfg_t;

typedef struct {
  uint8_t id;
  sys_i2c_dev_t i2c;
  sys_spi_dev_t spi;
  sys_uart_port_t rx;
  sys_io_claim_t in, out;
  sys_io_pins_t pins;
  sys_device_timer_t timer;
  sys_device_res_t frame_res, sub_res;
  uint8_t* frame;
  uint8_t* table;
  uint16_t sub;
  uint32_t busy, count;
  uint8_t owner, owner_gen;
  float value;
  char text[32];
} every_t;
#define SYS_DEVICE_CTX every_t

static const char* const k_names[] = {"zero", "one", "two"};

static err_h memory_release(void* arg) {
  every_t* c = arg;
  board_mem_free(c->frame);
  board_mem_free(c->table);
  return NULL;
}

static err_h sub_release(void* arg) {
  every_t* c = arg;
  return sys_event_unsubscribe(c->sub);
}

/** @brief A thermistor, a compass, an altitude: the maths of sensors. */
static float maths(float x) {
  return logf(x) + expf(x) + powf(x, 0.19f) + sqrtf(x) + sinf(x) * cosf(x) + atan2f(x, 2.0f) / x;
}

OP_DECLARE_READ(OWN_EVERY, OP_VALUE) {
  const double precise = (double)c->value * 1.000001;
  const int64_t scaled = (int64_t)(precise * 1000.0) / (int64_t)(1 + c->count);
  const int used = snprintf(c->text, sizeof(c->text), "%s %d", k_names[c->count % 3u], (int)scaled);
  c->value += strtof(c->text, NULL) + (float)strtol(c->text, NULL, 10) + (float)strlen(c->text) + (float)used;
  if (strncmp(c->text, "zero", 4) == 0 || memcmp(c->text, c->frame, c->count) == 0) {
    memmove(c->text + 1, c->text, c->count & 7u);
  }
  return CMD_REPLY(OWN_EVERY, OP_VALUE, (int32_t)scaled);
}

/** @brief A clock chip, a display with a frame, a device behind another one. */
OP_DECLARE_WRITE(OWN_EVERY, OP_TICK) {
  c->value = maths((float)(board_time_uptime_us() % 1000u) + (float)(board_random_u32() & 0xFFu));
  if (!board_time_set(1700000000000ull)) {
    c->count += (uint32_t)(board_time_unix_ms() / 1000u);
  }
  c->count += __atomic_exchange_n(&c->busy, 0u, __ATOMIC_ACQ_REL);  // a flag an ISR sets
  memset(c->frame, 0, 64);
  memcpy(c->table, c->frame, c->count & 63u);
  board_time_delay_us(5);
  board_time_delay_ms(1);
  uint8_t reg[4] = {0};
  err_h err = sys_i2c_write_read(&c->i2c, reg, 1, reg, sizeof(reg));
  if (err_drop(&err, ERR_DEV_UNKNOWN_OP)) {
    return NULL;
  }
  ERR_KEEP_FIRST(err, sys_spi_transfer(&c->spi, reg, reg, sizeof(reg)));
  ERR_KEEP_FIRST(err, sys_io_claim_drive(&c->out, true));
  if (sys_device_gen(c->owner) == c->owner_gen) {
    err_free(sys_device_deliver(c->owner, c->owner_gen, SYS_DEVICE_OWN_OP(0), reg, sizeof(reg)));
  }
  err_report(SYS_EVENT_PUBLISH_DEFER(IO_EV_RISING, c->id, 0, .level = 1));
  if (board_time_uptime_ms() > 1000u) {
    sys_device_timer_stop(&c->timer);
  }
  return err;
}

OP_DECLARE_EVENT(OWN_EVERY, OP_PIN) {
  return sys_device_self_suspended() ? NULL : sys_io_claim_drive(&c->out, event->key.channel != 0);
}

OP_DECLARE_WRITE_TAIL(OWN_EVERY, OP_RX) {
  memcpy(c->table, tail, tail_len < 64u ? tail_len : 64u);
  return NULL;
}

OP_DECLARE_ON_EVENT {
  return NULL;
}

OP_DECLARE_READ(CONTRACT_IO, OP_LEVEL) {
  ERR_TRY(sys_io_pins_check(&c->pins, c->id, args->pin));
  return CMD_REPLY(CONTRACT_IO, OP_LEVEL, .pin = args->pin, .level = 1);
}

SYS_IO_PINS_HANDLERS

OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  uint8_t ops[16];
  cmd_out_t answer = {.data = ops, .cap = sizeof(ops)};
  return sys_device_call(c->owner, CMD_DIR_READ, CONTRACT_SYS_DEVICE_OP_OPS, (cmd_in_t){NULL, 0}, &answer);
}

static err_h suspend(every_t* c) {
  return sys_io_claim_drive(&c->out, false);
}

static err_h resume(every_t* c) {
  int32_t mV = 0;
  ERR_TRY(SYS_DEVICE_GET(c->owner, CONTRACT_PMON, OP_VOLTAGE, &mV, .channel = 0));
  return SYS_DEVICE_SET(c->owner, CONTRACT_HBRIDGE, OP_COAST, .channel = 0);
}

static err_h create(uint8_t id, every_t* c, const every_cfg_t* cfg) {
  c->id = id;
  c->owner = sys_device_caller() != SYS_DEVICE_ID_NONE ? sys_device_caller() : cfg->other;
  c->owner_gen = sys_device_gen(c->owner);
  ERR_TRY(sys_device_use(id, cfg->other));
  ERR_TRY(sys_device_res_add(id, &c->frame_res, memory_release, c));
  c->frame = board_mem_calloc(64, BOARD_MEM_SPIRAM);
  c->table = board_mem_alloc(64, BOARD_MEM_INTERNAL);
  ERR_CHECK(c->frame != NULL && c->table != NULL, ERR_NO_MEM, .size = 64);
  sys_io_pins_init(&c->pins, 8);
  ERR_TRY(sys_i2c_dev_attach(id, &c->i2c, cfg->i2c_bus, 0x40, 400000));
  const spi_attach_args_t spi = {.cs = cfg->cs.pin, .queue_depth = 1, .clock_Hz = 1000000};
  ERR_TRY(sys_spi_dev_attach(id, &c->spi, cfg->spi_bus, &spi));
  ERR_TRY(sys_uart_port_subscribe(id, &c->rx, cfg->uart, OWN_EVERY_OP_RX));
  ERR_TRY(sys_io_claim_output(id, &c->out, cfg->out, false));
  ERR_TRY(sys_io_claim_input(id, &c->in, cfg->in, IO_EV_FALLING, OWN_EVERY_OP_PIN, SYS_IO_INTR_MODE_FALLING_EDGE));
  ERR_TRY(sys_device_event_subscribe((sys_event_key_t){.tag = IO_EV_RISING, .source = cfg->other, .channel = SYS_EVENT_ANY_CHANNEL}, id, &c->sub));
  ERR_TRY(sys_device_res_add(id, &c->sub_res, sub_release, c));
  ERR_TRY(sys_device_timer_init(id, &c->timer, OWN_EVERY_OP_TICK));
  sys_device_timer_start(&c->timer, 100);
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET), OP_ENTRY_W(CONTRACT_EVENT, OP_ON_EVENT),
    OP_ENTRY_R(CONTRACT_IO, OP_LEVEL),         SYS_IO_PINS_ENTRIES,
    OP_ENTRY_R(OWN_EVERY, OP_VALUE),           OP_ENTRY_W(OWN_EVERY, OP_TICK),
    OP_ENTRY_W(OWN_EVERY, OP_PIN),             OP_ENTRY_W(OWN_EVERY, OP_RX),
};

SYS_DEVICE_TYPE_DEFINE(EVERY, every_cfg_t, create, suspend, resume, k_ops)
