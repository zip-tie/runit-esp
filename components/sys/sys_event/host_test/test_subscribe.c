/**
 * @file test_subscribe.c
 * @brief Subscriptions (sys_event.md "Logic"): what a subscription is refused for, the table's room and its first
 *        slot, handles that never name a listener that came after them, and unsubscribing.
 */
#include "host_err.h"
#include "evtest.h"

void setUp(void) {
  ev_setup();
}

void tearDown(void) {
  ev_teardown();
}

/** @brief Publishes TA_EV_PING from source 5, channel 2, inline. */
static void ping(void) {
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_PING, 5, 2));
}

/* ---- refusals --------------------------------------------------------------------------------------------------- */

void test_subscribe_without_a_function_a_handle_or_a_known_run_is_bad_arg(void) {
  uint16_t h = 0x7777;

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_event_subscribe(ANY_KEY, NULL, &s_a, SYS_EVENT_RUN_INLINE, &h));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_event_subscribe(ANY_KEY, probe_fn, &s_a, SYS_EVENT_RUN_INLINE, NULL));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_event_subscribe(ANY_KEY, probe_fn, &s_a,
                                                      SYS_EVENT_RUN_QUEUED_IN(SYS_EVENT_LANE_COUNT), &h));

  TEST_ASSERT_EQUAL_HEX16(0x7777, h); /* no handle given */
  ping();
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_logged); /* and no listener added */
}

void test_subscribe_of_the_last_lane_is_taken(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_QUEUED_IN(SYS_EVENT_LANE_COUNT - 1));

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TB_EV_PING, 5, 2));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, deliveries_of('A'));
}

/* ---- the table's room ------------------------------------------------------------------------------------------- */

void test_subscribe_takes_every_slot_but_the_first_then_is_full(void) {
  for (uint32_t i = 1; i < CONFIG_SYS_EVENT_MAX_SUBS; i++) {
    sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  }
  uint16_t h = 0;

  err_h e = sys_event_subscribe(ANY_KEY, probe_fn, &s_b, SYS_EVENT_RUN_INLINE, &h);

  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(CONFIG_SYS_EVENT_MAX_SUBS, ERR_DATA(e, ERR_FULL)->max);
  err_free(e);
  ping();
  TEST_ASSERT_EQUAL_UINT32(CONFIG_SYS_EVENT_MAX_SUBS - 1, deliveries_of('A'));
  TEST_ASSERT_EQUAL_UINT32(0, deliveries_of('B'));
}

void test_subscribe_first_takes_its_slot_when_the_rest_is_full(void) {
  for (uint32_t i = 1; i < CONFIG_SYS_EVENT_MAX_SUBS; i++) {
    sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  }

  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_FIRST);

  ping();
  TEST_ASSERT_EQUAL_CHAR('B', s_order[0]);
  TEST_ASSERT_EQUAL_UINT32(CONFIG_SYS_EVENT_MAX_SUBS, s_logged);
}

void test_subscribe_second_first_is_full_with_a_max_of_one(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_FIRST);
  uint16_t h = 0;

  err_h e = sys_event_subscribe(ANY_KEY, probe_fn, &s_b, SYS_EVENT_RUN_FIRST, &h);

  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(1, ERR_DATA(e, ERR_FULL)->max);
  err_free(e);
}

void test_subscribe_first_slot_is_free_again_after_its_listener_goes(void) {
  const uint16_t h = sub(ANY_KEY, &s_a, SYS_EVENT_RUN_FIRST);
  sub(ANY_KEY, &s_c, SYS_EVENT_RUN_INLINE);
  unsub(h);

  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_FIRST);

  ping();
  TEST_ASSERT_EQUAL_STRING("BC", s_order);
}

void test_subscribe_slot_of_a_listener_gone_is_taken_again(void) {
  for (uint32_t i = 1; i < CONFIG_SYS_EVENT_MAX_SUBS - 1; i++) {
    sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  }
  const uint16_t last = sub(ANY_KEY, &s_b, SYS_EVENT_RUN_INLINE);
  unsub(last);

  sub(ANY_KEY, &s_c, SYS_EVENT_RUN_INLINE); /* the table had room for it only there */

  ping();
  TEST_ASSERT_EQUAL_UINT32(1, deliveries_of('C'));
  TEST_ASSERT_EQUAL_UINT32(0, deliveries_of('B'));
}

/* ---- handles ---------------------------------------------------------------------------------------------------- */

void test_subscribe_handles_are_never_0_and_differ_while_live(void) {
  uint16_t h[CONFIG_SYS_EVENT_MAX_SUBS];
  h[0] = sub(ANY_KEY, &s_a, SYS_EVENT_RUN_FIRST);
  for (uint32_t i = 1; i < CONFIG_SYS_EVENT_MAX_SUBS; i++) {
    h[i] = sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  }

  for (uint32_t i = 0; i < CONFIG_SYS_EVENT_MAX_SUBS; i++) {
    TEST_ASSERT_NOT_EQUAL_UINT16(0, h[i]);
    for (uint32_t j = 0; j < i; j++) {
      TEST_ASSERT_NOT_EQUAL_UINT16(h[j], h[i]);
    }
  }
}

void test_subscribe_handle_of_a_slot_taken_again_is_another(void) {
  uint16_t seen[300];
  for (uint32_t i = 0; i < 300; i++) { /* past the 255 subscriptions a slot counts */
    TEST_ASSERT_NULL(sys_event_subscribe(ANY_KEY, probe_fn, &s_a, SYS_EVENT_RUN_FIRST, &seen[i]));
    TEST_ASSERT_NULL(sys_event_unsubscribe(seen[i]));
  }

  for (uint32_t i = 0; i < 300; i++) {
    TEST_ASSERT_NOT_EQUAL_UINT16(0, seen[i]);
    if (i > 0) {
      TEST_ASSERT_NOT_EQUAL_UINT16(seen[i - 1], seen[i]);
    }
  }
  TEST_ASSERT_EQUAL_UINT32(0, s_logged);
}

/* ---- unsubscribing ---------------------------------------------------------------------------------------------- */

void test_unsubscribe_stops_the_deliveries_to_that_listener_only(void) {
  const uint16_t a = sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  const uint16_t q = sub(ANY_KEY, &s_c, SYS_EVENT_RUN_QUEUED_SYS);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_INLINE);

  unsub(a);
  unsub(q);

  ping();
  host_idle();
  TEST_ASSERT_EQUAL_STRING("B", s_order);
}

void test_unsubscribe_of_0_or_a_handle_never_given_is_not_found(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);

  err_h zero = sys_event_unsubscribe(0);
  err_h past_the_table = sys_event_unsubscribe((uint16_t)(0x0100u | CONFIG_SYS_EVENT_MAX_SUBS)); /* no such slot */
  err_h free_slot = sys_event_unsubscribe((uint16_t)(0x0100u | (CONFIG_SYS_EVENT_MAX_SUBS - 1u)));

  TEST_ASSERT_EQUAL_HEX32(ERR_EVENT_NOT_FOUND, err_tag(zero));
  TEST_ASSERT_EQUAL_HEX16(0, ERR_DATA(zero, ERR_EVENT_NOT_FOUND)->id);
  TEST_ASSERT_EQUAL_HEX32(ERR_EVENT_NOT_FOUND, err_tag(past_the_table));
  TEST_ASSERT_EQUAL_HEX16(0x0100u | CONFIG_SYS_EVENT_MAX_SUBS, ERR_DATA(past_the_table, ERR_EVENT_NOT_FOUND)->id);
  TEST_ASSERT_EQUAL_HEX32(ERR_EVENT_NOT_FOUND, err_tag(free_slot));
  err_free(zero);
  err_free(past_the_table);
  err_free(free_slot);
  ping();
  TEST_ASSERT_EQUAL_UINT32(1, deliveries_of('A'));
}

void test_unsubscribe_twice_is_not_found_the_second_time(void) {
  const uint16_t h = sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);
  unsub(h);

  err_h e = sys_event_unsubscribe(h);

  TEST_ASSERT_EQUAL_HEX32(ERR_EVENT_NOT_FOUND, err_tag(e));
  TEST_ASSERT_EQUAL_HEX16(h, ERR_DATA(e, ERR_EVENT_NOT_FOUND)->id);
  err_free(e);
}

void test_unsubscribe_of_a_stale_handle_leaves_the_listener_now_in_its_slot(void) {
  const uint16_t old = sub(ANY_KEY, &s_a, SYS_EVENT_RUN_FIRST);
  unsub(old);
  sub(ANY_KEY, &s_b, SYS_EVENT_RUN_FIRST); /* the same slot: the first */

  TEST_ASSERT_ERR_IS(ERR_EVENT_NOT_FOUND, sys_event_unsubscribe(old));

  ping();
  TEST_ASSERT_EQUAL_STRING("B", s_order);
}
