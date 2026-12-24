/**
 * @file ti2c_bus.c
 * @brief ti2c, an I2C bus with one chip of registers (ti2c_bus.h).
 */
#include "ti2c_bus.h"

#include <string.h>

#include "sys_device_driver.h"
#include "sys_i2c_contract.h"

uint32_t ti2c_attach_calls;
uint32_t ti2c_detach_calls;
uint32_t ti2c_xfer_calls;
uint8_t ti2c_last_addr;
uint32_t ti2c_last_speed;
bool ti2c_attach_fail;
bool ti2c_xfer_fail;
int32_t ti2c_fail_reg = -1;
uint32_t ti2c_fail_skip;
void (*ti2c_after_write)(uint8_t reg);
void (*ti2c_after_read)(uint8_t reg);
err_h (*ti2c_chip)(const uint8_t* tx, size_t n, uint8_t* rx, size_t rn);
uint8_t ti2c_regs[512];
uint8_t ti2c_reg_size = 1;
uint8_t ti2c_written[64];
uint32_t ti2c_writes;
uint8_t ti2c_last_tx[80];
size_t ti2c_last_tx_len;
uint8_t ti2c_rx_fill[32];

void ti2c_reset(void) {
  ti2c_attach_calls = ti2c_detach_calls = ti2c_xfer_calls = ti2c_writes = 0;
  ti2c_last_addr = 0;
  ti2c_last_speed = 0;
  ti2c_attach_fail = ti2c_xfer_fail = false;
  ti2c_fail_reg = -1;
  ti2c_fail_skip = 0;
  ti2c_after_write = ti2c_after_read = NULL;
  ti2c_chip = NULL;
  ti2c_reg_size = 1;
  ti2c_last_tx_len = 0;
  memset(ti2c_regs, 0, sizeof ti2c_regs);
  memset(ti2c_last_tx, 0, sizeof ti2c_last_tx);
  memset(ti2c_rx_fill, 0, sizeof ti2c_rx_fill);
}

typedef struct {
  uint8_t dummy;
} ti2c_bus_t;

SYS_DEVICE_TYPE_DECLARE(TI2C_BUS, 0x7F24)
_Static_assert(TI2C_BUS_TYPE == TI2C_BUS_TYPE_ID, "ti2c_bus.h names the type");
#define SYS_DEVICE_CTX ti2c_bus_t

OP_DECLARE_WRITE(CONTRACT_I2C, OP_ATTACH) {
  (void)c, (void)out;
  ti2c_attach_calls++;
  ti2c_last_addr = args->addr;
  ti2c_last_speed = args->speed_Hz;
  ERR_CHECK(!ti2c_attach_fail, ERR_I2C_NO_ACK, .bus = 0, .addr = args->addr);
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_I2C, OP_DETACH) {
  (void)c, (void)out;
  ti2c_detach_calls++;
  ti2c_last_addr = args->addr;
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_I2C, OP_XFER) {
  (void)c, (void)out;
  ti2c_xfer_calls++;
  ti2c_last_addr = args->addr;
  ERR_CHECK(!ti2c_xfer_fail, ERR_I2C_NO_ACK, .bus = 0, .addr = args->addr);

  ti2c_last_tx_len = 0;
  if (args->w1 != NULL && args->n1 > 0) {
    memcpy(ti2c_last_tx, args->w1, args->n1);
    ti2c_last_tx_len += args->n1;
  }
  if (args->w2 != NULL && args->n2 > 0) {
    memcpy(ti2c_last_tx + ti2c_last_tx_len, args->w2, args->n2);
    ti2c_last_tx_len += args->n2;
  }

  if (ti2c_chip != NULL) {
    return ti2c_chip(ti2c_last_tx, ti2c_last_tx_len, args->r, args->rn);
  }
  if (args->w1 != NULL && args->n1 == 1 && args->w2 != NULL && args->n2 > 0 && args->rn == 0) {
    if (args->w1[0] == ti2c_fail_reg) {
      ERR_CHECK(ti2c_fail_skip > 0, ERR_I2C_NO_ACK, .bus = 0, .addr = args->addr);
      ti2c_fail_skip--;
    }
    memcpy(&ti2c_regs[args->w1[0] * ti2c_reg_size], args->w2, args->n2);
    if (ti2c_writes < sizeof ti2c_written) {
      ti2c_written[ti2c_writes] = args->w1[0];
    }
    ti2c_writes++;
    if (ti2c_after_write != NULL) {
      ti2c_after_write(args->w1[0]);
    }
  } else if (args->w1 != NULL && args->n1 == 1 && args->r != NULL && args->rn > 0) {
    memcpy(args->r, &ti2c_regs[args->w1[0] * ti2c_reg_size], args->rn);
    if (ti2c_after_read != NULL) {
      ti2c_after_read(args->w1[0]);
    }
  } else if (args->r != NULL && args->rn > 0) {
    memcpy(args->r, ti2c_rx_fill, args->rn);
  }
  return NULL;
}

static err_h ti2c_bus_create(uint8_t id, ti2c_bus_t* c, const cmd_none_t* cfg) {
  (void)id, (void)c, (void)cfg;
  return NULL;
}

static err_h ti2c_bus_hook(ti2c_bus_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_bus_ops[] = {
    OP_ENTRY_W(CONTRACT_I2C, OP_ATTACH),
    OP_ENTRY_W(CONTRACT_I2C, OP_DETACH),
    OP_ENTRY_W(CONTRACT_I2C, OP_XFER),
};
SYS_DEVICE_TYPE_DEFINE(TI2C_BUS, cmd_none_t, ti2c_bus_create, ti2c_bus_hook, ti2c_bus_hook, k_bus_ops)
