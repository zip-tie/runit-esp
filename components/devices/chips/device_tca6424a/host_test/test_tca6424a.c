/**
 * @file test_tca6424a.c
 * @brief Host tests of the TCA6424A (device_tca6424a.md): the start state, a pin's level and direction in the port
 *        registers, and a write that fails: the pin keeps what the chip has, and no later write brings the lost one.
 */
#include "host_err.h"
#include "iotest.h"
#include "ti2c_bus.h"

#define BUS 1u
#define TCA 5u

/** @brief The chip's registers as the driver writes them: port 0's address with the auto-increment bit. */
#define REG_OUTPUT 0x84u
#define REG_CONFIG 0x8Cu

/** @brief The type and the create struct, as on the wire (device_tca6424a.json). */
#define TCA6424A_TYPE_ID 0x0042u
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;
  uint8_t i2c_addr;
  sys_io_pin_t intr_pin;
  sys_io_pin_t rst_pin;
} tca6424a_wire_t;

void setUp(void) {
  dev_setup();
  io_reset();
  ti2c_reset();
  TEST_ASSERT_NULL(create_raw(BUS, TI2C_BUS_TYPE_ID, 0, NULL, 0));
  const tca6424a_wire_t cfg = {
      .i2c_bus = BUS, .i2c_addr = 0x22, .intr_pin = SYS_IO_PIN_NONE, .rst_pin = SYS_IO_PIN_NONE};
  TEST_ASSERT_NULL(create_raw(TCA, TCA6424A_TYPE_ID, 0, &cfg, sizeof cfg));
}

void tearDown(void) {
  ti2c_reset();
  dev_teardown();
}

static err_h set_level(uint8_t pin, uint8_t level) {
  return SYS_DEVICE_SET(TCA, CONTRACT_IO, OP_LEVEL, .pin = pin, .level = level);
}

static err_h set_mode(uint8_t pin, sys_io_intr_mode_e mode) {
  return SYS_DEVICE_SET(TCA, CONTRACT_IO, OP_MODE, .pin = pin, .mode = mode);
}

static err_h toggle(uint8_t pin) {
  return SYS_DEVICE_SET(TCA, CONTRACT_IO, OP_TOGGLE, .pin = pin);
}

/** @brief The three port registers from `reg` on hold these bytes. */
static void check_ports(uint8_t reg, uint8_t p0, uint8_t p1, uint8_t p2) {
  const uint8_t want[3] = {p0, p1, p2};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, &ti2c_regs[reg], sizeof want);
}

void test_create_makes_every_pin_an_input_with_its_latch_low(void) {
  check_ports(REG_OUTPUT, 0x00, 0x00, 0x00);
  check_ports(REG_CONFIG, 0xFF, 0xFF, 0xFF);
}

void test_a_level_and_a_mode_change_their_pin_only(void) {
  TEST_ASSERT_NULL(set_level(1, 1));
  TEST_ASSERT_NULL(set_level(23, 1));
  TEST_ASSERT_NULL(set_mode(10, SYS_IO_MODE_OUTPUT_PUSH_PULL));

  check_ports(REG_OUTPUT, 0x02, 0x00, 0x80);
  check_ports(REG_CONFIG, 0xFF, 0xFB, 0xFF);
}

void test_a_level_that_failed_does_not_go_out_with_another_pins(void) {
  ti2c_fail_reg = REG_OUTPUT;
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, set_level(3, 1));
  ti2c_fail_reg = -1;

  TEST_ASSERT_NULL(set_level(8, 1));

  check_ports(REG_OUTPUT, 0x00, 0x01, 0x00);
}

void test_a_mode_that_failed_does_not_go_out_with_another_pins(void) {
  ti2c_fail_reg = REG_CONFIG;
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, set_mode(3, SYS_IO_MODE_OUTPUT_PUSH_PULL));
  ti2c_fail_reg = -1;

  TEST_ASSERT_NULL(set_mode(8, SYS_IO_MODE_OUTPUT_PUSH_PULL));

  check_ports(REG_CONFIG, 0xFF, 0xFE, 0xFF);
}

void test_a_toggle_after_one_that_failed_flips_the_pin(void) {
  ti2c_fail_reg = REG_OUTPUT;
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, toggle(3));
  ti2c_fail_reg = -1;

  TEST_ASSERT_NULL(toggle(3));

  check_ports(REG_OUTPUT, 0x08, 0x00, 0x00);
}

void test_resume_writes_back_what_the_chip_had_not_what_failed(void) {
  TEST_ASSERT_NULL(set_level(0, 1));
  ti2c_fail_reg = REG_OUTPUT;
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, set_level(3, 1));
  ti2c_fail_reg = -1;
  TEST_ASSERT_NULL(op_write(TCA, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  memset(ti2c_regs, 0, sizeof ti2c_regs);

  TEST_ASSERT_NULL(op_write(TCA, CONTRACT_SYS_DEVICE_OP_RESUME));

  check_ports(REG_OUTPUT, 0x01, 0x00, 0x00);
  check_ports(REG_CONFIG, 0xFF, 0xFF, 0xFF);
}
