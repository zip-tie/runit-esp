/**
 * @file test_reads.c
 * @brief LEVELS and VOLTAGES (sys_io_read_levels / sys_io_read_voltages): each pin of the mask read as its one-pin
 *        read does, a pin not set up for the read left out, any other failure ending the read, a pin that does not
 *        exist refused, and VOLTAGES' rows in pin order up to the room of the answer.
 */
#include "iotest.h"

void setUp(void) {
  dev_setup();
  io_reset();
  mk_gpio(3, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8, .failing = 1u << 7, .short_level = 1u << 5});
}

void tearDown(void) {
  dev_teardown();
}

static err_h levels(uint64_t pins, io_levels_t* got) {
  memset(got, 0xA5, sizeof *got);
  return SYS_DEVICE_GET(3, CONTRACT_IO, OP_LEVELS, got, .pins = pins);
}

void test_levels_reads_every_pin_asked(void) {
  tgpio_pins[3][0] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT, .level = 1};
  tgpio_pins[3][1] = (tgpio_pin_t){.mode = SYS_IO_MODE_OUTPUT_PUSH_PULL, .level = 0};
  tgpio_pins[3][2] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT_PULLUP, .level = 1};
  tgpio_pins[3][6] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT, .level = 1};
  io_levels_t got;
  TEST_ASSERT_NULL(levels(0x47, &got));
  TEST_ASSERT_EQUAL_HEX64(0x47, got.read);
  TEST_ASSERT_EQUAL_HEX64(0x45, got.high);
  TEST_ASSERT_NULL(levels(0x02, &got));
  TEST_ASSERT_EQUAL_HEX64(0x02, got.read);
  TEST_ASSERT_EQUAL_HEX64(0x00, got.high);
  TEST_ASSERT_NULL(levels(0, &got));
  TEST_ASSERT_EQUAL_HEX64(0, got.read);
  TEST_ASSERT_EQUAL_HEX64(0, got.high);
}

void test_levels_leaves_out_pins_not_set_up_for_a_level(void) {
  tgpio_pins[3][0] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT, .level = 1};
  tgpio_pins[3][2] = (tgpio_pin_t){.mode = SYS_IO_MODE_ADC, .level = 1};  // WRONG_MODE
  tgpio_pins[3][4] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT, .level = 1};
  tgpio_pins[3][5] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT, .level = 1};  // answers a byte short
  io_levels_t got;
  TEST_ASSERT_NULL(levels(0x3F, &got));  // 1 and 3: UNCONFIGURED
  TEST_ASSERT_EQUAL_HEX64(0x11, got.read);
  TEST_ASSERT_EQUAL_HEX64(0x11, got.high);
}

void test_levels_ends_at_another_failure(void) {
  tgpio_pins[3][0] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT, .level = 1};
  tgpio_pins[3][7] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT, .level = 1};
  io_levels_t got;
  assert_call_err(ERR_T_LOW, levels(0x81, &got), 3, CONTRACT_IO_OP_LEVELS, CMD_DIR_READ);
}

void test_levels_refuses_a_pin_that_does_not_exist(void) {
  io_levels_t got;
  err_h e = levels(0x301, &got);
  const err_h cause = unwrap(e, 3, CONTRACT_IO_OP_LEVELS, CMD_DIR_READ);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_PIN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(8, ERR_DATA(cause, ERR_DEV_BAD_PIN)->pin);
  err_free(e);
  // The mask is checked before any pin is read: failing pin 7 is never reached
  tgpio_pins[3][7] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT, .level = 1};
  e = levels(0x181, &got);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_PIN, err_tag(unwrap(e, 3, CONTRACT_IO_OP_LEVELS, CMD_DIR_READ)));
  err_free(e);
}

/** @brief VOLTAGES of `pins` into `rows`, room for `room` of them; the answer's size in `len`. */
static err_h voltages(uint64_t pins, io_voltage_args_t* rows, uint32_t room, uint32_t* len) {
  memset(rows, 0xA5, room * sizeof *rows);
  const io_pins_args_t key = {.pins = pins};
  cmd_out_t out = {.data = (uint8_t*)rows, .cap = room * sizeof *rows, .len = 0};
  const cmd_in_t in = {.data = (const uint8_t*)&key, .len = sizeof key};
  const err_h e = sys_device_call(3, CMD_DIR_READ, CONTRACT_IO_OP_VOLTAGES, in, &out);
  *len = out.len;
  return e;
}

void test_voltages_gives_a_row_per_analog_pin_in_pin_order(void) {
  tgpio_pins[3][1] = (tgpio_pin_t){.mode = SYS_IO_MODE_ADC, .mV = 1100};
  tgpio_pins[3][2] = (tgpio_pin_t){.mode = SYS_IO_MODE_INPUT};  // WRONG_MODE: no row
  tgpio_pins[3][4] = (tgpio_pin_t){.mode = SYS_IO_MODE_ADC, .mV = -40};
  tgpio_pins[3][6] = (tgpio_pin_t){.mode = SYS_IO_MODE_ADC, .mV = 3300};
  io_voltage_args_t rows[4];
  uint32_t len = 0;
  TEST_ASSERT_NULL(voltages(0x5F, rows, 4, &len));  // 0 and 3: UNCONFIGURED
  TEST_ASSERT_EQUAL_UINT32(3 * sizeof rows[0], len);
  TEST_ASSERT_EQUAL_UINT8(1, rows[0].pin);
  TEST_ASSERT_EQUAL_INT32(1100, rows[0].voltage_mV);
  TEST_ASSERT_EQUAL_UINT8(4, rows[1].pin);
  TEST_ASSERT_EQUAL_INT32(-40, rows[1].voltage_mV);
  TEST_ASSERT_EQUAL_UINT8(6, rows[2].pin);
  TEST_ASSERT_EQUAL_INT32(3300, rows[2].voltage_mV);
  TEST_ASSERT_NULL(voltages(0x04, rows, 4, &len));
  TEST_ASSERT_EQUAL_UINT32(0, len);
}

void test_voltages_that_do_not_fit_are_out_full(void) {
  tgpio_pins[3][1] = (tgpio_pin_t){.mode = SYS_IO_MODE_ADC, .mV = 1};
  tgpio_pins[3][2] = (tgpio_pin_t){.mode = SYS_IO_MODE_ADC, .mV = 2};
  io_voltage_args_t rows[2];
  uint32_t len = 0;
  TEST_ASSERT_NULL(voltages(0x06, rows, 2, &len));
  TEST_ASSERT_EQUAL_UINT32(2 * sizeof rows[0], len);
  assert_call_err(ERR_CMD_OUT_FULL, voltages(0x06, rows, 1, &len), 3, CONTRACT_IO_OP_VOLTAGES, CMD_DIR_READ);
}

void test_voltages_ends_at_another_failure_and_refuses_a_missing_pin(void) {
  tgpio_pins[3][1] = (tgpio_pin_t){.mode = SYS_IO_MODE_ADC, .mV = 1};
  tgpio_pins[3][7] = (tgpio_pin_t){.mode = SYS_IO_MODE_ADC, .mV = 2};
  io_voltage_args_t rows[4];
  uint32_t len = 0;
  assert_call_err(ERR_T_LOW, voltages(0x82, rows, 4, &len), 3, CONTRACT_IO_OP_VOLTAGES, CMD_DIR_READ);
  err_h e = voltages(1ull << 40 | 0x02, rows, 4, &len);
  const err_h cause = unwrap(e, 3, CONTRACT_IO_OP_VOLTAGES, CMD_DIR_READ);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_PIN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(40, ERR_DATA(cause, ERR_DEV_BAD_PIN)->pin);
  err_free(e);
  // The mask is checked before any pin is read: failing pin 7 is never reached
  e = voltages(1ull << 40 | 0x82, rows, 4, &len);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_PIN, err_tag(unwrap(e, 3, CONTRACT_IO_OP_VOLTAGES, CMD_DIR_READ)));
  err_free(e);
}
