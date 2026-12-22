/**
 * @file test_timer.c
 * @brief A device's timer (sys_device_timer.md): its expiry is a step of the op it was given on the owner, on the
 *        timers' task; a busy or suspended device skips steps quietly and a failed step is reported; the handler can
 *        stop its timer; removal and a failed create stop the timer before the struct is freed; init refuses an op
 *        not the device's own and works only under the owner's lock.
 */
#include "host_err.h"
#include "timtest.h"

void setUp(void) {
  dev_setup();
  ttim_reset();
}

void tearDown(void) {
  dev_teardown();
}

/** @brief Asserts `e` is a failed CREATE of `id` whose driver gave `cause`, and frees it. */
static void assert_create_failed(err_h e, uint8_t id, uint32_t cause) {
  const err_h install = unwrap(e, id, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_INSTALL, err_tag(install));
  TEST_ASSERT_EQUAL_HEX32(cause, err_tag(err_cause(install)));
  err_free(e);
}

void test_init_refuses_an_op_not_the_device_s_own(void) {
  assert_create_failed(create_ttim(5, TC_OP_HOLD, 10, 0), 5, ERR_BAD_ARG);
  assert_create_failed(create_ttim(5, SYS_DEVICE_OP(SYS_DEVICE_CONTRACT_OWN - 1u, 0x00), 10, 0), 5, ERR_BAD_ARG);
  TEST_ASSERT_FALSE(exists(5));
  TEST_ASSERT_EQUAL_INT8(0, ttim_seen[5].running_at_release);
  host_ms(30);
  TEST_ASSERT_EQUAL_UINT32(0, ttim_seen[5].ticks);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_init_needs_the_owner_s_lock(void) {
  TEST_ASSERT_NULL(create_ttim(5, OWN_TTIM_OP_TICK, 0, 0));
  static sys_device_timer_t t;
  TEST_ASSERT_ERR_IS(ERR_DEV_NOT_LOCKED, sys_device_timer_init(5, &t, OWN_TTIM_OP_TICK));
}

void test_expiry_is_a_step_of_the_owner(void) {
  const TickType_t t0 = xTaskGetTickCount();
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_TICK, 10, 0));
  host_ms(35);
  const ttim_seen_t* s = &ttim_seen[9];
  TEST_ASSERT_EQUAL_UINT32(3, s->ticks);
  TEST_ASSERT_EQUAL_UINT32(10, s->at[0] - t0);
  TEST_ASSERT_EQUAL_UINT32(20, s->at[1] - t0);
  TEST_ASSERT_EQUAL_UINT32(30, s->at[2] - t0);
  TEST_ASSERT_EQUAL_UINT8(9, s->self);
  TEST_ASSERT_EQUAL_UINT8(sys_device_gen(9), s->gen);
  TEST_ASSERT_NOT_NULL(s->task);
  TEST_ASSERT_NOT_EQUAL(xTaskGetCurrentTaskHandle(), s->task);
  TEST_ASSERT_EQUAL_UINT32(0, s->others);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_steps_the_op_it_was_given(void) {
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_OTHER, 10, 0));
  host_ms(25);
  TEST_ASSERT_EQUAL_UINT32(2, ttim_seen[9].others);
  TEST_ASSERT_EQUAL_UINT32(0, ttim_seen[9].ticks);
}

void test_each_device_gets_its_own_steps(void) {
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_TICK, 10, 0));
  TEST_ASSERT_NULL(create_ttim(40, OWN_TTIM_OP_TICK, 20, 0));
  host_ms(45);
  TEST_ASSERT_EQUAL_UINT32(4, ttim_seen[9].ticks);
  TEST_ASSERT_EQUAL_UINT8(9, ttim_seen[9].self);
  TEST_ASSERT_EQUAL_UINT32(2, ttim_seen[40].ticks);
  TEST_ASSERT_EQUAL_UINT8(40, ttim_seen[40].self);
  TEST_ASSERT_EQUAL_UINT8(sys_device_gen(40), ttim_seen[40].gen);
}

void test_stop_and_start(void) {
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_TICK, 10, 0));
  host_ms(15);
  TEST_ASSERT_EQUAL_UINT32(1, ttim_seen[9].ticks);
  TEST_ASSERT_NULL(op_write(9, OWN_TTIM_OP_STOP));
  host_ms(50);
  TEST_ASSERT_EQUAL_UINT32(1, ttim_seen[9].ticks);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(9, OWN_TTIM, OP_START, .ms = 20));
  host_ms(45);
  TEST_ASSERT_EQUAL_UINT32(3, ttim_seen[9].ticks);
}

void test_the_handler_stops_its_own_timer(void) {
  ttim_seen[9].stop_after = 2;
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_TICK, 10, 0));
  host_ms(60);
  TEST_ASSERT_EQUAL_UINT32(2, ttim_seen[9].ticks);
}

void test_a_failed_step_is_reported(void) {
  ttim_seen[9].fail = true;
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_TICK, 10, 0));
  host_ms(25);
  TEST_ASSERT_EQUAL_UINT32(2, ttim_seen[9].ticks);
  TEST_ASSERT_EQUAL_UINT32(2, host_reports_count());
  for (uint32_t i = 0; i < 2; i++) {
    TEST_ASSERT_EQUAL_HEX32(ERR_DEV_ID, err_tag(host_report(i)));
    TEST_ASSERT_EQUAL_UINT8(9, HOST_REPORT_DATA(i, ERR_DEV_ID)->id);
    TEST_ASSERT_EQUAL_HEX32(ERR_DEV_OP, err_tag(err_cause(host_report(i))));
    TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_root_tag(host_report(i)));
  }
}

void test_a_busy_device_skips_steps(void) {
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_TICK, 10, 0));
  job_t j = {.id = 9, .op = TC_OP_HOLD, .ms = 45};
  (void)start_job(&j);
  host_ms(40);
  TEST_ASSERT_FALSE(j.done);
  TEST_ASSERT_EQUAL_UINT32(0, ttim_seen[9].ticks);
  host_ms(10);
  TEST_ASSERT_TRUE(j.done);
  TEST_ASSERT_NULL(j.err);
  const uint32_t after_hold = ttim_seen[9].ticks;  // the step at 50 ms, once the hold ended at 45
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(1, after_hold);
  host_ms(20);
  TEST_ASSERT_EQUAL_UINT32(after_hold + 2u, ttim_seen[9].ticks);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_a_suspended_device_skips_steps(void) {
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_TICK, 10, 0));
  TEST_ASSERT_NULL(op_write(9, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  host_ms(50);
  TEST_ASSERT_EQUAL_UINT32(0, ttim_seen[9].ticks);
  TEST_ASSERT_NULL(op_write(9, CONTRACT_SYS_DEVICE_OP_RESUME));
  host_ms(20);
  TEST_ASSERT_EQUAL_UINT32(2, ttim_seen[9].ticks);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_removal_stops_the_timer(void) {
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_TICK, 10, 0));
  host_ms(15);
  TEST_ASSERT_NULL(op_write(9, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_INT8(0, ttim_seen[9].running_at_release);
  host_ms(50);
  TEST_ASSERT_EQUAL_UINT32(1, ttim_seen[9].ticks);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_a_failed_create_stops_the_timer(void) {
  assert_create_failed(create_ttim(9, OWN_TTIM_OP_TICK, 10, 1), 9, ERR_T_LOW);
  TEST_ASSERT_EQUAL_INT8(0, ttim_seen[9].running_at_release);
  host_ms(30);
  TEST_ASSERT_EQUAL_UINT32(0, ttim_seen[9].ticks);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_a_new_device_under_the_id_has_only_its_own_timer(void) {
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_TICK, 10, 0));
  TEST_ASSERT_NULL(op_write(9, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_NULL(create_ttim(9, OWN_TTIM_OP_TICK, 30, 0));
  host_ms(35);
  TEST_ASSERT_EQUAL_UINT32(1, ttim_seen[9].ticks);
  TEST_ASSERT_EQUAL_UINT8(sys_device_gen(9), ttim_seen[9].gen);
}
