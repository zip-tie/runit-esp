/**
 * @file test_publish.c
 * @brief Publishing from a task (sys_event.md "Flow" 1, 2 and 5): the inline listeners in the publisher's task before
 *        publish returns, the queued ones in their lane's task, a deferred publish, what a publish is refused for, a
 *        listener's failure, a full lane, and the lanes' order.
 */
#include "host_err.h"
#include "evtest.h"

void setUp(void) {
  ev_setup();
}

void tearDown(void) {
  ev_teardown();
}

/** @brief Publishes TA_EV_COUNT {n} from source 5, channel 2, with `extra` flags (0 or SYS_EVENT_DEFER). */
static err_h count_ta(uint16_t n, uint16_t extra) {
  return sys_event_publish(KEY(TA_EV_COUNT), (uint16_t)(TA_EV_COUNT_FLAGS | extra), &n, sizeof n);
}

/** @brief The same on lane DEVICE (TB_EV_COUNT). */
static err_h count_tb(uint16_t n) {
  return sys_event_publish(KEY(TB_EV_COUNT), TB_EV_COUNT_FLAGS, &n, sizeof n);
}

/**
 * @brief How many TA_EV_COUNT events the SYS lane takes before it is full: an item is the ring's 8 B header, then 4 B
 *        of the item's own, the event's 20 B and its 2 B payload, padded to 4 B (Kconfig.runit): 36 B.
 */
#define COUNTS_IN_A_LANE (CONFIG_SYS_EVENT_SYS_QUEUE_BYTES / 36)

/** @brief Publishes counts 0, 1, ... into the SYS lane until one is refused; returns how many went in. */
static uint16_t fill_sys_lane(void) {
  uint16_t n = 0;
  for (;;) {
    err_h e = count_ta(n, 0);
    if (e != NULL) {
      TEST_ASSERT_EQUAL_HEX32(ERR_EVENT_QUEUE_FULL, err_tag(e));
      TEST_ASSERT_EQUAL_UINT16(5, ERR_DATA(e, ERR_EVENT_QUEUE_FULL)->source);
      TEST_ASSERT_EQUAL_HEX32(TA_EV_COUNT, ERR_DATA(e, ERR_EVENT_QUEUE_FULL)->event);
      TEST_ASSERT_EQUAL_UINT32(1, ERR_DATA(e, ERR_EVENT_QUEUE_FULL)->dropped);
      err_free(e);
      return n;
    }
    n++;
    TEST_ASSERT_LESS_OR_EQUAL_UINT16(COUNTS_IN_A_LANE, n);
  }
}

/* ---- inline listeners ------------------------------------------------------------------------------------------- */

void test_publish_runs_an_inline_listener_in_the_publishers_task_before_it_returns(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  const uint16_t mA = 0x0BB8;

  TEST_ASSERT_NULL(sys_event_publish((sys_event_key_t){.tag = TA_EV_ALARM, .source = 0x1234, .channel = 0x0056},
                                     TA_EV_ALARM_FLAGS, &mA, sizeof mA));

  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), s_log[0].task);
  TEST_ASSERT_TRUE(s_log[0].aligned);
  TEST_ASSERT_EQUAL_HEX32(TA_EV_ALARM, s_log[0].key.tag);
  TEST_ASSERT_EQUAL_HEX16(0x1234, s_log[0].key.source);
  TEST_ASSERT_EQUAL_HEX16(0x0056, s_log[0].key.channel);
  TEST_ASSERT_EQUAL_UINT64(CLOCK_MS, s_log[0].t_ms); /* the board's clock, not the uptime */
  TEST_ASSERT_EQUAL_HEX16(SYS_EVENT_NOTIFY, s_log[0].flags);
  TEST_ASSERT_EQUAL_UINT16(2, s_log[0].len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(&mA, s_log[0].data, 2);
}

void test_publish_stamps_the_clock_of_the_moment(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  host_ticks_pass(250);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_PING, 5, 2));

  TEST_ASSERT_EQUAL_UINT64(CLOCK_MS + 250, s_log[0].t_ms);
}

void test_publish_runs_the_inline_listeners_in_the_order_they_subscribed(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_INLINE);
  sub(ANY_KEY, &s_c, SYS_EVENT_RUN_INLINE);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_PING, 5, 2));

  TEST_ASSERT_EQUAL_STRING("ABC", s_order);
}

void test_publish_runs_the_first_listener_before_the_ones_subscribed_earlier(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_INLINE);
  sub(ANY_KEY, &s_c, SYS_EVENT_RUN_FIRST);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_PING, 5, 2));

  TEST_ASSERT_EQUAL_STRING("CAB", s_order);
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), s_log[0].task); /* the first is an inline listener */
}

void test_publish_runs_only_the_listeners_whose_filter_passes(void) {
  sub((sys_event_key_t){.tag = TA_EV_PING, .source = 5, .channel = SYS_EVENT_ANY_CHANNEL}, &s_a, SYS_EVENT_RUN_INLINE);
  sub((sys_event_key_t){.tag = TA_EV_PING, .source = 6, .channel = SYS_EVENT_ANY_CHANNEL}, &s_b, SYS_EVENT_RUN_INLINE);
  sub((sys_event_key_t){.tag = TA_EV_ALARM, .source = 5, .channel = 2}, &s_c, SYS_EVENT_RUN_QUEUED_SYS);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_PING, 5, 2));
  host_idle();

  TEST_ASSERT_EQUAL_STRING("A", s_order);
}

/* ---- queued listeners ------------------------------------------------------------------------------------------- */

void test_publish_runs_a_queued_listener_later_in_its_lanes_task(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_INLINE);

  TEST_ASSERT_NULL(count_ta(7, 0));
  TEST_ASSERT_EQUAL_STRING("B", s_order); /* not yet: the lane's task has not run */
  host_idle();

  TEST_ASSERT_EQUAL_STRING("BA", s_order);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_SYS, s_log[1].task);
  TEST_ASSERT_TRUE(s_log[1].aligned);
  TEST_ASSERT_EQUAL_HEX32(TA_EV_COUNT, s_log[1].key.tag);
  TEST_ASSERT_EQUAL_UINT64(CLOCK_MS, s_log[1].t_ms); /* stamped when published */
  TEST_ASSERT_EQUAL_UINT16(7, count_of(1));
}

void test_publish_of_a_device_event_goes_to_the_device_lanes_task_only(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_QUEUED_DEVICE);

  TEST_ASSERT_NULL(count_tb(3));
  host_idle();

  TEST_ASSERT_EQUAL_STRING("B", s_order);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_DEVICE, s_log[0].task);
  TEST_ASSERT_EQUAL_HEX16(SYS_EVENT_NOTIFY | SYS_EVENT_FLAG_LANE(SYS_EVENT_LANE_DEVICE), s_log[0].flags);
}

void test_publish_of_an_event_goes_by_the_lane_in_its_flags_not_by_its_module(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_QUEUED_DEVICE);

  /* An event of another board, passed on: a SYS module's tag, in the lane that board gave it. */
  TEST_ASSERT_NULL(sys_event_publish(KEY(TA_EV_PING), SYS_EVENT_FLAG_LANE(SYS_EVENT_LANE_DEVICE), NULL, 0));
  host_idle();

  TEST_ASSERT_EQUAL_STRING("B", s_order);
}

void test_publish_queues_one_copy_for_all_the_queued_listeners_of_a_lane(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_QUEUED_SYS);

  TEST_ASSERT_NULL(count_ta(1, 0));
  host_idle();

  TEST_ASSERT_EQUAL_STRING("AB", s_order); /* each once, in table order */
}

void test_publish_keeps_the_order_of_a_lanes_events(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  for (uint16_t n = 0; n < 5; n++) {
    TEST_ASSERT_NULL(count_ta(n, 0));
  }

  host_idle();

  TEST_ASSERT_EQUAL_UINT32(5, s_logged);
  for (uint32_t i = 0; i < 5; i++) {
    TEST_ASSERT_EQUAL_UINT16(i, count_of(i));
  }
}

void test_publish_runs_the_system_lane_before_the_device_lane(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_QUEUED_DEVICE);
  TEST_ASSERT_NULL(count_tb(1)); /* the device's first */
  TEST_ASSERT_NULL(count_ta(2, 0));

  host_idle();

  TEST_ASSERT_EQUAL_STRING("AB", s_order); /* the system lane's task has the higher priority */
}

void test_publish_without_a_queued_listener_queues_nothing(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_QUEUED_DEVICE); /* another lane's */

  for (uint16_t n = 0; n < 3 * COUNTS_IN_A_LANE; n++) { /* far more than the lane holds */
    TEST_ASSERT_NULL(count_ta(n, 0));
  }

  TEST_ASSERT_EQUAL_UINT32(3 * COUNTS_IN_A_LANE, deliveries_of('A'));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, deliveries_of('B'));
}

/* ---- a deferred publish ----------------------------------------------------------------------------------------- */

void test_publish_deferred_runs_the_inline_listeners_in_the_lanes_task_then_the_queued_ones(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_INLINE);

  TEST_ASSERT_NULL(count_ta(4, SYS_EVENT_DEFER));
  TEST_ASSERT_EQUAL_UINT32(0, s_logged);
  host_idle();

  TEST_ASSERT_EQUAL_STRING("BA", s_order);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_SYS, s_log[0].task);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_SYS, s_log[1].task);
  TEST_ASSERT_EQUAL_HEX16(0x0000, s_log[0].flags); /* DEFER is how it went, never in the event */
  TEST_ASSERT_EQUAL_UINT16(4, count_of(0));
}

void test_publish_deferred_of_the_macro_defers(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH_DEFER(TB_EV_COUNT, 5, 2, .n = 9));
  TEST_ASSERT_EQUAL_UINT32(0, s_logged);
  host_idle();

  TEST_ASSERT_EQUAL_PTR(sys_event_task_DEVICE, s_log[0].task);
  TEST_ASSERT_EQUAL_UINT16(9, count_of(0));
}

/* ---- refusals --------------------------------------------------------------------------------------------------- */

void test_publish_of_the_largest_payload_carries_all_of_it(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  uint8_t big[SYS_EVENT_DATA_MAX];
  for (uint32_t i = 0; i < sizeof big; i++) {
    big[i] = (uint8_t)(0xA0u + i);
  }

  TEST_ASSERT_NULL(sys_event_publish(KEY(TA_EV_BIG), TA_EV_BIG_FLAGS, big, sizeof big));
  host_idle();

  TEST_ASSERT_EQUAL_UINT16(SYS_EVENT_DATA_MAX, s_log[0].len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(big, s_log[0].data, SYS_EVENT_DATA_MAX);
}

void test_publish_of_a_payload_too_long_or_missing_or_an_unknown_lane_is_bad_arg_and_runs_no_one(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_QUEUED_SYS);
  uint8_t big[SYS_EVENT_DATA_MAX + 1] = {0};

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_event_publish(KEY(TA_EV_BIG), 0, big, sizeof big));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_event_publish(KEY(TA_EV_PING), 0, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG,
                     sys_event_publish(KEY(TA_EV_PING), SYS_EVENT_FLAG_LANE(SYS_EVENT_LANE_COUNT), NULL, 0));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG,
                     sys_event_publish(KEY(TA_EV_PING), SYS_EVENT_DEFER | SYS_EVENT_FLAG_LANE(15), NULL, 0));

  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_logged);
}

void test_publish_of_a_one_byte_payload_carries_it(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  const uint8_t one = 0x5C;

  TEST_ASSERT_NULL(sys_event_publish(KEY(TA_EV_BIG), TA_EV_BIG_FLAGS, &one, 1));
  host_idle();

  TEST_ASSERT_EQUAL_UINT16(1, s_log[0].len);
  TEST_ASSERT_EQUAL_HEX8(0x5C, s_log[0].data[0]);
}

void test_publish_of_no_payload_needs_no_data(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);

  TEST_ASSERT_NULL(sys_event_publish(KEY(TA_EV_PING), TA_EV_PING_FLAGS, NULL, 0));

  TEST_ASSERT_EQUAL_UINT16(0, s_log[0].len);
}

/* ---- a listener's failure --------------------------------------------------------------------------------------- */

void test_publish_reports_an_inline_listeners_failure_and_runs_the_next_one(void) {
  s_a.fail = true;
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_INLINE);

  TEST_ASSERT_NULL(sys_event_publish((sys_event_key_t){.tag = TA_EV_PING, .source = 0x0203, .channel = 0x0405},
                                     TA_EV_PING_FLAGS, NULL, 0));

  TEST_ASSERT_EQUAL_STRING("AB", s_order);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_EVENT_DELIVERY, err_tag(host_report(0)));
  TEST_ASSERT_EQUAL_HEX16(0x0203, HOST_REPORT_DATA(0, ERR_EVENT_DELIVERY)->source);
  TEST_ASSERT_EQUAL_HEX32(TA_EV_PING, HOST_REPORT_DATA(0, ERR_EVENT_DELIVERY)->event);
  TEST_ASSERT_EQUAL_HEX16(0x0405, HOST_REPORT_DATA(0, ERR_EVENT_DELIVERY)->channel);
  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_tag(err_cause(host_report(0)))); /* the listener's own error, under it */
  TEST_ASSERT_EQUAL_CHAR('A', HOST_REPORT_DATA(0, ERR_T_LOW)->a);
}

void test_publish_reports_a_queued_listeners_failure_from_its_lanes_task(void) {
  s_a.fail = true;
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_DEVICE);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_QUEUED_DEVICE);

  TEST_ASSERT_NULL(count_tb(1));
  host_idle();

  TEST_ASSERT_EQUAL_STRING("AB", s_order);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_EVENT_DELIVERY, err_tag(host_report(0)));
  TEST_ASSERT_EQUAL_HEX32(TB_EV_COUNT, HOST_REPORT_DATA(0, ERR_EVENT_DELIVERY)->event);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_DEVICE, host_report_task(0));
}

/* ---- a full lane ------------------------------------------------------------------------------------------------ */

void test_publish_into_a_full_lane_is_queue_full_and_the_other_lane_goes_on(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_QUEUED_DEVICE);

  const uint16_t in = fill_sys_lane();

  /* All of it, or one less when the ring's free room is split at its end (where earlier tests left it). */
  TEST_ASSERT_GREATER_OR_EQUAL_UINT16(COUNTS_IN_A_LANE - 1, in);
  TEST_ASSERT_NULL(count_tb(100));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(in, deliveries_of('A'));
  TEST_ASSERT_EQUAL_UINT32(1, deliveries_of('B'));
  for (uint32_t i = 0; i < in; i++) { /* the ones taken, in order, and none of the refused */
    TEST_ASSERT_EQUAL_UINT16(i, count_of(i));
  }
}

void test_publish_into_a_lane_its_task_emptied_is_taken_again(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  const uint16_t first = fill_sys_lane();
  host_idle();
  log_clear();

  const uint16_t again = fill_sys_lane();

  TEST_ASSERT_GREATER_OR_EQUAL_UINT16(COUNTS_IN_A_LANE - 1, again); /* all the room is back */
  TEST_ASSERT_GREATER_OR_EQUAL_UINT16(COUNTS_IN_A_LANE - 1, first);
}

void test_publish_into_a_full_lane_still_runs_the_inline_listeners(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  (void)fill_sys_lane();
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_INLINE);

  TEST_ASSERT_ERR_IS(ERR_EVENT_QUEUE_FULL, count_ta(999, 0));

  TEST_ASSERT_EQUAL_STRING("B", s_order);
}
