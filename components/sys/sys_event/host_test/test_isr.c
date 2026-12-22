/**
 * @file test_isr.c
 * @brief Publishing from an ISR (sys_event.md "Flow" 3): always deferred, the uptime stamped and turned into the
 *        board's clock by the lane's task, a drop counted and reported once by the lane's task.
 */
#include "evtest.h"

void setUp(void) {
  ev_setup();
}

void tearDown(void) {
  ev_teardown();
}

/** @brief Publishes TB_EV_COUNT {n} (lane DEVICE) as an ISR does; asserts it returns NULL, as an ISR's always does. */
static void isr_count_tb(uint16_t n) {
  host_isr_set(true);
  err_h e = sys_event_publish(KEY(TB_EV_COUNT), TB_EV_COUNT_FLAGS, &n, sizeof n);
  host_isr_set(false);
  TEST_ASSERT_NULL(e);
}

/** @brief How many TB_EV_COUNT events the DEVICE lane holds: 36 B each (8 B ring header, 4 + 20 + 2, padded). */
#define COUNTS_IN_A_LANE (CONFIG_SYS_EVENT_DEVICE_QUEUE_BYTES / 36)

void test_isr_publish_runs_no_listener_in_the_isr_and_all_of_them_in_the_lanes_task(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_QUEUED_DEVICE);

  isr_count_tb(3);
  TEST_ASSERT_EQUAL_UINT32(0, s_logged);
  host_idle();

  TEST_ASSERT_EQUAL_STRING("AB", s_order); /* the inline listener first, as from a task */
  TEST_ASSERT_EQUAL_PTR(sys_event_task_DEVICE, s_log[0].task);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_DEVICE, s_log[1].task);
  TEST_ASSERT_EQUAL_UINT16(3, count_of(0));
  TEST_ASSERT_EQUAL_HEX16(TB_EV_COUNT_FLAGS, s_log[0].flags);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_isr_publish_is_stamped_with_the_clock_at_the_isr_not_when_its_task_runs(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  host_ticks_pass(40);

  isr_count_tb(1);
  host_ticks_pass(30); /* the lane's task runs late */
  host_idle();

  TEST_ASSERT_EQUAL_UINT64(CLOCK_MS + 40, s_log[0].t_ms);
}

void test_isr_publish_with_no_listener_at_all_is_still_taken_by_its_lane(void) {
  isr_count_tb(1); /* queued: the ISR does not look for listeners */
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);

  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, deliveries_of('A')); /* subscribed before the lane's task ran it */
}

void test_isr_drops_into_a_full_lane_are_reported_once_with_their_count_by_the_lanes_task(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_DEVICE);
  const uint16_t sent = COUNTS_IN_A_LANE + 5;
  for (uint16_t n = 0; n < sent; n++) {
    isr_count_tb(n);
  }
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count()); /* an ISR reports nothing */

  host_idle();

  const uint32_t taken = deliveries_of('A');
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(COUNTS_IN_A_LANE - 1, taken);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(COUNTS_IN_A_LANE, taken);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_EVENT_QUEUE_FULL, err_tag(host_report(0)));
  TEST_ASSERT_EQUAL_UINT32(sent - taken, HOST_REPORT_DATA(0, ERR_EVENT_QUEUE_FULL)->dropped);
  /* Which ones is not known. */
  TEST_ASSERT_EQUAL_HEX16(SYS_EVENT_ANY_SOURCE, HOST_REPORT_DATA(0, ERR_EVENT_QUEUE_FULL)->source);
  TEST_ASSERT_EQUAL_HEX32(SYS_EVENT_ANY_TAG, HOST_REPORT_DATA(0, ERR_EVENT_QUEUE_FULL)->event);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_DEVICE, host_report_task(0));
  for (uint32_t i = 0; i < taken; i++) {
    TEST_ASSERT_EQUAL_UINT16(i, count_of(i)); /* the first ones, in order */
  }
}

void test_isr_drops_reported_once_are_not_reported_again(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_DEVICE);
  for (uint16_t n = 0; n < COUNTS_IN_A_LANE + 2; n++) {
    isr_count_tb(n);
  }
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  log_clear();

  isr_count_tb(1000);
  isr_count_tb(1001);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(2, deliveries_of('A'));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
}

void test_isr_drops_of_one_lane_are_reported_by_that_lane_only(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  for (uint16_t n = 0; n < COUNTS_IN_A_LANE + 2; n++) {
    isr_count_tb(n);
  }
  uint16_t one = 1;
  host_isr_set(true);
  TEST_ASSERT_NULL(sys_event_publish(KEY(TA_EV_COUNT), TA_EV_COUNT_FLAGS, &one, sizeof one));
  host_isr_set(false);

  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, deliveries_of('A'));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_PTR(sys_event_task_DEVICE, host_report_task(0));
}

void test_isr_publish_refused_is_counted_as_a_drop_of_its_lane(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_DEVICE);
  uint8_t big[SYS_EVENT_DATA_MAX + 1] = {0};
  host_isr_set(true);
  TEST_ASSERT_NULL(sys_event_publish(KEY(TB_EV_PING), TB_EV_PING_FLAGS, big, sizeof big)); /* too long */
  TEST_ASSERT_NULL(sys_event_publish(KEY(TB_EV_PING), TB_EV_PING_FLAGS, NULL, 1));         /* no data */
  host_isr_set(false);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());

  isr_count_tb(1); /* the lane's task reports when it runs */
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, deliveries_of('A'));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_UINT32(2, HOST_REPORT_DATA(0, ERR_EVENT_QUEUE_FULL)->dropped);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_DEVICE, host_report_task(0));
}

void test_isr_publish_of_the_lane_after_the_last_is_counted_as_a_drop_of_the_first_lane(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  host_isr_set(true);
  TEST_ASSERT_NULL(sys_event_publish(KEY(TA_EV_PING), SYS_EVENT_FLAG_LANE(SYS_EVENT_LANE_COUNT), NULL, 0));
  host_isr_set(false);
  uint16_t one = 1;
  host_isr_set(true);
  TEST_ASSERT_NULL(sys_event_publish(KEY(TA_EV_COUNT), TA_EV_COUNT_FLAGS, &one, sizeof one));
  host_isr_set(false);

  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, deliveries_of('A'));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_UINT32(1, HOST_REPORT_DATA(0, ERR_EVENT_QUEUE_FULL)->dropped);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_SYS, host_report_task(0));
}

void test_isr_publish_of_an_unknown_lane_is_counted_as_a_drop_of_the_first_lane(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  host_isr_set(true);
  TEST_ASSERT_NULL(sys_event_publish(KEY(TA_EV_PING), SYS_EVENT_FLAG_LANE(15), NULL, 0));
  host_isr_set(false);
  uint16_t one = 1;
  host_isr_set(true);
  TEST_ASSERT_NULL(sys_event_publish(KEY(TA_EV_COUNT), TA_EV_COUNT_FLAGS, &one, sizeof one));
  host_isr_set(false);

  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, deliveries_of('A'));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_UINT32(1, HOST_REPORT_DATA(0, ERR_EVENT_QUEUE_FULL)->dropped);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_SYS, host_report_task(0));
}
