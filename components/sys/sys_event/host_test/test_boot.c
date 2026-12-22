/**
 * @file test_boot.c
 * @brief The listeners a module makes in its constructor (sys_event_listen_boot): they get their events, and one that
 *        cannot be added ends the boot. They are never removed, so they have a test file of their own.
 */
#include "evtest.h"

static uint32_t s_got;
static void* s_got_ctx;

static err_h on_ping(const sys_event_t* e, void* ctx) {
  (void)e;
  s_got++;
  s_got_ctx = ctx;
  return NULL;
}

static err_h never_called(const sys_event_t* e, void* ctx) {
  (void)e, (void)ctx;
  host_fail("a listener that was refused got an event");
}

void test_boot_listener_gets_its_events_without_a_context(void) {
  s_got_ctx = &s_got;
  sys_event_listen_boot(SYS_EVENT_FILTER(TA_EV_PING), on_ping, SYS_EVENT_RUN_INLINE);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_PING, 5, 2));
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_COUNT, 5, 2, .n = 1));

  TEST_ASSERT_EQUAL_UINT32(1, s_got);
  TEST_ASSERT_NULL(s_got_ctx);
}

void test_boot_listener_without_room_ends_the_boot(void) {
  sys_event_listen_boot(SYS_EVENT_FILTER(TB_EV_PING), on_ping, SYS_EVENT_RUN_FIRST); /* the table has one first slot */

  HOST_EXPECT_FAIL("abort() called at ",
                   sys_event_listen_boot(SYS_EVENT_FILTER(TB_EV_COUNT), never_called, SYS_EVENT_RUN_FIRST));

  TEST_ASSERT_LOGGED("err_log.c", "ERR_FULL");
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TB_EV_COUNT, 5, 2, .n = 1));
  host_idle();
}
