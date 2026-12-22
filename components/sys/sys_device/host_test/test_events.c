/**
 * @file test_events.c
 * @brief The events published inside a call (sys_device.md "Events"): held until the task's outermost call is over, so
 *        an inline listener runs with no lock of a device and may call any of them; what the hold has no room for comes
 *        from the event task.
 */
#include "devtest.h"

/** @brief The lane's task (sys_event.c, U_TASK_DEFINE). */
extern TaskHandle_t sys_event_task_DEVICE;

/** @brief The room one held TEV HIT or CREATED takes: its size word, then the 20 B header and 1 B padded to 4. */
#define HELD_BYTES (4u + 24u)

static err_h s_listener_err;
static uint32_t s_listener_calls;

void setUp(void) {
  dev_setup();
  s_listener_err = NULL;
  s_listener_calls = 0;
}

void tearDown(void) {
  err_free(s_listener_err);
  dev_teardown();
}

/** @brief Publishes `n` TEV HIT from device `id` inside its op. */
static err_h publish(uint8_t id, uint8_t n) {
  const tc_byte_t args = {.v = n};
  return SYS_DEVICE_WRITE(id, OWN_TDEV, OP_PUBLISH, &args);
}

/** @brief A listener's call back into the publisher: a LEVEL write, kept in s_listener_err. */
static void write_back(const sys_event_t* e) {
  if (e->key.tag != TEV_EV_HIT) {
    return;
  }
  s_listener_calls++;
  err_free(s_listener_err);
  s_listener_err = level_w(e->data[0], 0, 77);
}

void test_an_ops_event_reaches_an_inline_listener_once_the_call_is_over_and_the_lock_free(void) {
  mk(3);
  s_dev_events.then = write_back;
  host_events_clear(&s_dev_events);

  TEST_ASSERT_NULL(publish(3, 1));

  TEST_ASSERT_EQUAL_UINT32(1, s_dev_events.count); /* before the call returned */
  TEST_ASSERT_EQUAL_HEX32(TEV_EV_HIT, host_event(&s_dev_events, 0)->key.tag);
  TEST_ASSERT_EQUAL_UINT16(3, host_event(&s_dev_events, 0)->key.source);
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), host_event(&s_dev_events, 0)->task);
  TEST_ASSERT_EQUAL_UINT32(1, s_listener_calls);
  TEST_ASSERT_NULL(s_listener_err); /* not REENTRY: the lock of 3 was let go */
  TEST_ASSERT_EQUAL_UINT16(77, level_of(3, 0));
}

void test_the_events_of_a_nested_op_wait_until_the_outermost_call_is_over(void) {
  mk(3);
  mk(4);
  s_dev_events.then = write_back;
  const tc_byte_t one = {.v = 1};
  tc_call_t args = {.target = 4, .dir = CMD_DIR_WRITE, .op = OWN_TDEV_OP_PUBLISH, .len = sizeof one};
  memcpy(args.data, &one, sizeof one);
  host_events_clear(&s_dev_events);

  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(3, TC, OP_CALL, &args));

  TEST_ASSERT_EQUAL_UINT32(1, s_listener_calls);
  TEST_ASSERT_NULL(s_listener_err); /* the write to 4 found neither 4's lock nor 3's held */
  TEST_ASSERT_EQUAL_UINT16(77, level_of(4, 0));
}

void test_the_events_of_an_op_that_failed_are_delivered_too(void) {
  mk(3);
  tspy_fail[3] = FAIL_LEVEL;
  host_events_clear(&s_dev_events);

  assert_call_err(ERR_T_LOW, publish(3, 2), 3, OWN_TDEV_OP_PUBLISH, CMD_DIR_WRITE);

  host_idle();
  TEST_ASSERT_EQUAL_UINT32(2, evs_of(TEV_EV_HIT, 3));
}

static sys_device_info_t s_info_at_created;

/** @brief On CREATED, an INFO of the new device. */
static void info_on_created(const sys_event_t* e) {
  if (e->key.tag != SYS_DEVICE_EV_CREATED) {
    return;
  }
  s_listener_calls++;
  err_free(s_listener_err);
  s_listener_err = SYS_DEVICE_GET((uint8_t)e->key.source, CONTRACT_SYS_DEVICE, OP_INFO, &s_info_at_created);
}

void test_the_registrys_own_events_are_held_until_the_call_is_over_too(void) {
  s_dev_events.then = info_on_created;
  s_info_at_created = (sys_device_info_t){0};

  mk(3);

  TEST_ASSERT_EQUAL_UINT32(1, s_listener_calls);
  TEST_ASSERT_NULL(s_listener_err);
  TEST_ASSERT_EQUAL_HEX16(TDEV_TYPE_ID, s_info_at_created.type_id);
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), host_event(&s_dev_events, 0)->task);
}

/** @brief How many events of HELD_BYTES a call's hold keeps. */
#define ROOM (CONFIG_SYS_DEVICE_EVENT_HOLD_BYTES / HELD_BYTES)

void test_the_events_a_hold_has_no_room_for_come_from_the_event_task(void) {
  mk(3);
  host_events_clear(&s_dev_events);

  TEST_ASSERT_NULL(publish(3, ROOM + 1u));

  TEST_ASSERT_EQUAL_UINT32(ROOM, s_dev_events.count); /* the hold's, in this task */
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(ROOM + 1u, s_dev_events.count); /* none lost */
  for (uint32_t i = 0; i < ROOM + 1u; i++) {
    TEST_ASSERT_EQUAL_HEX32(TEV_EV_HIT, host_event(&s_dev_events, i)->key.tag);
    TEST_ASSERT_EQUAL_PTR(i < ROOM ? xTaskGetCurrentTaskHandle() : sys_event_task_DEVICE,
                          host_event(&s_dev_events, i)->task);
  }
}

void test_a_sweep_holds_as_many_events_as_a_call(void) {
  for (uint8_t id = 3; id < 3u + ROOM + 1u; id++) {
    mk(id);
  }
  host_events_clear(&s_dev_events);

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_EQUAL_UINT32(ROOM, s_dev_events.count);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(ROOM + 1u, s_dev_events.count);
}

static int32_t s_left_at_first_removed;

/** @brief On the first REMOVED, how many of 3 and 4 are still there. */
static void count_left(const sys_event_t* e) {
  if (e->key.tag != SYS_DEVICE_EV_REMOVED || s_left_at_first_removed >= 0) {
    return;
  }
  s_left_at_first_removed = (int32_t)exists(3) + (int32_t)exists(4);
}

void test_a_sweeps_events_are_held_until_its_last_device_is_done(void) {
  mk(3);
  mk(4);
  s_left_at_first_removed = -1;
  s_dev_events.then = count_left;

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_EQUAL_INT32(0, s_left_at_first_removed);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_REMOVED, 3));
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_REMOVED, 4));
}
