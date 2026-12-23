/**
 * @file test_tps55289.c
 * @brief Host tests of the TPS55289 (device_tps55289.md): an enabled rail rises softly to its target and says ready,
 *        and a failed enable leaves it off, so the next one tries again.
 */
#include "host_err.h"
#include "iotest.h"
#include "sys_power_vreg_contract.h"
#include "ti2c_bus.h"

#define BUS 1u
#define TPS 5u

/** @brief The chip's registers and bits the tests look at (datasheet 7.6). */
#define REG_REF     0x00u /**< REF_LSB, REF_MSB */
#define REG_VOUT_FS 0x04u
#define REG_MODE    0x06u
#define MODE_OE     0x80u

/** @brief The type and the create struct, as on the wire (device_tps55289.json). */
#define TPS55289_TYPE_ID 0x0043u
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;
  uint8_t i2c_addr;
  sys_io_pin_t en_pin;
  sys_io_pin_t intr_pin;
} tps55289_wire_t;

static host_events_t s_ready;

void setUp(void) {
  dev_setup();
  io_reset();
  ti2c_reset();
  ti2c_regs[REG_VOUT_FS] = 0x03;  // internal feedback, 10 mV steps from 800 mV
  host_events_listen(&s_ready, SYS_EVENT_FILTER(VREG_EV_READY));
  TEST_ASSERT_NULL(create_raw(BUS, TI2C_BUS_TYPE_ID, 0, NULL, 0));
  const tps55289_wire_t cfg = {
      .i2c_bus = BUS, .i2c_addr = 0x74, .en_pin = SYS_IO_PIN_NONE, .intr_pin = SYS_IO_PIN_NONE};
  TEST_ASSERT_NULL(create_raw(TPS, TPS55289_TYPE_ID, 0, &cfg, sizeof cfg));
}

void tearDown(void) {
  ti2c_reset();
  dev_teardown();
  host_events_stop(&s_ready);
}

static err_h enable(uint8_t on) {
  return SYS_DEVICE_SET(TPS, CONTRACT_VREG, OP_ENABLE, .enable = on);
}

/** @brief The output voltage the REF registers ask for: 800 mV + 10 mV a step. */
static uint32_t out_mV(void) {
  return 800u + 10u * (ti2c_regs[REG_REF] | (uint32_t)ti2c_regs[REG_REF + 1] << 8);
}

void test_enable_rises_softly_to_the_target(void) {
  TEST_ASSERT_EQUAL_HEX8(0, ti2c_regs[REG_MODE] & MODE_OE);
  TEST_ASSERT_NULL(enable(1));
  TEST_ASSERT_EQUAL_HEX8(MODE_OE, ti2c_regs[REG_MODE] & MODE_OE);
  TEST_ASSERT_LESS_THAN_UINT32(5000, out_mV());
  host_ms(2000);
  TEST_ASSERT_EQUAL_UINT32(5000, out_mV());
  TEST_ASSERT_EQUAL_UINT32(1, s_ready.count);
}

void test_enable_after_a_failed_enable_switches_on(void) {
  ti2c_xfer_fail = true;
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, enable(1));
  ti2c_xfer_fail = false;
  TEST_ASSERT_EQUAL_HEX8(0, ti2c_regs[REG_MODE] & MODE_OE);
  TEST_ASSERT_NULL(enable(1));
  TEST_ASSERT_EQUAL_HEX8(MODE_OE, ti2c_regs[REG_MODE] & MODE_OE);
}

void test_an_enable_that_fails_after_the_output_went_on_switches_it_off(void) {
  // REF is written once before OE (the ramp's start) and again by the first step of the rise
  ti2c_fail_reg = REG_REF;
  ti2c_fail_skip = 1;
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, enable(1));
  ti2c_fail_reg = -1;
  TEST_ASSERT_EQUAL_HEX8(0, ti2c_regs[REG_MODE] & MODE_OE);
  host_ms(500);
  TEST_ASSERT_EQUAL_HEX8(0, ti2c_regs[REG_MODE] & MODE_OE);
  TEST_ASSERT_EQUAL_UINT32(0, s_ready.count);
}

void test_an_enable_of_a_rail_that_is_on_writes_nothing(void) {
  TEST_ASSERT_NULL(enable(1));
  host_ms(2000);
  const uint32_t writes = ti2c_writes;
  TEST_ASSERT_NULL(enable(1));
  TEST_ASSERT_EQUAL_UINT32(writes, ti2c_writes);
}
