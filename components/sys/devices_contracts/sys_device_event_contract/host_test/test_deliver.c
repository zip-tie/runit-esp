/**
 * @file test_deliver.c
 * @brief What a subscription delivers: the event and its payload to the device's op, at once on the publisher's task;
 *        ON_EVENT while the device is suspended; a failed delivery reported; nothing for a device that went away or a
 *        new one under the same ID; ON_EVENT's check of the payload's size.
 */
#include "evctest.h"

void setUp(void) {
  evc_setup();
}

void tearDown(void) {
  evc_teardown();
}

void test_delivers_the_event_and_its_payload(void) {
  mk(5);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 5, CONTRACT_EVENT_OP_ON_EVENT);
  hit(9, 3, 0x11, 0x22, 0x33);
  const tl_seen_t* s = &tl_seen[5];
  TEST_ASSERT_EQUAL_UINT32(1, s->hits);  // before publish returned, no task ran
  TEST_ASSERT_EQUAL_CHAR('O', s->what);
  TEST_ASSERT_EQUAL_UINT8(5, s->self);
  TEST_ASSERT_FALSE(s->suspended);
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), s->task);
  TEST_ASSERT_EQUAL_HEX32(TEV_EV_HIT, s->key.tag);
  TEST_ASSERT_EQUAL_UINT16(9, s->key.source);
  TEST_ASSERT_EQUAL_UINT16(3, s->key.channel);
  TEST_ASSERT_EQUAL_UINT16(3, s->len);
  const uint8_t want[8] = {0x11, 0x22, 0x33};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s->data, 8);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_delivers_to_an_own_op_of_a_high_id(void) {
  mk(SYS_DEVICE_COUNT - 1u);
  (void)sub_op(key_of(TEV_EV_TICK, SYS_EVENT_ANY_SOURCE), SYS_DEVICE_COUNT - 1u, OWN_TL_OP_EV);
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TEV_EV_TICK, 0x1234, 0, .n = 0x5A));
  const tl_seen_t* s = &tl_seen[SYS_DEVICE_COUNT - 1u];
  TEST_ASSERT_EQUAL_UINT32(1, s->hits);
  TEST_ASSERT_EQUAL_CHAR('V', s->what);
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_COUNT - 1u, s->self);
  TEST_ASSERT_EQUAL_UINT16(0x1234, s->key.source);
  TEST_ASSERT_EQUAL_UINT16(1, s->len);
  TEST_ASSERT_EQUAL_HEX8(0x5A, s->data[0]);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_each_subscription_reaches_its_own_device(void) {
  mk(5);
  mk(6);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 5, CONTRACT_EVENT_OP_ON_EVENT);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 6, OWN_TL_OP_QUIET);
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(1, tl_seen[5].hits);
  TEST_ASSERT_EQUAL_CHAR('O', tl_seen[5].what);
  TEST_ASSERT_EQUAL_UINT8(5, tl_seen[5].self);
  TEST_ASSERT_EQUAL_UINT32(1, tl_seen[6].hits);
  TEST_ASSERT_EQUAL_CHAR('Q', tl_seen[6].what);
  TEST_ASSERT_EQUAL_UINT8(6, tl_seen[6].self);
}

void test_on_event_reaches_a_suspended_device(void) {
  mk(5);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 5, CONTRACT_EVENT_OP_ON_EVENT);
  TEST_ASSERT_NULL(op_write(5, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(1, tl_seen[5].hits);
  TEST_ASSERT_TRUE(tl_seen[5].suspended);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
  TEST_ASSERT_NULL(op_write(5, CONTRACT_SYS_DEVICE_OP_RESUME));
}

void test_a_failed_delivery_is_reported(void) {
  mk(6);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 6, OWN_TL_OP_QUIET);
  TEST_ASSERT_NULL(op_write(6, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(0, tl_seen[6].hits);
  assert_delivery_failed(9, 6, ERR_DEV_SUSPENDED);
  TEST_ASSERT_NULL(op_write(6, CONTRACT_SYS_DEVICE_OP_RESUME));
}

void test_an_op_without_a_tail_fails_the_size_check(void) {
  mk(6);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 6, OWN_TL_OP_PLAIN);
  hit(9, 0, 1, 2, 3);
  assert_delivery_failed(9, 6, ERR_CMD_BAD_LEN);
}

void test_skips_a_removed_device(void) {
  mk(5);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 5, CONTRACT_EVENT_OP_ON_EVENT);
  TEST_ASSERT_NULL(op_write(5, CONTRACT_SYS_DEVICE_OP_REMOVE));
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(0, tl_seen[5].hits);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_never_reaches_a_new_device_under_the_same_id(void) {
  mk(5);
  (void)sub_op(key_of(TEV_EV_HIT, 9), 5, CONTRACT_EVENT_OP_ON_EVENT);
  const uint8_t gen = sys_device_gen(5);
  TEST_ASSERT_NULL(op_write(5, CONTRACT_SYS_DEVICE_OP_REMOVE));
  mk(5);
  TEST_ASSERT_NOT_EQUAL(gen, sys_device_gen(5));
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(0, tl_seen[5].hits);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
  (void)sub_op(key_of(TEV_EV_HIT, 9), 5, CONTRACT_EVENT_OP_ON_EVENT);
  hit(9, 0, 1, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(1, tl_seen[5].hits);
}

/** @brief A write of ON_EVENT with an event header whose len says `len` and a tail of `tail` bytes. */
static err_h on_event_w(uint8_t id, uint16_t len, uint32_t tail) {
  uint8_t frame[sizeof(sys_event_t) + 8] = {0};
  sys_event_t* e = (sys_event_t*)frame;
  e->key = (sys_event_key_t){.tag = TEV_EV_HIT, .source = 1, .channel = 0};
  e->len = len;
  return sys_device_write(id, CONTRACT_EVENT_OP_ON_EVENT, frame, (uint32_t)sizeof(sys_event_t) + tail);
}

/** @brief Asserts `e` is ON_EVENT's ERR_CMD_BAD_LEN{got, need} on device `id`, and frees it. */
static void assert_bad_len(err_h e, uint8_t id, uint16_t got, uint16_t need) {
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_ID, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(id, ERR_DATA(e, ERR_DEV_ID)->id);
  const err_h in_op = err_cause(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_OP, err_tag(in_op));
  TEST_ASSERT_EQUAL_HEX16(CONTRACT_EVENT_OP_ON_EVENT, ERR_DATA(in_op, ERR_DEV_OP)->op);
  const err_h cause = err_cause(in_op);
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT16(got, ERR_DATA(cause, ERR_CMD_BAD_LEN)->got);
  TEST_ASSERT_EQUAL_UINT16(need, ERR_DATA(cause, ERR_CMD_BAD_LEN)->need);
  err_free(e);
}

void test_on_event_checks_the_payload_size(void) {
  mk(5);
  assert_bad_len(on_event_w(5, 3, 2), 5, sizeof(sys_event_t) + 2u, sizeof(sys_event_t) + 3u);
  assert_bad_len(on_event_w(5, 1, 2), 5, sizeof(sys_event_t) + 2u, sizeof(sys_event_t) + 1u);
  TEST_ASSERT_EQUAL_UINT32(0, tl_seen[5].hits);
  TEST_ASSERT_NULL(on_event_w(5, 2, 2));
  TEST_ASSERT_NULL(on_event_w(5, 0, 0));
  TEST_ASSERT_EQUAL_UINT32(2, tl_seen[5].hits);
  TEST_ASSERT_EQUAL_UINT16(0, tl_seen[5].len);
}
