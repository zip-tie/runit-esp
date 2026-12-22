/**
 * @file test_claim.c
 * @brief Claiming another device's pin (sys_io_driver.h): what each claim does to the pin and in which order, the
 *        pin's event reaching the owner's op, nothing for an unused pin, the release when the owner is removed or its
 *        create() fails (unsubscribe, unlock, reset; no reset with `keep` or for a peripheral), a claim refused part
 *        way, and the drive and fast drive of a claimed pin.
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

#define EDGE OWN_TU_OP_EDGE

/** @brief Publishes IO event `tag` of pin (device, pin) with `value`. */
static void edge(uint32_t tag, uint8_t device, uint8_t pin, int32_t value) {
  TEST_ASSERT_NULL(sys_event_publish((sys_event_key_t){.tag = tag, .source = device, .channel = pin}, 0, &value,
                                     sizeof value));
}

/** @brief Asserts a claim's flags. */
static void assert_flags(uint8_t id, bool used, bool locked, bool subscribed) {
  const sys_io_claim_t* p = &tuser_seen[id].claim;
  TEST_ASSERT_EQUAL_MESSAGE(used, p->used, "used");
  TEST_ASSERT_EQUAL_MESSAGE(locked, p->locked, "locked");
  TEST_ASSERT_EQUAL_MESSAGE(subscribed, p->subscribed, "subscribed");
  TEST_ASSERT_FALSE(p->keep);
}

void test_a_claim_of_no_pin_does_nothing(void) {
  const sys_io_pin_t none = SYS_IO_PIN_NONE;
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_CLAIM, none, SYS_IO_MODE_INPUT, IO_EV_RISING, EDGE)));
  TEST_ASSERT_NULL(create_user(11, ucfg(TU_OUTPUT, none, 1, 0, 0)));
  TEST_ASSERT_NULL(create_user(12, ucfg(TU_INPUT, none, SYS_IO_INTR_MODE_RISING_EDGE, IO_EV_RISING, EDGE)));
  TEST_ASSERT_NULL(create_user(13, ucfg(TU_PERIPHERAL, none, 0, 0, 0)));
  for (uint8_t id = 10; id <= 13; id++) {
    TEST_ASSERT_EQUAL_UINT8(SYS_IO_PIN_NONE_DEVICE, tuser_seen[id].claim.pin.device);
    TEST_ASSERT_EQUAL_UINT8(SYS_IO_PIN_NONE_INDEX, tuser_seen[id].claim.pin.pin);
    assert_flags(id, false, false, false);
  }
  TEST_ASSERT_NULL(SYS_DEVICE_SET(11, OWN_TU, OP_DRIVE, .v = 1));
  tuser_seen[11].fast = true;
  memset(&tuser_seen[11].fast_out, 0xA5, sizeof tuser_seen[11].fast_out);
  TEST_ASSERT_NULL(op_write(11, OWN_TU_OP_FAST));
  TEST_ASSERT_FALSE(tuser_seen[11].fast);
  TEST_ASSERT_NULL(tuser_seen[11].fast_out.set_low);
  TEST_ASSERT_NULL(tuser_seen[11].fast_out.ctx);
  for (uint8_t id = 10; id <= 13; id++) {
    TEST_ASSERT_NULL(op_write(id, CONTRACT_SYS_DEVICE_OP_REMOVE));
  }
  TEST_ASSERT_EQUAL_STRING("", tgpio_trace);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_claim_sets_the_mode_then_locks_and_uses_the_device(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_CLAIM, pin_of(3, 2), SYS_IO_MODE_PWM, 0, 0)));
  TEST_ASSERT_EQUAL_STRING("M3.2=6 K3.2 ", tgpio_trace);
  assert_flags(10, true, true, false);
  TEST_ASSERT_EQUAL_UINT8(3, tuser_seen[10].claim.pin.device);
  TEST_ASSERT_EQUAL_UINT8(2, tuser_seen[10].claim.pin.pin);
  TEST_ASSERT_EQUAL_HEX64(1u << 2, locked_of(3));
  assert_call_err(ERR_DEV_IN_USE, op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE), 3, CONTRACT_SYS_DEVICE_OP_REMOVE,
                  CMD_DIR_WRITE);
}

void test_claim_subscribes_the_pin_s_event_to_the_owner_s_op(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_CLAIM, pin_of(3, 2), SYS_IO_MODE_INPUT, IO_EV_RISING, EDGE)));
  assert_flags(10, true, true, true);
  edge(IO_EV_RISING, 3, 1, 1);
  edge(IO_EV_RISING, 4, 2, 1);
  edge(IO_EV_FALLING, 3, 2, 0);
  TEST_ASSERT_EQUAL_UINT32(0, tuser_seen[10].edges);
  edge(IO_EV_RISING, 3, 2, 77);
  TEST_ASSERT_EQUAL_UINT32(1, tuser_seen[10].edges);
  TEST_ASSERT_EQUAL_HEX32(IO_EV_RISING, tuser_seen[10].edge_tag);
  TEST_ASSERT_EQUAL_UINT16(2, tuser_seen[10].edge_channel);
  TEST_ASSERT_EQUAL_INT32(77, tuser_seen[10].edge_value);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_claim_refuses_an_event_op_not_its_own_and_undoes_the_rest(void) {
  TEST_ASSERT_ERR_HAS(ERR_BAD_ARG, create_user(10, ucfg(TU_CLAIM, pin_of(3, 2), SYS_IO_MODE_INPUT, IO_EV_RISING,
                                                        CONTRACT_IO_OP_LEVEL)));
  TEST_ASSERT_FALSE(exists(10));
  TEST_ASSERT_EQUAL_STRING("M3.2=0 K3.2 U3.2 R3.2 ", tgpio_trace);
  TEST_ASSERT_EQUAL_HEX64(0, locked_of(3));
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));  // no use of it is left
}

void test_claim_refuses_the_event_contract_s_on_event_op(void) {
  // sys_device_event_subscribe_op takes ON_EVENT; a claim takes only the owner's own ops
  TEST_ASSERT_ERR_HAS(ERR_BAD_ARG, create_user(10, ucfg(TU_CLAIM, pin_of(3, 2), SYS_IO_MODE_INPUT, IO_EV_RISING,
                                                        CONTRACT_EVENT_OP_ON_EVENT)));
  TEST_ASSERT_FALSE(exists(10));
  TEST_ASSERT_EQUAL_HEX64(0, locked_of(3));
}

void test_claim_output_drives_its_level_last(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_OUTPUT, pin_of(3, 2), 1, 0, 0)));
  TEST_ASSERT_NULL(create_user(11, ucfg(TU_OUTPUT, pin_of(3, 3), 0, 0, 0)));
  TEST_ASSERT_EQUAL_STRING("M3.2=3 K3.2 L3.2=1 M3.3=3 K3.3 L3.3=0 ", tgpio_trace);
  assert_flags(10, true, true, false);
  tgpio_trace[0] = '\0';
  TEST_ASSERT_NULL(SYS_DEVICE_SET(10, OWN_TU, OP_DRIVE, .v = 0));
  TEST_ASSERT_EQUAL_STRING("L3.2=0 ", tgpio_trace);
}

void test_claim_input_pulls_up_arms_and_locks(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_INPUT, pin_of(3, 2), SYS_IO_INTR_MODE_FALLING_EDGE, IO_EV_FALLING, EDGE)));
  TEST_ASSERT_EQUAL_STRING("M3.2=1 I3.2=2 K3.2 ", tgpio_trace);
  assert_flags(10, true, true, true);
  edge(IO_EV_FALLING, 3, 2, 0);
  TEST_ASSERT_EQUAL_UINT32(1, tuser_seen[10].edges);
}

void test_claim_input_is_plain_without_a_pull_up_and_needs_no_event(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_INPUT, pin_of(3, 4), SYS_IO_INTR_MODE_BOTH_EDGES, 0, 0)));
  TEST_ASSERT_EQUAL_STRING("M3.4=0 I3.4=3 K3.4 ", tgpio_trace);
  assert_flags(10, true, true, false);
}

void test_claim_input_refuses_an_event_op_not_its_own(void) {
  TEST_ASSERT_ERR_HAS(ERR_BAD_ARG,
                      create_user(10, ucfg(TU_INPUT, pin_of(3, 2), SYS_IO_INTR_MODE_RISING_EDGE, IO_EV_RISING,
                                           CONTRACT_IO_OP_LEVEL)));
  TEST_ASSERT_EQUAL_STRING("M3.2=1 R3.2 ", tgpio_trace);  // never armed nor locked
  TEST_ASSERT_EQUAL_HEX64(0, locked_of(3));
}

void test_claim_peripheral_only_locks(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_PERIPHERAL, pin_of(3, 2), 0, 0, 0)));
  TEST_ASSERT_EQUAL_STRING("K3.2 ", tgpio_trace);
  assert_flags(10, false, true, false);
  TEST_ASSERT_NULL(op_write(10, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_STRING("K3.2 U3.2 ", tgpio_trace);  // its mode is the peripheral's: no reset
}

void test_removing_the_owner_undoes_the_claim(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_CLAIM, pin_of(3, 2), SYS_IO_MODE_INPUT, IO_EV_RISING, EDGE)));
  tgpio_trace[0] = '\0';
  TEST_ASSERT_NULL(op_write(10, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_STRING("U3.2 R3.2 ", tgpio_trace);
  TEST_ASSERT_EQUAL_HEX64(0, locked_of(3));
  TEST_ASSERT_EQUAL_UINT8(TGPIO_UNSET, tgpio_pins[3][2].mode);
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_CLAIM, pin_of(3, 5), SYS_IO_MODE_INPUT, 0, 0)));
  edge(IO_EV_RISING, 3, 2, 1);  // the old subscription is gone
  TEST_ASSERT_EQUAL_UINT32(0, tuser_seen[10].edges);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_removing_the_owner_frees_its_subscription(void) {
  // More claims with an event than there are subscriptions: each removal must give its subscription back
  for (uint32_t i = 0; i <= CONFIG_SYS_EVENT_MAX_SUBS; i++) {
    TEST_ASSERT_NULL(create_user(10, ucfg(TU_CLAIM, pin_of(3, 2), SYS_IO_MODE_INPUT, IO_EV_RISING, EDGE)));
    TEST_ASSERT_NULL(op_write(10, CONTRACT_SYS_DEVICE_OP_REMOVE));
  }
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_keep_leaves_the_pin_as_it_is(void) {
  tuser_cfg_t cfg = ucfg(TU_OUTPUT, pin_of(3, 2), 1, 0, 0);
  cfg.keep = 1;
  TEST_ASSERT_NULL(create_user(10, cfg));
  tgpio_trace[0] = '\0';
  TEST_ASSERT_NULL(op_write(10, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_STRING("U3.2 ", tgpio_trace);
  TEST_ASSERT_EQUAL_UINT8(SYS_IO_MODE_OUTPUT_PUSH_PULL, tgpio_pins[3][2].mode);
  TEST_ASSERT_EQUAL_UINT8(1, tgpio_pins[3][2].level);
  TEST_ASSERT_EQUAL_HEX64(0, locked_of(3));
}

void test_a_failed_create_undoes_the_claim(void) {
  tuser_cfg_t cfg = ucfg(TU_CLAIM, pin_of(3, 2), SYS_IO_MODE_INPUT, IO_EV_RISING, EDGE);
  cfg.fail = 1;
  TEST_ASSERT_ERR_HAS(ERR_T_LOW, create_user(10, cfg));
  TEST_ASSERT_EQUAL_STRING("M3.2=0 K3.2 U3.2 R3.2 ", tgpio_trace);
  TEST_ASSERT_EQUAL_HEX64(0, locked_of(3));
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_CLAIM, pin_of(3, 5), SYS_IO_MODE_INPUT, 0, 0)));
  edge(IO_EV_RISING, 3, 2, 1);
  TEST_ASSERT_EQUAL_UINT32(0, tuser_seen[10].edges);
}

void test_a_claim_on_a_device_not_there_does_nothing(void) {
  TEST_ASSERT_ERR_HAS(ERR_DEV_NOT_FOUND, create_user(10, ucfg(TU_OUTPUT, pin_of(7, 1), 1, 0, 0)));
  TEST_ASSERT_ERR_HAS(ERR_DEV_NOT_FOUND, create_user(10, ucfg(TU_INPUT, pin_of(7, 1), 1, 0, 0)));
  TEST_ASSERT_ERR_HAS(ERR_DEV_NOT_FOUND, create_user(10, ucfg(TU_PERIPHERAL, pin_of(7, 1), 0, 0, 0)));
  TEST_ASSERT_EQUAL_STRING("", tgpio_trace);
}

void test_a_claim_of_a_pin_another_owns_leaves_it_to_its_owner(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_OUTPUT, pin_of(3, 2), 1, 0, 0)));
  tgpio_trace[0] = '\0';
  TEST_ASSERT_ERR_HAS(ERR_DEV_PIN_LOCKED, create_user(11, ucfg(TU_CLAIM, pin_of(3, 2), SYS_IO_MODE_INPUT, 0, 0)));
  TEST_ASSERT_ERR_HAS(ERR_DEV_PIN_LOCKED, create_user(11, ucfg(TU_OUTPUT, pin_of(3, 2), 0, 0, 0)));
  TEST_ASSERT_ERR_HAS(ERR_DEV_PIN_LOCKED, create_user(11, ucfg(TU_INPUT, pin_of(3, 2), 1, 0, 0)));
  TEST_ASSERT_ERR_HAS(ERR_DEV_PIN_LOCKED, create_user(11, ucfg(TU_PERIPHERAL, pin_of(3, 2), 0, 0, 0)));
  TEST_ASSERT_EQUAL_STRING("", tgpio_trace);  // nothing written, nothing undone
  TEST_ASSERT_EQUAL_HEX64(1u << 2, locked_of(3));
  TEST_ASSERT_EQUAL_UINT8(SYS_IO_MODE_OUTPUT_PUSH_PULL, tgpio_pins[3][2].mode);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(10, OWN_TU, OP_DRIVE, .v = 0));
  TEST_ASSERT_EQUAL_STRING("L3.2=0 ", tgpio_trace);
}

void test_a_pin_without_mode_or_reset(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_OUTPUT, pin_of(4, 1), 1, 0, 0)));
  TEST_ASSERT_EQUAL_STRING("K4.1 L4.1=1 ", tgpio_trace);
  TEST_ASSERT_NULL(op_write(10, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_STRING("K4.1 L4.1=1 U4.1 ", tgpio_trace);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
  tgpio_trace[0] = '\0';
  TEST_ASSERT_ERR_HAS(ERR_DEV_UNKNOWN_OP,
                      create_user(10, ucfg(TU_INPUT, pin_of(4, 1), 1, 0, 0)));  // an input needs MODE
  TEST_ASSERT_EQUAL_STRING("", tgpio_trace);
}

void test_a_failed_release_step_is_the_removal_s_error(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_OUTPUT, pin_of(3, 6), 1, 0, 0)));
  tgpio_trace[0] = '\0';
  TEST_ASSERT_ERR_HAS(ERR_T_LOW, op_write(10, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_STRING("U3.6 R3.6 ", tgpio_trace);
  TEST_ASSERT_FALSE(exists(10));
  TEST_ASSERT_EQUAL_HEX64(0, locked_of(3));
}

void test_fast_drive_of_a_claimed_output(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_OUTPUT, pin_of(3, 2), 1, 0, 0)));
  TEST_ASSERT_NULL(op_write(10, OWN_TU_OP_FAST));
  TEST_ASSERT_TRUE(tuser_seen[10].fast);
  TEST_ASSERT_EQUAL_PTR(tgpio_fast_low, tuser_seen[10].fast_out.set_low);
  TEST_ASSERT_EQUAL_PTR(tgpio_fast_high, tuser_seen[10].fast_out.set_high);
  TEST_ASSERT_NOT_NULL(tuser_seen[10].fast_out.ctx);
  tgpio_fast_half = true;
  TEST_ASSERT_NULL(op_write(10, OWN_TU_OP_FAST));
  TEST_ASSERT_FALSE(tuser_seen[10].fast);
}

void test_no_fast_drive_without_the_op(void) {
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_OUTPUT, pin_of(4, 2), 1, 0, 0)));
  memset(&tuser_seen[10].fast_out, 0xA5, sizeof tuser_seen[10].fast_out);
  TEST_ASSERT_NULL(op_write(10, OWN_TU_OP_FAST));
  TEST_ASSERT_FALSE(tuser_seen[10].fast);
  TEST_ASSERT_NULL(tuser_seen[10].fast_out.set_low);
  TEST_ASSERT_NULL(tuser_seen[10].fast_out.set_high);
  TEST_ASSERT_NULL(tuser_seen[10].fast_out.ctx);
}
