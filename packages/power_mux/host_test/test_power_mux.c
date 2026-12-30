/**
 * @file test_power_mux.c
 * @brief Host tests of the power mux (device_power_mux.md): break before make, and a source whose pin could not be
 *        switched off still counts as on.
 */
#include "host_err.h"
#include "iotest.h"
#include "sys_power_supply_contract.h"

#define GPIO  1u
#define MUX   5u
#define PIN_A 2u
#define PIN_B 3u

/** @brief The type and the create struct, as on the wire (device_power_mux.json). */
#define POWER_MUX_TYPE_ID 0x004Au
typedef struct __attribute__((packed)) {
  sys_io_pin_t en_a_pin;
  sys_io_pin_t en_b_pin;
  uint8_t active_level;
  uint8_t switch_delay_ms;
} power_mux_wire_t;

void setUp(void) {
  dev_setup();
  io_reset();
  mk_gpio(GPIO, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
  const power_mux_wire_t cfg = {
      .en_a_pin = pin_of(GPIO, PIN_A), .en_b_pin = pin_of(GPIO, PIN_B), .active_level = 1, .switch_delay_ms = 20};
  TEST_ASSERT_NULL(create_raw(MUX, POWER_MUX_TYPE_ID, 0, &cfg, sizeof cfg));
}

void tearDown(void) {
  tgpio_fail_level = false;
  dev_teardown();
}

static err_h choose(sys_power_supply_source_e source) {
  return SYS_DEVICE_SET(MUX, CONTRACT_SUPPLY, OP_SOURCE, .source = source);
}

static uint8_t source_on(void) {
  sys_power_supply_source_e source = 0xFF;
  TEST_ASSERT_NULL(SYS_DEVICE_GET(MUX, CONTRACT_SUPPLY, OP_SOURCE, &source));
  return source;
}

static void assert_pins(uint8_t a, uint8_t b) {
  TEST_ASSERT_EQUAL_UINT8(a, tgpio_pins[GPIO][PIN_A].level);
  TEST_ASSERT_EQUAL_UINT8(b, tgpio_pins[GPIO][PIN_B].level);
}

void test_a_switch_waits_between_the_sources(void) {
  TEST_ASSERT_NULL(choose(SYS_POWER_SUPPLY_A));
  assert_pins(1, 0);
  const uint32_t before = host_now_ms();
  TEST_ASSERT_NULL(choose(SYS_POWER_SUPPLY_B));
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(before + 20, host_now_ms());
  assert_pins(0, 1);
  TEST_ASSERT_EQUAL_UINT8(SYS_POWER_SUPPLY_B, source_on());
}

void test_off_after_a_failed_off_switches_off(void) {
  TEST_ASSERT_NULL(choose(SYS_POWER_SUPPLY_A));
  tgpio_fail_level = true;
  TEST_ASSERT_ERR_ROOT(ERR_T_LOW, choose(SYS_POWER_SUPPLY_OFF));
  tgpio_fail_level = false;
  TEST_ASSERT_EQUAL_UINT8(SYS_POWER_SUPPLY_A, source_on());
  TEST_ASSERT_NULL(choose(SYS_POWER_SUPPLY_OFF));
  assert_pins(0, 0);
  TEST_ASSERT_EQUAL_UINT8(SYS_POWER_SUPPLY_OFF, source_on());
}

void test_the_other_source_after_a_failed_off_waits(void) {
  TEST_ASSERT_NULL(choose(SYS_POWER_SUPPLY_A));
  tgpio_fail_level = true;
  TEST_ASSERT_ERR_ROOT(ERR_T_LOW, choose(SYS_POWER_SUPPLY_B));
  assert_pins(1, 0);  // B never goes on while A could not be switched off
  tgpio_fail_level = false;
  const uint32_t before = host_now_ms();
  TEST_ASSERT_NULL(choose(SYS_POWER_SUPPLY_B));
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(before + 20, host_now_ms());
  assert_pins(0, 1);
}

void test_resume_switches_the_chosen_source_on_again(void) {
  TEST_ASSERT_NULL(choose(SYS_POWER_SUPPLY_B));
  TEST_ASSERT_NULL(op_write(MUX, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  assert_pins(0, 0);
  TEST_ASSERT_NULL(op_write(MUX, CONTRACT_SYS_DEVICE_OP_RESUME));
  assert_pins(0, 1);
}
