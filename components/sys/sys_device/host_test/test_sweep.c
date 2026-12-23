/**
 * @file test_sweep.c
 * @brief A sweep, one op on every device (sys_device.md "Sweeps"): the order of the uses, best effort with the first
 *        error, one event for the sweep, the devices REMOVE and RESET leave, and the safe-state gate of SUSPEND.
 */
#include "devtest.h"

void setUp(void) {
  dev_setup();
}

void tearDown(void) {
  sys_device_safe_set(false);
  dev_teardown();
}

/** @brief 3 uses 4, 4 uses 5, 6 uses nothing. */
static void make_chain(void) {
  mk(5);
  mk(6);
  TEST_ASSERT_NULL(create_tdev(4, tcfg(0, 5, NONE, NONE)));
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 4, NONE, NONE)));
  tspy_trace[0] = '\0';
  host_events_clear(&s_dev_events);
}

void test_suspend_sweeps_a_device_before_the_ones_it_uses_and_resume_the_other_way(void) {
  make_chain();

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND));
  TEST_ASSERT_EQUAL_STRING("S3 S6 S4 S5 ", tspy_trace);
  tspy_trace[0] = '\0';
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESUME));
  TEST_ASSERT_EQUAL_STRING("R5 R4 R6 R3 ", tspy_trace);
}

void test_the_order_starts_from_device_0_when_only_it_is_used_by_none(void) {
  mk(1);
  TEST_ASSERT_NULL(create_tdev(2, tcfg(0, 1, NONE, NONE)));
  TEST_ASSERT_NULL(create_tdev(0, tcfg(0, 2, NONE, NONE))); /* 0 uses 2 uses 1 */
  tspy_trace[0] = '\0';

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND));
  TEST_ASSERT_EQUAL_STRING("S0 S2 S1 ", tspy_trace);
  tspy_trace[0] = '\0';
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESUME));
  TEST_ASSERT_EQUAL_STRING("R1 R2 R0 ", tspy_trace);
}

void test_a_sweep_tells_of_itself_once_after_every_device(void) {
  make_chain();

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_EQUAL_UINT32(1, s_dev_events.count);
  TEST_ASSERT_EQUAL_HEX32(SYS_DEVICE_EV_SUSPENDED, host_event(&s_dev_events, 0)->key.tag);
  TEST_ASSERT_EQUAL_UINT16(NONE, host_event(&s_dev_events, 0)->key.source);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(5).suspended);
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESUME));
  TEST_ASSERT_EQUAL_UINT32(2, s_dev_events.count);
  TEST_ASSERT_EQUAL_HEX32(SYS_DEVICE_EV_RESUMED, host_event(&s_dev_events, 1)->key.tag);
  TEST_ASSERT_EQUAL_UINT16(NONE, host_event(&s_dev_events, 1)->key.source);
}

void test_a_sweep_of_no_device_still_tells_of_itself(void) {
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_SUSPENDED, NONE));
}

static uint32_t s_suspended_at_event;

/** @brief Counts the devices suspended when the sweep's event comes. */
static void count_suspended(const sys_event_t* e) {
  if (e->key.tag != SYS_DEVICE_EV_SUSPENDED) {
    return;
  }
  for (uint8_t id = 3; id <= 6; id++) {
    s_suspended_at_event += info_of(id).suspended;
  }
}

void test_the_sweeps_event_comes_once_the_last_device_is_done(void) {
  make_chain();
  s_suspended_at_event = 0;
  s_dev_events.then = count_suspended;

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_EQUAL_UINT32(4, s_suspended_at_event); /* and a listener may call the devices */
}

void test_the_remove_sweep_takes_the_users_first_and_tells_each_removed(void) {
  make_chain();

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE));
  host_idle(); /* the events the sweep's hold had no room for come from the event task */

  TEST_ASSERT_EQUAL_STRING("S3 S6 S4 S5 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT32(4, s_dev_events.count);
  for (uint8_t id = 3; id <= 6; id++) {
    TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_REMOVED, id));
    TEST_ASSERT_FALSE(exists(id));
  }
  TEST_ASSERT_EQUAL_UINT32(0, evs_of(SYS_DEVICE_EV_REMOVED, NONE));
}

void test_the_remove_sweep_leaves_a_device_made_to_be_kept_which_its_own_remove_takes(void) {
  mk(3);
  const tdev_cfg_t cfg = TDEV_CFG();
  uint8_t frame[SYS_DEVICE_CREATE_HDR + sizeof(cfg)] = {(uint8_t)TDEV_TYPE_ID, (uint8_t)(TDEV_TYPE_ID >> 8),
                                                        SYS_DEVICE_CREATE_KEEP};
  memcpy(frame + SYS_DEVICE_CREATE_HDR, &cfg, sizeof(cfg));
  const cmd_in_t in = {frame, sizeof(frame)};
  TEST_ASSERT_NULL(sys_device_call(4, CMD_DIR_WRITE, CONTRACT_SYS_DEVICE_OP_CREATE, in, NULL));

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_FALSE(exists(3));
  TEST_ASSERT_TRUE(exists(4));
  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_FALSE(exists(4));
}

void test_the_reset_sweep_skips_a_type_without_reset(void) {
  mk(3);
  mk_plain(4, 0);
  mk(5);
  tspy_trace[0] = '\0';

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESET));

  TEST_ASSERT_EQUAL_STRING("X3 X5 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT32(1, s_dev_events.count - 3); /* after the three CREATED */
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_RESET, NONE));
  TEST_ASSERT_EQUAL_UINT32(0, evs_of(SYS_DEVICE_EV_RESET, 3));
}

void test_the_reset_sweep_asks_a_device_for_its_reset_under_its_lock(void) {
  mk(3);

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESET));

  TEST_ASSERT_FALSE(tspy_seen[3].unlocked);
}

void test_a_sweep_passes_by_a_device_removed_since_it_started(void) {
  mk(3);
  mk_plain(5, 0);
  tspy_suspend_ms = 20;
  job_t sweep = {.sweep = true, .op = CONTRACT_SYS_DEVICE_OP_SUSPEND};
  (void)start_job(&sweep);

  TEST_ASSERT_NULL(op_write(5, CONTRACT_SYS_DEVICE_OP_REMOVE));
  host_ms(30);

  TEST_ASSERT_TRUE(sweep.done);
  TEST_ASSERT_NULL(sweep.err);
}

void test_a_sweep_tries_every_device_returns_the_first_error_and_reports_the_rest(void) {
  make_chain();
  tspy_fail[6] = FAIL_SUSPEND;
  tspy_fail[5] = FAIL_SUSPEND;

  err_h e = sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND);

  TEST_ASSERT_EQUAL_STRING("S3 S6 S4 S5 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT8(6, ERR_DATA(unwrap(e, 6, CONTRACT_SYS_DEVICE_OP_SUSPEND, CMD_DIR_WRITE), ERR_T_LOW)->a);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_ID, err_tag(host_report(0)));
  TEST_ASSERT_EQUAL_UINT8(5, HOST_REPORT_DATA(0, ERR_DEV_ID)->id);
  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_root_tag(host_report(0)));
  for (uint8_t id = 3; id <= 6; id++) {
    TEST_ASSERT_EQUAL_UINT8(1, info_of(id).suspended);
  }
}

void test_a_sweep_whose_first_device_fails_returns_that_error(void) {
  make_chain();
  tspy_fail[3] = FAIL_SUSPEND;

  err_h e = sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND);

  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(unwrap(e, 3, CONTRACT_SYS_DEVICE_OP_SUSPEND, CMD_DIR_WRITE), ERR_T_LOW)->a);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_a_sweep_goes_past_a_device_whose_lock_is_not_free_in_time(void) {
  mk(3);
  mk(4);
  job_t hold = {.id = 3, .op = TC_OP_HOLD, .ms = CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS * 2};
  start_job(&hold);
  tspy_trace[0] = '\0';

  err_h e = sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND);

  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BUSY, err_tag(unwrap(e, 3, CONTRACT_SYS_DEVICE_OP_SUSPEND, CMD_DIR_WRITE)));
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("S4 ", tspy_trace);
  host_ms(CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS * 2);
}

void test_a_sweep_of_another_op_is_an_unknown_op(void) {
  mk(3);
  const uint16_t ops[] = {CONTRACT_SYS_DEVICE_OP_INFO, CONTRACT_SYS_DEVICE_OP_CREATE, TC_OP_LEVEL};
  for (uint32_t i = 0; i < 3; i++) {
    err_h e = sys_device_sweep(ops[i]);
    TEST_ASSERT_EQUAL_HEX32(ERR_DEV_UNKNOWN_OP, err_tag(e));
    TEST_ASSERT_EQUAL_HEX16(ops[i], ERR_DATA(e, ERR_DEV_UNKNOWN_OP)->op);
    err_free(e);
  }
  TEST_ASSERT_EQUAL_UINT32(1, s_dev_events.count); /* 3's CREATED */
}

/* ---- the safe-state gate ---------------------------------------------------------------------------------------- */

void test_while_a_suspend_sweep_runs_a_write_from_no_device_is_refused_on_every_device(void) {
  mk(3);
  mk(6);
  TEST_ASSERT_NULL(level_w(6, 0, 11));
  tspy_suspend_ms = 50;
  job_t sweep = {.op = CONTRACT_SYS_DEVICE_OP_SUSPEND, .sweep = true};
  start_job(&sweep); /* in 3's suspend() now: 6 is not suspended yet */
  TEST_ASSERT_EQUAL_UINT8(0, info_of(6).suspended);

  assert_call_err(ERR_DEV_SUSPENDED, level_w(6, 0, 12), 6, TC_OP_LEVEL, CMD_DIR_WRITE);
  assert_call_err(ERR_DEV_SUSPENDED, create_tdev(9, TDEV_CFG()), 9, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  err_h e = create_remote(9, TDEV_TYPE_ID, 2, 1, SYS_DEVICE_REMOTE_WIRED);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SUSPENDED, err_tag(unwrap(e, 9, CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE,
                                                           CMD_DIR_WRITE)));
  TEST_ASSERT_EQUAL_UINT8(9, ERR_DATA(unwrap(e, 9, CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, CMD_DIR_WRITE),
                                      ERR_DEV_SUSPENDED)->id);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT16(11, level_of(6, 0)); /* a read passes */
  const tc_byte_t b = {.v = 1};
  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(6, TC, OP_ALWAYS, &b));
  TEST_ASSERT_NULL(op_write(6, CONTRACT_SYS_DEVICE_OP_SUSPEND)); /* a registry op is no output */
  TEST_ASSERT_NULL(op_write(6, CONTRACT_SYS_DEVICE_OP_RESUME));

  host_ms(200);
  TEST_ASSERT_TRUE(sweep.done);
  TEST_ASSERT_NULL(sweep.err);
}

void test_the_gate_is_open_again_once_the_sweep_ends(void) {
  mk(3);
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND));

  mk(9);

  TEST_ASSERT_NULL(level_w(9, 0, 1));
}

void test_the_gate_is_open_again_after_a_suspend_sweep_that_failed(void) {
  mk(3);
  tspy_fail[3] = FAIL_SUSPEND;
  err_free(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND));

  mk(9);
}

void test_the_other_sweeps_close_no_gate(void) {
  mk(3);
  mk(6);
  job_t hold = {.id = 3, .op = TC_OP_HOLD, .ms = 50};
  start_job(&hold);
  job_t sweep = {.op = CONTRACT_SYS_DEVICE_OP_RESET, .sweep = true};
  start_job(&sweep); /* waits for the lock of 3, its first device */

  TEST_ASSERT_NULL(level_w(6, 0, 12));
  TEST_ASSERT_NULL(create_tdev(9, TDEV_CFG()));

  host_ms(100);
  TEST_ASSERT_TRUE(sweep.done);
  TEST_ASSERT_NULL(sweep.err);
  TEST_ASSERT_EQUAL_UINT16(0, level_of(6, 0)); /* reset after the write */
}

void test_a_devices_suspend_may_still_write_the_devices_it_uses(void) {
  mk(6);
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 6, NONE, NONE)));
  tspy_suspend_calls[3] = 6;

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_NULL(tspy_suspend_call_err[3]); /* the gate lets a device's own call through */
  TEST_ASSERT_EQUAL_UINT16(1, level_of(6, 0));
}

/* ---- the safe state's latch -------------------------------------------------------------------------------------- */

void test_latched_every_way_to_start_a_device_is_refused_until_let_go(void) {
  mk(3);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  mk(6);
  sys_device_safe_set(true);

  assert_call_err(ERR_DEV_SAFE_STATE, level_w(6, 0, 12), 6, TC_OP_LEVEL, CMD_DIR_WRITE);
  assert_call_err(ERR_DEV_SAFE_STATE, level_w(3, 0, 12), 3, TC_OP_LEVEL, CMD_DIR_WRITE);
  assert_call_err(ERR_DEV_SAFE_STATE, create_tdev(9, TDEV_CFG()), 9, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  assert_call_err(ERR_DEV_SAFE_STATE, op_write(3, CONTRACT_SYS_DEVICE_OP_RESUME), 3, CONTRACT_SYS_DEVICE_OP_RESUME,
                  CMD_DIR_WRITE); /* no exception for one device */
  err_h e = sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESUME);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SAFE_STATE, err_tag(e));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).suspended);
  const tc_byte_t b = {.v = 1};
  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(6, TC, OP_ALWAYS, &b));
  TEST_ASSERT_EQUAL_UINT16(0, level_of(6, 0));

  sys_device_safe_set(false);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_RESUME));
  TEST_ASSERT_NULL(level_w(3, 0, 12));
}

void test_a_device_resuming_when_the_latch_comes_goes_back_to_suspended(void) {
  mk(3);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  tspy_resume_latches = true;

  assert_call_err(ERR_DEV_SAFE_STATE, op_write(3, CONTRACT_SYS_DEVICE_OP_RESUME), 3, CONTRACT_SYS_DEVICE_OP_RESUME,
                  CMD_DIR_WRITE);

  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).suspended);
}

void test_a_device_being_made_when_the_latch_comes_is_made_suspended(void) {
  tspy_create_latches = true;
  TEST_ASSERT_NULL(create_tdev(3, TDEV_CFG()));

  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).suspended);
}

void test_finish_suspends_what_is_left_and_never_waits_for_a_busy_device(void) {
  mk(3);
  mk(4);
  job_t hold = {.id = 3, .op = TC_OP_HOLD, .ms = 50};
  start_job(&hold);
  sys_device_safe_set(true);
  const TickType_t start = xTaskGetTickCount();

  sys_device_safe_finish();
  TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount() - start);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(4).suspended);
  TEST_ASSERT_FALSE(sys_device_all_suspended());

  host_ms(60);
  sys_device_safe_finish();
  TEST_ASSERT_TRUE(sys_device_all_suspended());
}

/* ---- the board's own devices: kept for the rest of the file, so last --------------------------------------------- */

void test_the_remove_sweep_leaves_a_system_device(void) {
  const tdev_cfg_t cfg = TDEV_CFG();
  TEST_ASSERT_NULL(sys_device_create_system(62, TDEV_TYPE_ID, &cfg, sizeof cfg));
  s_kept++;
  mk(3);
  tspy_trace[0] = '\0';

  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_EQUAL_STRING("S3 ", tspy_trace);
  TEST_ASSERT_TRUE(exists(62));
  TEST_ASSERT_FALSE(exists(3));
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND)); /* the other sweeps take it */
  TEST_ASSERT_EQUAL_UINT8(1, info_of(62).suspended);
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESUME));
}
