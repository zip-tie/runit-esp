/**
 * @file test_i2c_contract.c
 * @brief Host tests of sys_i2c_contract (sys_i2c_contract.c): attach/detach lifecycle and rollback, argument checks,
 *        raw write/read/write_read transfers, register helpers (bytes, BE/LE u16, read-modify-write update), and
 *        ERR_I2C_REG error wrapping.
 */
#include <string.h>

#include "host_err.h"
#include "../../../sys_device/host_test/devtest.h"
#include "sys_i2c_contract.h"

#define BUS_TYPE 0x7F21u

extern uint32_t ti2c_attach_calls;
extern uint32_t ti2c_detach_calls;
extern uint32_t ti2c_xfer_calls;
extern uint8_t ti2c_last_addr;
extern uint32_t ti2c_last_speed;
extern bool ti2c_attach_fail;
extern bool ti2c_xfer_fail;
extern uint8_t ti2c_regs[256];
extern uint8_t ti2c_last_tx[32];
extern size_t ti2c_last_tx_len;
extern uint8_t ti2c_rx_fill[32];

typedef struct __attribute__((packed)) {
  uint8_t bus;
  uint8_t addr;
  uint32_t speed_Hz;
  uint8_t null_dev;
} tchip_cfg_t;

typedef struct {
  sys_i2c_dev_t i2c;
} tchip_t;

static sys_i2c_dev_t* s_chip_dev;

SYS_DEVICE_TYPE_DECLARE(TI2C_CHIP, 0x7F22)
#define SYS_DEVICE_CTX tchip_t

static err_h tchip_create(uint8_t id, tchip_t* c, const tchip_cfg_t* cfg) {
  s_chip_dev = &c->i2c;
  return sys_i2c_dev_attach(id, cfg->null_dev ? NULL : &c->i2c, cfg->bus, cfg->addr, cfg->speed_Hz);
}

static err_h tchip_hook(tchip_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_chip_ops[] = {};
SYS_DEVICE_TYPE_DEFINE(TI2C_CHIP, tchip_cfg_t, tchip_create, tchip_hook, tchip_hook, k_chip_ops)

void setUp(void) {
  dev_setup();
  ti2c_attach_calls = 0;
  ti2c_detach_calls = 0;
  ti2c_xfer_calls = 0;
  ti2c_last_addr = 0;
  ti2c_last_speed = 0;
  ti2c_attach_fail = false;
  ti2c_xfer_fail = false;
  s_chip_dev = NULL;
  ti2c_last_tx_len = 0;
  memset(ti2c_regs, 0, sizeof ti2c_regs);
  memset(ti2c_last_tx, 0, sizeof ti2c_last_tx);
  memset(ti2c_rx_fill, 0, sizeof ti2c_rx_fill);
}

void tearDown(void) {
  dev_teardown();
}

void test_attach_validates_args_rolls_back_on_fail_and_detaches_on_remove(void) {
  TEST_ASSERT_NULL(create_raw(1, BUS_TYPE, 0, NULL, 0));
  mk(2);

  const tchip_cfg_t null_dev = {.bus = 1, .addr = 0x40, .speed_Hz = 400000, .null_dev = 1};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, create_raw(3, TI2C_CHIP_TYPE, 0, &null_dev, sizeof null_dev));

  const tchip_cfg_t bad_bus = {.bus = 2, .addr = 0x40, .speed_Hz = 400000};
  TEST_ASSERT_ERR_ROOT(ERR_DEV_UNKNOWN_OP, create_raw(3, TI2C_CHIP_TYPE, 0, &bad_bus, sizeof bad_bus));
  TEST_ASSERT_EQUAL_UINT32(0, ti2c_attach_calls);

  ti2c_attach_fail = true;
  const tchip_cfg_t ok = {.bus = 1, .addr = 0x42, .speed_Hz = 400000};
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, create_raw(3, TI2C_CHIP_TYPE, 0, &ok, sizeof ok));
  TEST_ASSERT_EQUAL_UINT32(1, ti2c_attach_calls);
  TEST_ASSERT_EQUAL_UINT32(0, ti2c_detach_calls);

  ti2c_attach_fail = false;
  TEST_ASSERT_NULL(create_raw(3, TI2C_CHIP_TYPE, 0, &ok, sizeof ok));
  TEST_ASSERT_EQUAL_UINT32(2, ti2c_attach_calls);
  TEST_ASSERT_EQUAL_HEX8(0x42, ti2c_last_addr);
  TEST_ASSERT_EQUAL_UINT32(400000, ti2c_last_speed);
  TEST_ASSERT_EQUAL_UINT8(1, s_chip_dev->attached);

  TEST_ASSERT_NULL(SYS_DEVICE_SET(3, CONTRACT_SYS_DEVICE, OP_REMOVE));
  TEST_ASSERT_EQUAL_UINT32(1, ti2c_detach_calls);
  TEST_ASSERT_EQUAL_HEX8(0x42, ti2c_last_addr);
}

void test_raw_transfers_and_validation(void) {
  TEST_ASSERT_NULL(create_raw(1, BUS_TYPE, 0, NULL, 0));
  const tchip_cfg_t ok = {.bus = 1, .addr = 0x50, .speed_Hz = 100000};
  TEST_ASSERT_NULL(create_raw(3, TI2C_CHIP_TYPE, 0, &ok, sizeof ok));

  uint8_t buf[4] = {0xAA, 0xBB, 0xCC, 0xDD};
  sys_i2c_dev_t unattached = {.bus = 1, .addr = 0x50, .attached = 0};

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_write(NULL, buf, 1));
  TEST_ASSERT_ERR_IS(ERR_I2C_DEV_NOT_ADDED, sys_i2c_write(&unattached, buf, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_write(s_chip_dev, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_write(s_chip_dev, buf, 0));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_read(s_chip_dev, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_read(s_chip_dev, buf, 0));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_write_read(s_chip_dev, NULL, 1, buf, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_write_read(s_chip_dev, buf, 0, buf, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_write_read(s_chip_dev, buf, 1, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_write_read(s_chip_dev, buf, 1, buf, 0));

  TEST_ASSERT_NULL(sys_i2c_write(s_chip_dev, buf, 3));
  TEST_ASSERT_EQUAL_UINT32(3, ti2c_last_tx_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(buf, ti2c_last_tx, 3);

  ti2c_rx_fill[0] = 0x12;
  ti2c_rx_fill[1] = 0x34;
  uint8_t rx[2] = {0};
  TEST_ASSERT_NULL(sys_i2c_read(s_chip_dev, rx, sizeof rx));
  TEST_ASSERT_EQUAL_HEX8(0x12, rx[0]);
  TEST_ASSERT_EQUAL_HEX8(0x34, rx[1]);

  const uint8_t cmd[2] = {0x99, 0x88};
  ti2c_rx_fill[0] = 0x56;
  ti2c_rx_fill[1] = 0x78;
  TEST_ASSERT_NULL(sys_i2c_write_read(s_chip_dev, cmd, sizeof cmd, rx, sizeof rx));
  TEST_ASSERT_EQUAL_UINT32(2, ti2c_last_tx_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(cmd, ti2c_last_tx, 2);
  TEST_ASSERT_EQUAL_HEX8(0x56, rx[0]);
  TEST_ASSERT_EQUAL_HEX8(0x78, rx[1]);
}

void test_register_helpers_u16_orders_update_and_err_wrapping(void) {
  TEST_ASSERT_NULL(create_raw(1, BUS_TYPE, 0, NULL, 0));
  const tchip_cfg_t ok = {.bus = 1, .addr = 0x48, .speed_Hz = 400000};
  TEST_ASSERT_NULL(create_raw(3, TI2C_CHIP_TYPE, 0, &ok, sizeof ok));

  const uint8_t w[] = {0x11, 0x22, 0x33};
  uint8_t r[3] = {0};
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_reg_write(s_chip_dev, 0x10, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_reg_write(s_chip_dev, 0x10, w, 0));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_reg_read(s_chip_dev, 0x10, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_reg_read(s_chip_dev, 0x10, r, 0));

  TEST_ASSERT_NULL(sys_i2c_reg_write(s_chip_dev, 0x10, w, sizeof w));
  TEST_ASSERT_NULL(sys_i2c_reg_read(s_chip_dev, 0x10, r, sizeof r));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(w, r, sizeof w);

  uint16_t v = 0;
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_reg_read_u16(s_chip_dev, 0x20, NULL, SYS_I2C_BE));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_reg_read_u16(s_chip_dev, 0x20, &v, (sys_i2c_order_e)2));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_i2c_reg_write_u16(s_chip_dev, 0x20, 0x1234, (sys_i2c_order_e)2));

  TEST_ASSERT_NULL(sys_i2c_reg_write_u16(s_chip_dev, 0x20, 0x1234, SYS_I2C_BE));
  TEST_ASSERT_EQUAL_HEX8(0x12, ti2c_regs[0x20]);
  TEST_ASSERT_EQUAL_HEX8(0x34, ti2c_regs[0x21]);
  TEST_ASSERT_NULL(sys_i2c_reg_read_u16(s_chip_dev, 0x20, &v, SYS_I2C_BE));
  TEST_ASSERT_EQUAL_HEX16(0x1234, v);
  TEST_ASSERT_NULL(sys_i2c_reg_read_u16(s_chip_dev, 0x20, &v, SYS_I2C_LE));
  TEST_ASSERT_EQUAL_HEX16(0x3412, v);

  TEST_ASSERT_NULL(sys_i2c_reg_write_u16(s_chip_dev, 0x22, 0xABCD, SYS_I2C_LE));
  TEST_ASSERT_EQUAL_HEX8(0xCD, ti2c_regs[0x22]);
  TEST_ASSERT_EQUAL_HEX8(0xAB, ti2c_regs[0x23]);
  TEST_ASSERT_NULL(sys_i2c_reg_read_u16(s_chip_dev, 0x22, &v, SYS_I2C_LE));
  TEST_ASSERT_EQUAL_HEX16(0xABCD, v);

  ti2c_regs[0x30] = 0xA5;
  TEST_ASSERT_NULL(sys_i2c_reg_update(s_chip_dev, 0x30, 0x3Cu, 0x18u));
  TEST_ASSERT_EQUAL_HEX8(0x99, ti2c_regs[0x30]);

  ti2c_xfer_fail = true;
  err_h e = sys_i2c_reg_write(s_chip_dev, 0x55, w, 1);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_I2C_REG, err_tag(e));
  TEST_ASSERT_EQUAL_HEX8(0x55, ERR_DATA(e, ERR_I2C_REG)->reg);
  TEST_ASSERT_EQUAL_UINT8(1, ERR_DATA(e, ERR_I2C_REG)->write);
  TEST_ASSERT_EQUAL_HEX32(ERR_I2C_NO_ACK, err_root_tag(e));
  err_free(e);

  e = sys_i2c_reg_read(s_chip_dev, 0x66, r, 1);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_I2C_REG, err_tag(e));
  TEST_ASSERT_EQUAL_HEX8(0x66, ERR_DATA(e, ERR_I2C_REG)->reg);
  TEST_ASSERT_EQUAL_UINT8(0, ERR_DATA(e, ERR_I2C_REG)->write);
  TEST_ASSERT_EQUAL_HEX32(ERR_I2C_NO_ACK, err_root_tag(e));
  err_free(e);
}
