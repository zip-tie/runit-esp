/**
 * @file test_subscribe.c
 * @brief sys_device_event_subscribe(_op): what it refuses (an ID past the board, an ID that never had a device, an op
 *        that is neither the device's own nor ON_EVENT), what it accepts (a removed device's ID too, which then
 *        reaches no one), the filter it keeps, the handle it gives and a subscription from inside create().
 */
#include "host_err.h"
#include "evctest.h"

void setUp(void) {
  evc_setup();
}

void tearDown(void) {
  evc_teardown();
}

void test_refuses_an_id_past_the_board(void) {
  mk(5);
  uint16_t h = 0xBEEF;
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_event_subscribe_op(key_of(TEV_EV_HIT, 9), SYS_DEVICE_COUNT,
                                                                CONTRACT_EVENT_OP_ON_EVENT, &h));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_event_subscribe(key_of(TEV_EV_HIT, 9), SYS_DEVICE_ID_NONE, &h));
  TEST_ASSERT_EQUAL_HEX16(0xBEEF, h);
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(0, tl_seen[5].hits);
}

void test_refuses_a_device_that_is_not_there(void) {
  uint16_t h = 0;
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_event_subscribe(key_of(TEV_EV_HIT, 9), 7, &h));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_event_subscribe_op(key_of(TEV_EV_HIT, 9), 7, OWN_TL_OP_EV, &h));
  TEST_ASSERT_EQUAL_UINT32(0, s_nsubs);
}

void test_a_removed_device_s_subscription_reaches_no_one(void) {
  mk(7);
  TEST_ASSERT_NULL(op_write(7, CONTRACT_SYS_DEVICE_OP_REMOVE));
  (void)sub_op(key_of(TEV_EV_HIT, 9), 7, CONTRACT_EVENT_OP_ON_EVENT);  // the removed device's generation
  hit(9, 0, 1, 2, 3);
  mk(7);
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(0, tl_seen[7].hits);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_refuses_an_op_of_another_contract(void) {
  mk(5);
  const uint16_t bad[] = {
      SYS_DEVICE_OP(MODULE_ID_EVENT, 0x01),          // EVENT, but not ON_EVENT
      SYS_DEVICE_OP(MODULE_ID_EVENT + 1u, 0x00),     // ON_EVENT's number in the next contract
      SYS_DEVICE_OP(MODULE_ID_SYS_DEVICE, 0x00),     // the registry
      SYS_DEVICE_OP(SYS_DEVICE_CONTRACT_OWN - 1u, 0x00),
      SYS_DEVICE_OP(0x00, 0x00),
  };
  for (uint32_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    uint16_t h = 0;
    TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_event_subscribe_op(key_of(TEV_EV_HIT, 9), 5, bad[i], &h));
  }
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(0, tl_seen[5].hits);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_accepts_own_ops_and_on_event(void) {
  mk(5);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 5, CONTRACT_EVENT_OP_ON_EVENT);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 5, OWN_TL_OP_EV);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 5, SYS_DEVICE_OWN_OP(0xFFu));
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(2, tl_seen[5].hits);  // the third op is not in the table: a reported failure
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_UNKNOWN_OP, err_root_tag(host_report(0)));
}

void test_subscribe_is_on_event(void) {
  mk(5);
  uint16_t h = 0;
  TEST_ASSERT_NULL(sys_device_event_subscribe(key_of(TEV_EV_HIT, 9), 5, &h));
  keep(h);
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(1, tl_seen[5].hits);
  TEST_ASSERT_EQUAL_CHAR('O', tl_seen[5].what);
}

void test_the_handle_ends_it(void) {
  mk(5);
  const uint16_t h = sub_op(key_of(TEV_EV_HIT, 9), 5, CONTRACT_EVENT_OP_ON_EVENT);
  const uint16_t other = sub_op(key_of(TEV_EV_HIT, 9), 5, OWN_TL_OP_EV);
  TEST_ASSERT_NOT_EQUAL(h, other);
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(2, tl_seen[5].hits);
  unsub(h);
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(3, tl_seen[5].hits);
  TEST_ASSERT_EQUAL_CHAR('V', tl_seen[5].what);
  unsub(other);
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(3, tl_seen[5].hits);
}

void test_keeps_the_filter(void) {
  mk(5);
  (void)sub_op((sys_event_key_t){.tag = TEV_EV_HIT, .source = 9, .channel = 2}, 5, CONTRACT_EVENT_OP_ON_EVENT);
  hit(8, 2, 1, 2, 3);
  hit(9, 1, 1, 2, 3);
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TEV_EV_TICK, 9, 2, .n = 1));
  TEST_ASSERT_EQUAL_UINT32(0, tl_seen[5].hits);
  hit(9, 2, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(1, tl_seen[5].hits);
}

void test_subscribes_from_inside_create(void) {
  TEST_ASSERT_NULL(create_listener(12, 1));
  TEST_ASSERT_NULL(tl_create_err[12]);
  hit(30, 4, 7, 8, 9);
  TEST_ASSERT_EQUAL_UINT32(1, tl_seen[12].hits);
  TEST_ASSERT_EQUAL_CHAR('O', tl_seen[12].what);
  TEST_ASSERT_EQUAL_UINT16(30, tl_seen[12].key.source);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}
