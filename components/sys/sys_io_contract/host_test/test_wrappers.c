/**
 * @file test_wrappers.c
 * @brief The caller's wrappers (sys_io_contract.h): prepare and release, fine on a device without MODE or RESET and
 *        passing on any other failure; prepare_input's pull-up, and its plain input where the pin has none; the level
 *        and voltage reads.
 */
#include "host_err.h"
#include "iotest.h"

void setUp(void) {
  dev_setup();
  io_reset();
  mk_gpio(3, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8, .no_pullup = 1u << 4, .failing = 1u << 6});
  mk_gpio(4, TFIXED_TYPE_ID, (tgpio_cfg_t){.count = 8});
  tgpio_trace[0] = '\0';
}

void tearDown(void) {
  dev_teardown();
}

void test_prepare_sets_the_mode(void) {
  TEST_ASSERT_NULL(sys_io_prepare(pin_of(3, 1), SYS_IO_MODE_OUTPUT_OPEN_DRAIN));
  TEST_ASSERT_EQUAL_STRING("M3.1=4 ", tgpio_trace);
  TEST_ASSERT_EQUAL_UINT8(SYS_IO_MODE_OUTPUT_OPEN_DRAIN, tgpio_pins[3][1].mode);
}

void test_prepare_is_fine_without_mode_and_passes_other_failures_on(void) {
  TEST_ASSERT_NULL(sys_io_prepare(pin_of(4, 1), SYS_IO_MODE_OUTPUT_PUSH_PULL));
  assert_call_err(ERR_DEV_BAD_PIN, sys_io_prepare(pin_of(3, 9), SYS_IO_MODE_INPUT), 3, CONTRACT_IO_OP_MODE,
                  CMD_DIR_WRITE);
  assert_call_err(ERR_DEV_NOT_FOUND, sys_io_prepare(pin_of(5, 1), SYS_IO_MODE_INPUT), 5, CONTRACT_IO_OP_MODE,
                  CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_STRING("", tgpio_trace);
}

void test_prepare_input_takes_the_pull_up(void) {
  TEST_ASSERT_NULL(sys_io_prepare_input(pin_of(3, 2)));
  TEST_ASSERT_EQUAL_STRING("M3.2=1 ", tgpio_trace);
}

void test_prepare_input_is_plain_where_the_pin_has_no_pull_up(void) {
  TEST_ASSERT_NULL(sys_io_prepare_input(pin_of(3, 4)));
  TEST_ASSERT_EQUAL_STRING("M3.4=0 ", tgpio_trace);
  TEST_ASSERT_EQUAL_UINT8(SYS_IO_MODE_INPUT, tgpio_pins[3][4].mode);
}

void test_prepare_input_passes_other_failures_on(void) {
  assert_call_err(ERR_DEV_BAD_PIN, sys_io_prepare_input(pin_of(3, 9)), 3, CONTRACT_IO_OP_MODE, CMD_DIR_WRITE);
  assert_call_err(ERR_DEV_UNKNOWN_OP, sys_io_prepare_input(pin_of(4, 2)), 4, CONTRACT_IO_OP_MODE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_STRING("", tgpio_trace);
}

void test_release_resets_and_is_fine_without_reset(void) {
  tgpio_pins[3][1].mode = SYS_IO_MODE_OUTPUT_PUSH_PULL;
  TEST_ASSERT_NULL(sys_io_release(pin_of(3, 1)));
  TEST_ASSERT_EQUAL_STRING("R3.1 ", tgpio_trace);
  TEST_ASSERT_EQUAL_UINT8(TGPIO_UNSET, tgpio_pins[3][1].mode);
  TEST_ASSERT_NULL(sys_io_release(pin_of(4, 1)));
  err_h e = sys_io_release(pin_of(3, 6));
  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_tag(unwrap(e, 3, CONTRACT_IO_OP_RESET, CMD_DIR_WRITE)));
  err_free(e);
}

void test_get_level(void) {
  bool level = true;
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_io_get_level(pin_of(3, 1), NULL));
  tgpio_pins[3][1] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT, .level = 0};
  TEST_ASSERT_NULL(sys_io_get_level(pin_of(3, 1), &level));
  TEST_ASSERT_FALSE(level);
  tgpio_pins[3][1].level = 1;
  TEST_ASSERT_NULL(sys_io_get_level(pin_of(3, 1), &level));
  TEST_ASSERT_TRUE(level);
  tgpio_pins[3][1].level = 2;  // any not 0 is high
  level = false;
  TEST_ASSERT_NULL(sys_io_get_level(pin_of(3, 1), &level));
  TEST_ASSERT_TRUE(level);
  tgpio_pins[3][2] = (tgpio_pin_t){.mode = SYS_IO_MODE_OUTPUT_PUSH_PULL, .level = 1};
  level = false;
  TEST_ASSERT_NULL(sys_io_get_level(pin_of(3, 2), &level));
  TEST_ASSERT_TRUE(level);
  level = true;
  assert_call_err(ERR_IO_PIN_UNCONFIGURED, sys_io_get_level(pin_of(3, 3), &level), 3, CONTRACT_IO_OP_LEVEL,
                  CMD_DIR_READ);
  TEST_ASSERT_TRUE(level);
}

void test_get_voltage(void) {
  int32_t mV = 99;
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_io_get_voltage(pin_of(3, 1), NULL));
  tgpio_pins[3][1] = (tgpio_pin_t){.mode = SYS_IO_MODE_ADC, .mV = -1234567};
  TEST_ASSERT_NULL(sys_io_get_voltage(pin_of(3, 1), &mV));
  TEST_ASSERT_EQUAL_INT32(-1234567, mV);
  tgpio_pins[3][2] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT};
  mV = 99;
  assert_call_err(ERR_IO_WRONG_MODE, sys_io_get_voltage(pin_of(3, 2), &mV), 3, CONTRACT_IO_OP_VOLTAGE, CMD_DIR_READ);
  TEST_ASSERT_EQUAL_INT32(99, mV);
}
