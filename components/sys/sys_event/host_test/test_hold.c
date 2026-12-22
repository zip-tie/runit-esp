/**
 * @file test_hold.c
 * @brief Holding (sys_event.md "Flow" 4): a task's publishes kept until the outermost hold is released, then delivered
 *        in order as a publish would have; an event the hold has no room for deferred, never dropped; a hold per task.
 */
#include "evtest.h"

void setUp(void) {
  ev_setup();
}

void tearDown(void) {
  ev_teardown();
}

/** @brief Publishes TA_EV_COUNT {n} (lane SYS) with `extra` flags. */
static err_h count_ta(uint16_t n, uint16_t extra) {
  return sys_event_publish(KEY(TA_EV_COUNT), (uint16_t)(TA_EV_COUNT_FLAGS | extra), &n, sizeof n);
}

/** @brief The room one held TA_EV_COUNT takes: its size word, then 20 + 2 B padded to 4 (sys_event.h). */
#define HELD_COUNT_BYTES (4u + 24u)

void test_hold_keeps_the_publishes_until_the_release_delivers_them_in_order(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_QUEUED_SYS);
  uint32_t buf[32];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, sizeof buf);
  TEST_ASSERT_NULL(count_ta(1, 0));
  TEST_ASSERT_NULL(count_ta(2, 0));
  host_ticks_pass(20);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_logged);

  sys_event_release(&hold);

  TEST_ASSERT_EQUAL_STRING("AA", s_order); /* the inline ones here, in the releasing task */
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), s_log[0].task);
  TEST_ASSERT_EQUAL_UINT16(1, count_of(0));
  TEST_ASSERT_EQUAL_UINT16(2, count_of(1));
  TEST_ASSERT_EQUAL_UINT64(CLOCK_MS, s_log[0].t_ms); /* stamped when published, not when let go */
  host_idle();
  TEST_ASSERT_EQUAL_STRING("AABB", s_order);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_SYS, s_log[2].task);
  TEST_ASSERT_EQUAL_UINT16(1, count_of(2));
  TEST_ASSERT_EQUAL_UINT16(2, count_of(3));
}

void test_hold_inside_another_keeps_nothing_and_its_release_lets_nothing_go(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  uint32_t outer_buf[16], inner_buf[16];
  sys_event_hold_t outer, inner;
  sys_event_hold(&outer, outer_buf, sizeof outer_buf);
  sys_event_hold(&inner, inner_buf, sizeof inner_buf);
  TEST_ASSERT_NULL(count_ta(1, 0));

  sys_event_release(&inner);
  TEST_ASSERT_EQUAL_UINT32(0, s_logged);
  TEST_ASSERT_NULL(count_ta(2, 0)); /* still held: by the outer one */
  sys_event_release(&outer);

  TEST_ASSERT_EQUAL_UINT32(2, s_logged);
  TEST_ASSERT_EQUAL_UINT16(1, count_of(0));
  TEST_ASSERT_EQUAL_UINT16(2, count_of(1));
}

void test_hold_released_twice_lets_nothing_go_the_second_time(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  uint32_t buf[16];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, sizeof buf);
  TEST_ASSERT_NULL(count_ta(1, 0));
  sys_event_release(&hold);

  sys_event_release(&hold);

  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
  TEST_ASSERT_NULL(count_ta(2, 0)); /* and the task holds nothing any more */
  TEST_ASSERT_EQUAL_UINT32(2, s_logged);
}

void test_hold_of_an_event_its_room_cannot_take_defers_it_to_the_lane(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  uint32_t buf[(2 * HELD_COUNT_BYTES) / 4];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, HELD_COUNT_BYTES * 2 - 1); /* room for one only */
  TEST_ASSERT_NULL(count_ta(1, 0));
  TEST_ASSERT_NULL(count_ta(2, 0));

  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_logged); /* the one with no room: never dropped, all of it in the lane's task */
  TEST_ASSERT_EQUAL_UINT16(2, count_of(0));
  TEST_ASSERT_EQUAL_PTR(sys_event_task_SYS, s_log[0].task);
  sys_event_release(&hold);

  TEST_ASSERT_EQUAL_UINT32(2, s_logged);
  TEST_ASSERT_EQUAL_UINT16(1, count_of(1));
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), s_log[1].task);
}

void test_hold_of_exactly_an_events_room_keeps_it(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  uint32_t buf[HELD_COUNT_BYTES / 4];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, HELD_COUNT_BYTES);
  TEST_ASSERT_NULL(count_ta(7, 0));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_logged);

  sys_event_release(&hold);

  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
  TEST_ASSERT_EQUAL_UINT16(7, count_of(0));
}

void test_hold_of_one_byte_less_than_an_events_room_defers_it(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  uint32_t buf[HELD_COUNT_BYTES / 4];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, HELD_COUNT_BYTES - 1);
  TEST_ASSERT_NULL(count_ta(7, 0));

  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_SYS, s_log[0].task);
  sys_event_release(&hold);
  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
}

void test_hold_keeps_a_payload_whole_and_the_event_after_it_aligned(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  uint8_t odd[SYS_EVENT_DATA_MAX - 1]; /* 20 + this is no multiple of 4: the next event lies after padding */
  for (uint32_t i = 0; i < sizeof odd; i++) {
    odd[i] = (uint8_t)(0x30u + i);
  }
  uint32_t buf[(4 + sizeof(sys_event_t) + SYS_EVENT_DATA_MAX) / 4 + HELD_COUNT_BYTES / 4];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, sizeof buf);
  TEST_ASSERT_NULL(sys_event_publish(KEY(TA_EV_BIG), TA_EV_BIG_FLAGS, odd, sizeof odd));
  TEST_ASSERT_NULL(count_ta(5, 0));

  sys_event_release(&hold);

  TEST_ASSERT_EQUAL_UINT32(2, s_logged);
  TEST_ASSERT_EQUAL_UINT16(SYS_EVENT_DATA_MAX - 1, s_log[0].len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(odd, s_log[0].data, sizeof odd);
  TEST_ASSERT_TRUE(s_log[1].aligned);
  TEST_ASSERT_EQUAL_HEX32(TA_EV_COUNT, s_log[1].key.tag);
  TEST_ASSERT_EQUAL_UINT16(5, count_of(1));
}

void test_hold_lets_a_deferred_publish_go_to_its_lane(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  uint32_t buf[16];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, sizeof buf);
  TEST_ASSERT_NULL(count_ta(3, SYS_EVENT_DEFER));

  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
  TEST_ASSERT_EQUAL_PTR(sys_event_task_SYS, s_log[0].task);
  sys_event_release(&hold);
  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
}

void test_hold_without_a_buffer_keeps_nothing(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  sys_event_hold_t hold;
  sys_event_hold(&hold, NULL, 64);

  TEST_ASSERT_NULL(count_ta(3, 0));

  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
  sys_event_release(&hold);
  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
}

void test_hold_from_an_isr_keeps_nothing(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  uint32_t buf[16];
  sys_event_hold_t hold;
  host_isr_set(true);
  sys_event_hold(&hold, buf, sizeof buf);
  host_isr_set(false);

  TEST_ASSERT_NULL(count_ta(3, 0));

  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
  sys_event_release(&hold);
  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
}

/* ---- a hold is the task's own ----------------------------------------------------------------------------------- */

static err_h s_other_err;
static TaskHandle_t s_other;

static void other_task(void* arg) {
  (void)arg;
  s_other_err = count_ta(9, 0);
  vTaskDelete(NULL);
}

void test_hold_of_a_task_keeps_nothing_another_task_publishes(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  uint32_t buf[16];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, sizeof buf);
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(other_task, "other", 4096, NULL, 3, &s_other));

  host_idle();

  TEST_ASSERT_TRUE(host_task_ended(s_other));
  TEST_ASSERT_NULL(s_other_err);
  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
  TEST_ASSERT_EQUAL_PTR(s_other, s_log[0].task);
  sys_event_release(&hold);
  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
}

/* ---- a listener of a release ------------------------------------------------------------------------------------ */

static void hold_and_publish(const sys_event_t* e) {
  if (e->key.tag != TA_EV_COUNT) {
    return;
  }
  uint32_t buf[16];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, sizeof buf);
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_PING, 5, 2));
  sys_event_release(&hold);
  s_order[s_logged] = 'x'; /* marks where the listener ended, without a delivery */
  s_order[s_logged + 1] = '\0';
}

void test_hold_is_over_before_the_release_runs_a_listener_that_holds_and_publishes_itself(void) {
  s_a.then = hold_and_publish;
  sub((sys_event_key_t){.tag = TA_EV_COUNT, .source = 5, .channel = 2}, &s_a, SYS_EVENT_RUN_INLINE);
  sub((sys_event_key_t){.tag = TA_EV_PING, .source = 5, .channel = 2}, &s_b, SYS_EVENT_RUN_INLINE);
  uint32_t buf[16];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, sizeof buf);
  TEST_ASSERT_NULL(count_ta(1, 0));

  sys_event_release(&hold);

  TEST_ASSERT_EQUAL_STRING("ABx", s_order); /* the listener's own hold let its event go before it returned */
}

/* ---- what the release queues ------------------------------------------------------------------------------------ */

void test_hold_release_queues_only_for_a_matching_queued_listener(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_DEVICE); /* another lane's */
  uint32_t buf[(CONFIG_SYS_EVENT_SYS_QUEUE_BYTES / 36 + 4) * HELD_COUNT_BYTES / 4];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, sizeof buf);
  for (uint16_t n = 0; n < CONFIG_SYS_EVENT_SYS_QUEUE_BYTES / 36 + 4; n++) { /* more than the SYS lane holds */
    TEST_ASSERT_NULL(count_ta(n, 0));
  }

  sys_event_release(&hold);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count()); /* nothing queued, so nothing too much for the lane */
  TEST_ASSERT_EQUAL_UINT32(0, s_logged);
}

void test_hold_release_into_a_full_lane_reports_queue_full(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_SYS);
  uint32_t buf[(CONFIG_SYS_EVENT_SYS_QUEUE_BYTES / 36 + 2) * HELD_COUNT_BYTES / 4];
  sys_event_hold_t hold;
  sys_event_hold(&hold, buf, sizeof buf);
  const uint16_t held = CONFIG_SYS_EVENT_SYS_QUEUE_BYTES / 36 + 2; /* more than the lane holds */
  for (uint16_t n = 0; n < held; n++) {
    TEST_ASSERT_NULL(count_ta(n, 0));
  }

  sys_event_release(&hold);

  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_EVENT_QUEUE_FULL, err_tag(host_report(0)));
  TEST_ASSERT_EQUAL_UINT16(5, HOST_REPORT_DATA(0, ERR_EVENT_QUEUE_FULL)->source);
  TEST_ASSERT_EQUAL_HEX32(TA_EV_COUNT, HOST_REPORT_DATA(0, ERR_EVENT_QUEUE_FULL)->event);
  TEST_ASSERT_EQUAL_UINT32(1, HOST_REPORT_DATA(0, ERR_EVENT_QUEUE_FULL)->dropped);
  host_idle();
  /* Each one delivered or reported, none lost. */
  TEST_ASSERT_EQUAL_UINT32(held, deliveries_of('A') + host_reports_count());
}
