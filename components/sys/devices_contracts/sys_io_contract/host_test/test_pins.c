/**
 * @file test_pins.c
 * @brief A device's pin state (sys_io_driver.h): which pins exist, the checks before a read and a write, a lock taken
 *        once with its owner, an unlock by the owner only, a pin locked for no device, and a mask's check.
 */
#include "iotest.h"

void setUp(void) {
  dev_setup();
  io_reset();
}

void tearDown(void) {
  dev_teardown();
}

static void assert_bad_pin(err_h e, uint8_t id, uint8_t pin) {
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_PIN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(id, ERR_DATA(e, ERR_DEV_BAD_PIN)->id);
  TEST_ASSERT_EQUAL_UINT8(pin, ERR_DATA(e, ERR_DEV_BAD_PIN)->pin);
  err_free(e);
}

/** @brief Asserts `e`'s chain has ERR_DEV_PIN_LOCKED{id, pin, owner}, and frees it. */
static void assert_locked(err_h e, uint8_t id, uint8_t pin, uint8_t owner) {
  const err_h l = find_tag(e, ERR_DEV_PIN_LOCKED);
  TEST_ASSERT_EQUAL_UINT8(id, ERR_DATA(l, ERR_DEV_PIN_LOCKED)->id);
  TEST_ASSERT_EQUAL_UINT8(pin, ERR_DATA(l, ERR_DEV_PIN_LOCKED)->pin);
  TEST_ASSERT_EQUAL_UINT8(owner, ERR_DATA(l, ERR_DEV_PIN_LOCKED)->owner);
  err_free(e);
}

void test_init_makes_count_pins_and_locks_none(void) {
  sys_io_pins_t s;
  memset(&s, 0xA5, sizeof s);
  sys_io_pins_init(&s, 5);
  TEST_ASSERT_EQUAL_HEX64(0x1F, s.available);
  TEST_ASSERT_EQUAL_HEX64(0, s.locked);
  for (uint32_t i = 0; i < SYS_IO_PINS_MAX; i++) {
    TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_ID_NONE, s.owner[i]);
  }
  sys_io_pins_init(&s, 0);
  TEST_ASSERT_EQUAL_HEX64(0, s.available);
  sys_io_pins_init(&s, 1);
  TEST_ASSERT_EQUAL_HEX64(1, s.available);
  sys_io_pins_init(&s, 63);
  TEST_ASSERT_EQUAL_HEX64(0x7FFFFFFFFFFFFFFFull, s.available);
  sys_io_pins_init(&s, 64);
  TEST_ASSERT_EQUAL_HEX64(~0ull, s.available);
  sys_io_pins_init(&s, 200);
  TEST_ASSERT_EQUAL_HEX64(~0ull, s.available);
}

void test_check_takes_the_pins_that_exist(void) {
  sys_io_pins_t s;
  sys_io_pins_init(&s, 5);
  TEST_ASSERT_NULL(sys_io_pins_check(&s, 3, 0));
  TEST_ASSERT_NULL(sys_io_pins_check(&s, 3, 4));
  assert_bad_pin(sys_io_pins_check(&s, 3, 5), 3, 5);
  assert_bad_pin(sys_io_pins_check_free(&s, 3, 5), 3, 5);
  sys_io_pins_init(&s, 64);
  TEST_ASSERT_NULL(sys_io_pins_check(&s, 3, 63));
  assert_bad_pin(sys_io_pins_check(&s, 3, 64), 3, 64);
  assert_bad_pin(sys_io_pins_check(&s, 3, 200), 3, 200);
}

void test_a_lock_is_taken_once_and_unlock_is_its_owner_s(void) {
  sys_io_pins_t s;
  sys_io_pins_init(&s, 8);
  TEST_ASSERT_NULL(sys_io_pins_lock(&s, 3, 6));  // outside an op: for no device
  TEST_ASSERT_EQUAL_HEX64(1u << 6, s.locked);
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_ID_NONE, s.owner[6]);
  assert_locked(sys_io_pins_lock(&s, 3, 6), 3, 6, SYS_DEVICE_ID_NONE);
  assert_locked(sys_io_pins_check_free(&s, 3, 6), 3, 6, SYS_DEVICE_ID_NONE);  // nobody's to write
  TEST_ASSERT_NULL(sys_io_pins_check(&s, 3, 6));                               // reads stay allowed
  TEST_ASSERT_NULL(sys_io_pins_check_free(&s, 3, 5));
  assert_bad_pin(sys_io_pins_lock(&s, 3, 8), 3, 8);
  assert_bad_pin(sys_io_pins_unlock(&s, 3, 8), 3, 8);
  TEST_ASSERT_EQUAL_HEX64(1u << 6, s.locked);
  TEST_ASSERT_NULL(sys_io_pins_unlock(&s, 3, 5));  // not locked: stays so
  TEST_ASSERT_EQUAL_HEX64(1u << 6, s.locked);
  TEST_ASSERT_NULL(sys_io_pins_unlock(&s, 3, 6));
  TEST_ASSERT_EQUAL_HEX64(0, s.locked);
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_ID_NONE, s.owner[6]);
}

void test_the_lock_of_a_device_s_op_is_that_device_s(void) {
  mk_gpio(3, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_PERIPHERAL, pin_of(3, 2), 0, 0, 0)));
  TEST_ASSERT_EQUAL_HEX64(1u << 2, locked_of(3));
  err_h e = SYS_IO_WRITE(pin_of(3, 2), OP_LEVEL, .level = 1);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_PIN_LOCKED, err_tag(unwrap(e, 3, CONTRACT_IO_OP_LEVEL, CMD_DIR_WRITE)));
  assert_locked(e, 3, 2, 10);
  tgpio_trace[0] = '\0';
  TEST_ASSERT_NULL(SYS_DEVICE_SET(10, OWN_TU, OP_DRIVE, .v = 1));  // the owner writes it with the same op
  TEST_ASSERT_EQUAL_STRING("L3.2=1 ", tgpio_trace);
  TEST_ASSERT_NULL(SYS_IO_WRITE(pin_of(3, 3), OP_LEVEL, .level = 1));
  tgpio_pins[3][2].mode = SYS_IO_MODE_OUTPUT_PUSH_PULL;
  bool level = false;
  TEST_ASSERT_NULL(sys_io_get_level(pin_of(3, 2), &level));
  TEST_ASSERT_TRUE(level);
}

void test_only_the_owner_unlocks_and_no_one_else_locks(void) {
  mk_gpio(3, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_PERIPHERAL, pin_of(3, 2), 0, 0, 0)));
  err_h e = SYS_IO_WRITE(pin_of(3, 2), OP_UNLOCK);
  const err_h cause = unwrap(e, 3, CONTRACT_IO_OP_UNLOCK, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_PIN_NOT_OWNED, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(cause, ERR_DEV_PIN_NOT_OWNED)->id);
  TEST_ASSERT_EQUAL_UINT8(2, ERR_DATA(cause, ERR_DEV_PIN_NOT_OWNED)->pin);
  TEST_ASSERT_EQUAL_UINT8(10, ERR_DATA(cause, ERR_DEV_PIN_NOT_OWNED)->owner);
  err_free(e);
  TEST_ASSERT_EQUAL_HEX64(1u << 2, locked_of(3));
  assert_locked(create_user(11, ucfg(TU_PERIPHERAL, pin_of(3, 2), 0, 0, 0)), 3, 2, 10);
  TEST_ASSERT_FALSE(exists(11));
  TEST_ASSERT_EQUAL_HEX64(1u << 2, locked_of(3));
  TEST_ASSERT_NULL(op_write(10, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_HEX64(0, locked_of(3));
}

void test_a_mask_s_check_names_its_lowest_missing_pin(void) {
  sys_io_pins_t s;
  sys_io_pins_init(&s, 5);
  TEST_ASSERT_NULL(sys_io_pins_check_mask(&s, 3, 0));
  TEST_ASSERT_NULL(sys_io_pins_check_mask(&s, 3, 0x1F));
  assert_bad_pin(sys_io_pins_check_mask(&s, 3, 0x61), 3, 5);
  assert_bad_pin(sys_io_pins_check_mask(&s, 3, 1ull << 63), 3, 63);
  sys_io_pins_init(&s, 64);
  TEST_ASSERT_NULL(sys_io_pins_check_mask(&s, 3, ~0ull));
}
