/**
 * @file test_safe.c
 * @brief Host tests of sys_system safe state, PING, RESTART and TASKS (sys_system.c, router/sys_system_router.c),
 *        with real sys_device drivers (devtest.h).
 */
#include "../../sys_device/host_test/devtest.h"

#include "board_time.h"
#include "router.h"
#include "router_queue.h"
#include "sys_system.h"
#include "sys_system_events.h"
#include "sys_system_router.h"

static uint8_t s_ans[512];
static uint32_t s_ans_len;

static err_h route_cap(cmd_dir_e dir, uint8_t op, const void* payload, uint32_t len, uint32_t cap) {
  uint8_t req[64] = {MODULE_ID_SYS, dir, op};
  if (len > 0) {
    memcpy(req + 3, payload, len);
  }
  cmd_out_t out = {.data = s_ans, .cap = cap, .len = 0};
  const err_h e = router_route((cmd_in_t){req, 3u + len}, &out);
  s_ans_len = out.len;
  return e;
}

static err_h route(cmd_dir_e dir, uint8_t op, const void* payload, uint32_t len) {
  return route_cap(dir, op, payload, len, sizeof s_ans);
}

static void mk_dev(uint8_t id) {
  mk(id);
}

void setUp(void) {
  dev_setup();
  err_free(sys_system_leave_safe_state());
  tspy_reset();
  host_reports_clear();
}

void tearDown(void) {
  tspy_reset();
  err_free(sys_system_leave_safe_state());
  dev_teardown();
}

/* ---- safe state -------------------------------------------------------------------------------------------------- */

/** @brief The safe state's events, while a test listens. */
static host_events_t s_safe_events;
/** @brief What the devices had done when the last of them came. */
static char s_trace_at_event[sizeof tspy_trace];

static void keep_trace(const sys_event_t* e) {
  (void)e;
  memcpy(s_trace_at_event, tspy_trace, sizeof s_trace_at_event);
}

void test_enter_safe_state_publishes_inline_before_suspend_sweep_and_tracks_age(void) {
  mk_dev(1);
  mk_dev(2);
  tspy_reset();
  s_safe_events.then = keep_trace;
  host_events_listen(&s_safe_events, SYS_EVENT_FILTER(SYS_EV_SAFE));

  TEST_ASSERT_NULL(sys_system_enter_safe_state(SYS_SYSTEM_SAFE_FAULT, 7));

  TEST_ASSERT_EQUAL_UINT32(1, s_safe_events.count);
  TEST_ASSERT_EQUAL_UINT16(7, host_event(&s_safe_events, 0)->key.source);
  TEST_ASSERT_EQUAL_UINT16(SYS_SYSTEM_SAFE_FAULT, host_event(&s_safe_events, 0)->key.channel);
  TEST_ASSERT_EQUAL_STRING("", s_trace_at_event);  // SAFE fires before devices suspend
  TEST_ASSERT_EQUAL_STRING("S1 S2 ", tspy_trace);
  TEST_ASSERT_LOGGED("sys_system.c", "safe state");

  host_ms(60);
  sys_system_safe_reason_e reason = 0;
  uint32_t for_ms = 0;
  sys_system_safe_state_get(&reason, &for_ms);
  TEST_ASSERT_EQUAL_UINT8(SYS_SYSTEM_SAFE_FAULT, reason);
  TEST_ASSERT_EQUAL_UINT32(60, for_ms);

  TEST_ASSERT_NULL(route(CMD_DIR_READ, SYS_OP_SAFE, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(sizeof(sys_system_safe_t), s_ans_len);
  sys_system_safe_t safe;
  memcpy(&safe, s_ans, sizeof safe);
  TEST_ASSERT_EQUAL_UINT8(SYS_SYSTEM_SAFE_FAULT, safe.reason);
  TEST_ASSERT_EQUAL_UINT32(60, safe.for_ms);

  host_events_stop(&s_safe_events);
}

void test_stop_enters_safe_state_and_reports_suspend_error_while_stopping_others(void) {
  mk_dev(1);
  mk_dev(2);
  tspy_reset();
  tspy_fail[1] = FAIL_SUSPEND;

  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SYS_OP_STOP, NULL, 0));

  TEST_ASSERT_EQUAL_STRING("S1 S2 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  host_reports_clear();
  sys_system_safe_reason_e reason = 0;
  uint32_t for_ms = 0;
  sys_system_safe_state_get(&reason, &for_ms);
  TEST_ASSERT_EQUAL_UINT8(SYS_SYSTEM_SAFE_STOP, reason);
}

void test_enter_safe_state_returns_suspend_error(void) {
  mk_dev(1);
  tspy_reset();
  tspy_fail[1] = FAIL_SUSPEND;

  err_h e = sys_system_enter_safe_state(SYS_SYSTEM_SAFE_POWER, 1);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_root_tag(e));
  err_free(e);
}

void test_leave_safe_state_keeps_note_on_resume_error_and_publishes_left_once(void) {
  mk_dev(1);
  tspy_reset();
  TEST_ASSERT_NULL(sys_system_enter_safe_state(SYS_SYSTEM_SAFE_STOP, SYS_DEVICE_ID_NONE));
  tspy_reset();

  host_events_listen(&s_safe_events, SYS_EVENT_FILTER(SYS_EV_SAFE_LEFT));

  tspy_fail[1] = FAIL_RESUME;
  err_h e = route(CMD_DIR_WRITE, SYS_OP_SAFE_LEAVE, NULL, 0);
  TEST_ASSERT_NOT_NULL(e);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, s_safe_events.count);
  sys_system_safe_reason_e reason = 0;
  uint32_t for_ms = 99;
  sys_system_safe_state_get(&reason, &for_ms);
  TEST_ASSERT_EQUAL_UINT8(SYS_SYSTEM_SAFE_STOP, reason);

  tspy_fail[1] = 0;
  tspy_reset();
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SYS_OP_SAFE_LEAVE, NULL, 0));
  TEST_ASSERT_EQUAL_STRING("R1 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT32(1, s_safe_events.count);
  TEST_ASSERT_EQUAL_UINT16(SYS_DEVICE_ID_NONE, host_event(&s_safe_events, 0)->key.source);
  TEST_ASSERT_EQUAL_UINT16(SYS_SYSTEM_SAFE_STOP, host_event(&s_safe_events, 0)->key.channel);

  sys_system_safe_state_get(&reason, &for_ms);
  TEST_ASSERT_EQUAL_UINT8(0, reason);
  TEST_ASSERT_EQUAL_UINT32(0, for_ms);

  /* Leaving again when not in safe state publishes nothing. */
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SYS_OP_SAFE_LEAVE, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(1, s_safe_events.count);

  host_events_stop(&s_safe_events);
}

/* ---- start ------------------------------------------------------------------------------------------------------- */

void test_started_is_told_after_everything_queued_before_it(void) {
  host_events_t events = {0};
  host_events_listen(&events, SYS_EVENT_FILTER(SYS_EV_SAFE));
  host_events_listen(&events, SYS_EVENT_FILTER(SYS_EV_STARTED));
  const uint8_t stop[] = {MODULE_ID_SYS, CMD_DIR_WRITE, SYS_OP_STOP};

  TEST_ASSERT_NULL(router_inject((cmd_in_t){stop, sizeof stop}, 0, NULL, NULL));
  TEST_ASSERT_NULL(sys_system_tell_started());
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(2, events.count);
  TEST_ASSERT_EQUAL_HEX32(SYS_EV_STARTED, events.kept[1].key.tag);
  host_events_stop(&events);
}

/* ---- one switch for the whole board ------------------------------------------------------------------------------ */

static uint8_t reason_now(void) {
  sys_system_safe_reason_e reason = 0;
  uint32_t for_ms = 0;
  sys_system_safe_state_get(&reason, &for_ms);
  return reason;
}

void test_after_a_stop_nothing_works_until_safe_leave(void) {
  mk_dev(1);
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SYS_OP_STOP, NULL, 0));

  assert_call_err(ERR_DEV_SAFE_STATE, create_tdev(2, TDEV_CFG()), 2, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  assert_call_err(ERR_DEV_SAFE_STATE, op_write(1, CONTRACT_SYS_DEVICE_OP_RESUME), 1, CONTRACT_SYS_DEVICE_OP_RESUME,
                  CMD_DIR_WRITE);

  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SYS_OP_SAFE_LEAVE, NULL, 0));
  TEST_ASSERT_NULL(level_w(1, 0, 5));
  TEST_ASSERT_NULL(create_tdev(2, TDEV_CFG()));
}

void test_a_request_latches_at_once_and_the_urgent_task_suspends(void) {
  mk_dev(1);
  tspy_reset();

  sys_system_request_safe_state(SYS_SYSTEM_SAFE_FAULT, 1);
  TEST_ASSERT_TRUE(sys_device_safe());
  TEST_ASSERT_EQUAL_UINT8(SYS_SYSTEM_SAFE_FAULT, reason_now());

  host_idle();
  TEST_ASSERT_EQUAL_STRING("S1 ", tspy_trace);
}

void test_a_request_in_the_safe_state_sweeps_no_more(void) {
  mk_dev(1);
  tspy_reset();
  sys_system_request_safe_state(SYS_SYSTEM_SAFE_DEADMAN, SYS_DEVICE_ID_NONE);
  host_idle();
  sys_system_request_safe_state(SYS_SYSTEM_SAFE_FAULT, 1);
  host_idle();

  TEST_ASSERT_EQUAL_STRING("S1 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT8(SYS_SYSTEM_SAFE_FAULT, reason_now());
}

void test_a_busy_device_is_suspended_as_soon_as_it_is_free(void) {
  mk_dev(1);
  mk_dev(2);
  job_t hold = {.id = 1, .op = TC_OP_HOLD, .ms = CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS + 200};
  start_job(&hold);

  err_h e = sys_system_enter_safe_state(SYS_SYSTEM_SAFE_STOP, SYS_DEVICE_ID_NONE);
  TEST_ASSERT_NOT_NULL(e);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(1).suspended);

  host_ms(300);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(1).suspended);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(2).suspended);
}

void test_the_safe_state_cannot_be_left_before_its_sweep(void) {
  mk_dev(1);
  sys_system_request_safe_state(SYS_SYSTEM_SAFE_DEADMAN, SYS_DEVICE_ID_NONE);

  err_h e = sys_system_leave_safe_state();
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SAFE_STATE, err_tag(e));
  err_free(e);

  host_idle();
  TEST_ASSERT_TRUE(sys_device_safe());
  TEST_ASSERT_EQUAL_UINT8(1, info_of(1).suspended);
}

void test_a_failed_leave_suspends_the_devices_that_resumed(void) {
  mk_dev(1);
  mk_dev(2);
  TEST_ASSERT_NULL(sys_system_enter_safe_state(SYS_SYSTEM_SAFE_STOP, SYS_DEVICE_ID_NONE));
  tspy_fail[1] = FAIL_RESUME; /* 2 resumes first */

  err_h e = sys_system_leave_safe_state();
  TEST_ASSERT_NOT_NULL(e);
  err_free(e);

  TEST_ASSERT_TRUE(sys_device_safe());
  TEST_ASSERT_TRUE(sys_device_all_suspended());
  TEST_ASSERT_EQUAL_UINT8(SYS_SYSTEM_SAFE_STOP, reason_now());
}

/* ---- PING, RESTART, TASKS ---------------------------------------------------------------------------------------- */

void test_ping_returns_uptime_ms(void) {
  host_ms(120);
  const uint32_t want = (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount());

  TEST_ASSERT_NULL(route(CMD_DIR_READ, SYS_OP_PING, NULL, 0));

  TEST_ASSERT_EQUAL_UINT32(sizeof(uint32_t), s_ans_len);
  uint32_t got = 0;
  memcpy(&got, s_ans, sizeof got);
  TEST_ASSERT_EQUAL_UINT32(want, got);
}

void test_tasks_lists_running_tasks_and_respects_output_capacity(void) {
  const UBaseType_t total = uxTaskGetNumberOfTasks();
  TEST_ASSERT_GREATER_THAN_UINT32(1, (uint32_t)total);

  TEST_ASSERT_NULL(route(CMD_DIR_READ, SYS_OP_TASKS, NULL, 0));
  TEST_ASSERT_EQUAL_UINT8((uint8_t)total, s_ans[0]);
  TEST_ASSERT_EQUAL_UINT32(1u + (uint32_t)total * sizeof(sys_system_task_t), s_ans_len);

  sys_system_task_t row;
  memcpy(&row, s_ans + 1, sizeof row);
  TEST_ASSERT_TRUE(row.name[0] != '\0');

  /* Capacity for 1 row truncates the count cleanly. */
  TEST_ASSERT_NULL(route_cap(CMD_DIR_READ, SYS_OP_TASKS, NULL, 0, 1u + sizeof(sys_system_task_t)));
  TEST_ASSERT_EQUAL_UINT8(1, s_ans[0]);
  TEST_ASSERT_EQUAL_UINT32(1u + sizeof(sys_system_task_t), s_ans_len);

  /* Capacity of exactly one row (no room for the count byte + 1 row) yields 0 rows. */
  TEST_ASSERT_NULL(route_cap(CMD_DIR_READ, SYS_OP_TASKS, NULL, 0, sizeof(sys_system_task_t)));
  TEST_ASSERT_EQUAL_UINT8(0, s_ans[0]);
  TEST_ASSERT_EQUAL_UINT32(1u, s_ans_len);
}
