/**
 * @file test_events.c
 * @brief The recorder of published events (host_events.h): what it keeps of an event, its filters, `then`, and what it
 *        does past its room and for an event that did not come.
 */
#include "host_events.h"
#include "host_test.h"

/** @brief Test events: modules no firmware module has. */
#define TA_EVENTS(X, P)                        \
  X(P, COUNT, 0x01, 0, { uint16_t n; })        \
  X(P, PING,  0x02, 0, {})
SYS_EVENTS_DECLARE(TA, 0x70, SYS)
#define TB_EVENTS(X, P) X(P, PING, 0x01, 0, {})
SYS_EVENTS_DECLARE(TB, 0x71, DEVICE)

static host_events_t s_events;

void tearDown(void) {
  host_events_stop(&s_events);
}

static void count(uint16_t source, uint16_t channel, uint16_t n) {
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_COUNT, source, channel, .n = n));
}

void test_events_keep_the_key_the_payload_and_the_task(void) {
  host_events_listen(&s_events, SYS_EVENT_FILTER(TA_EV_COUNT));

  count(5, 2, 0x1234);
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_PING, 5, 2));

  TEST_ASSERT_EQUAL_UINT32(1, s_events.count);
  const host_event_t* e = host_event(&s_events, 0);
  TEST_ASSERT_EQUAL_HEX32(TA_EV_COUNT, e->key.tag);
  TEST_ASSERT_EQUAL_UINT16(5, e->key.source);
  TEST_ASSERT_EQUAL_UINT16(2, e->key.channel);
  TEST_ASSERT_EQUAL_UINT16(2, e->len);
  TEST_ASSERT_EQUAL_HEX16(0x1234, SYS_EVENT_DATA(e, TA_EV_COUNT)->n);
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), e->task);
}

void test_events_of_several_filters_are_kept_in_order_and_counted_by_a_filter(void) {
  host_events_listen(&s_events, SYS_EVENT_FILTER(EVT_TAG(TA_EV_MODULE, SYS_EVENT_ANY_CODE)));
  host_events_listen(&s_events, SYS_EVENT_FILTER(TB_EV_PING));

  count(1, 0, 1);
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TB_EV_PING, 2, 0));
  count(2, 0, 2);

  TEST_ASSERT_EQUAL_UINT32(3, s_events.count);
  TEST_ASSERT_EQUAL_HEX32(TB_EV_PING, host_event(&s_events, 1)->key.tag);
  TEST_ASSERT_EQUAL_UINT32(2, host_events_of(&s_events, SYS_EVENT_FILTER(TA_EV_COUNT)));
  const sys_event_key_t from_2 = {.tag = SYS_EVENT_ANY_TAG, .source = 2, .channel = 0};
  TEST_ASSERT_EQUAL_UINT32(2, host_events_of(&s_events, from_2));
}

static uint32_t s_count_in_then;

static void note_count(const sys_event_t* e) {
  (void)e;
  s_count_in_then = s_events.count;
}

void test_events_call_then_once_the_event_is_kept(void) {
  s_count_in_then = 0;
  host_events_listen(&s_events, SYS_EVENT_FILTER(TA_EV_COUNT));
  s_events.then = note_count;

  count(1, 0, 1);

  TEST_ASSERT_EQUAL_UINT32(1, s_count_in_then);
}

void test_events_past_the_room_are_counted_and_not_kept(void) {
  host_events_listen(&s_events, SYS_EVENT_FILTER(TA_EV_COUNT));

  for (uint16_t i = 0; i <= HOST_EVENTS_MAX; i++) {
    count(1, 0, i);
  }

  TEST_ASSERT_EQUAL_UINT32(HOST_EVENTS_MAX + 1u, s_events.count);
  TEST_ASSERT_EQUAL_UINT16(HOST_EVENTS_MAX - 1u,
                           SYS_EVENT_DATA(host_event(&s_events, HOST_EVENTS_MAX - 1u), TA_EV_COUNT)->n);
  HOST_EXPECT_FAIL("no event 64", (void)host_event(&s_events, HOST_EVENTS_MAX));
}

void test_events_that_did_not_come_fail_the_test(void) {
  HOST_EXPECT_FAIL("no event 0", (void)host_event(&s_events, 0));
}

void test_events_are_forgotten_by_clear_and_not_kept_after_stop(void) {
  host_events_listen(&s_events, SYS_EVENT_FILTER(TA_EV_COUNT));
  count(1, 0, 1);
  host_events_clear(&s_events);
  TEST_ASSERT_EQUAL_UINT32(0, s_events.count);

  count(1, 0, 2);
  TEST_ASSERT_EQUAL_UINT32(1, s_events.count);

  host_events_stop(&s_events);
  count(1, 0, 3);
  TEST_ASSERT_EQUAL_UINT32(0, s_events.count);
}
