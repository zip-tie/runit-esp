/**
 * @file test_call.c
 * @brief A call (sys_device.md "A call"): the payload and the answer, the checks and the errors' wrapping, a suspended
 *        device, LOCAL ops and commands, a call inside an op (caller, self, reentry), the device's lock and its
 *        timeout, and the NOLOCK ops REMOVE waits for.
 */
#include "devtest.h"

void setUp(void) {
  dev_setup();
}

void tearDown(void) {
  dev_teardown();
}

/* ---- payload, answer, checks ------------------------------------------------------------------------------------ */

void test_a_write_reaches_the_driver_with_its_payload_and_a_read_answers_it(void) {
  mk(3);

  TEST_ASSERT_NULL(level_w(3, 1, 700));

  TEST_ASSERT_EQUAL_STRING("C3 W3 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT16(700, tspy_seen[3].v);
  TEST_ASSERT_EQUAL_UINT8(1, tspy_seen[3].ch);
  TEST_ASSERT_EQUAL_UINT16(700, level_of(3, 1));
  TEST_ASSERT_EQUAL_UINT16(0, level_of(3, 0));
}

void test_a_write_without_args_reaches_an_op_that_takes_none(void) {
  mk(3);

  TEST_ASSERT_NULL(op_write(3, OWN_TDEV_OP_PLAIN));

  TEST_ASSERT_EQUAL_STRING("C3 P3 ", tspy_trace);
}

void test_read_of_an_answer_of_another_size_is_bad_len_and_not_wrapped(void) {
  mk(3);
  const tc_ch_t key = {.ch = 0};
  uint8_t got[2];

  err_h e = sys_device_read(3, TC_OP_LEVEL, &key, sizeof key, got, sizeof got);

  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_OUT_FULL, err_tag(unwrap(e, 3, TC_OP_LEVEL, CMD_DIR_READ))); /* 3 B into 2 */
  err_free(e);
  uint8_t more[4];
  e = sys_device_read(3, TC_OP_LEVEL, &key, sizeof key, more, sizeof more);
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(sizeof(tc_level_t), ERR_DATA(e, ERR_CMD_BAD_LEN)->got);
  TEST_ASSERT_EQUAL_UINT16(sizeof more, ERR_DATA(e, ERR_CMD_BAD_LEN)->need);
  err_free(e);
}

void test_a_payload_of_another_size_is_bad_len_in_the_device_and_the_op(void) {
  mk(3);
  const uint8_t two[2] = {0};

  assert_call_err(ERR_CMD_BAD_LEN, sys_device_write(3, TC_OP_LEVEL, two, sizeof two), 3, TC_OP_LEVEL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_STRING("C3 ", tspy_trace);
}

void test_an_ops_error_is_wrapped_in_the_op_and_then_in_the_device(void) {
  mk(3);
  tspy_fail[3] = FAIL_LEVEL;

  err_h e = level_w(3, 0, 1);

  const err_h cause = unwrap(e, 3, TC_OP_LEVEL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(cause, ERR_T_LOW)->a);
  TEST_ASSERT_NULL(err_cause(cause));
  err_free(e);
}

void test_a_call_of_a_free_id_is_not_found(void) {
  err_h e = level_w(4, 0, 1);

  const err_h cause = unwrap(e, 4, TC_OP_LEVEL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_NOT_FOUND, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(4, ERR_DATA(cause, ERR_DEV_NOT_FOUND)->id);
  err_free(e);
}

void test_a_call_past_the_table_is_a_bad_id(void) {
  err_h e = level_w(NONE, 0, 1);

  const err_h cause = unwrap(e, NONE, TC_OP_LEVEL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_ID, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(NONE, ERR_DATA(cause, ERR_DEV_BAD_ID)->id);
  err_free(e);
}

void test_an_op_the_type_does_not_have_and_a_side_it_has_not_are_unknown_ops(void) {
  mk(3);
  const uint16_t missing = SYS_DEVICE_OP(TC_ID, 0x20);

  err_h e = op_write(3, missing);
  const err_h cause = unwrap(e, 3, missing, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_UNKNOWN_OP, err_tag(cause));
  TEST_ASSERT_EQUAL_HEX16(missing, ERR_DATA(cause, ERR_DEV_UNKNOWN_OP)->op);
  err_free(e);
  uint8_t v;
  assert_call_err(ERR_DEV_UNKNOWN_OP, sys_device_read(3, TC_OP_ALWAYS, NULL, 0, &v, 1), 3, TC_OP_ALWAYS,
                  CMD_DIR_READ);
  const tc_byte_t b = {.v = 1};
  assert_call_err(ERR_DEV_UNKNOWN_OP, sys_device_write(3, TC_OP_DIRECT, &b, sizeof b), 3, TC_OP_DIRECT,
                  CMD_DIR_WRITE);
  const uint16_t of_contract_0 = SYS_DEVICE_OP(0x00, 0x01); /* no interceptor in this file: none is asked */
  assert_call_err(ERR_DEV_UNKNOWN_OP, op_write(3, of_contract_0), 3, of_contract_0, CMD_DIR_WRITE);
}

void test_a_call_with_no_answer_wanted_gives_the_handler_a_buffer_that_holds_nothing(void) {
  mk(3);
  const tc_ch_t key = {.ch = 0};

  err_h e = sys_device_call(3, CMD_DIR_READ, TC_OP_LEVEL, (cmd_in_t){.data = (const uint8_t*)&key, .len = 1}, NULL);

  assert_call_err(ERR_CMD_OUT_FULL, e, 3, TC_OP_LEVEL, CMD_DIR_READ);
}

/* ---- a suspended device ----------------------------------------------------------------------------------------- */

void test_a_suspended_device_refuses_a_write_and_answers_a_read(void) {
  mk(3);
  TEST_ASSERT_NULL(level_w(3, 0, 40));
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  tspy_trace[0] = '\0';

  err_h e = level_w(3, 0, 41);

  const err_h cause = unwrap(e, 3, TC_OP_LEVEL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SUSPENDED, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(cause, ERR_DEV_SUSPENDED)->id);
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  TEST_ASSERT_EQUAL_UINT16(40, level_of(3, 0));
  TEST_ASSERT_TRUE(tspy_seen[3].suspended); /* the read saw it */
}

void test_an_always_write_runs_while_suspended_and_sees_it(void) {
  mk(3);
  const tc_byte_t b = {.v = 5};
  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(3, TC, OP_ALWAYS, &b));
  TEST_ASSERT_FALSE(tspy_seen[3].suspended);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(3, TC, OP_ALWAYS, &b));

  TEST_ASSERT_EQUAL_STRING("C3 A3 S3 A3 ", tspy_trace);
  TEST_ASSERT_TRUE(tspy_seen[3].suspended);
  TEST_ASSERT_EQUAL_UINT16(5, tspy_seen[3].v);
}

void test_outside_an_op_there_is_no_self_no_caller_and_nothing_suspended(void) {
  mk(3);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_EQUAL_UINT8(NONE, sys_device_self());
  TEST_ASSERT_EQUAL_UINT8(NONE, sys_device_caller());
  TEST_ASSERT_FALSE(sys_device_self_suspended());
}

/* ---- LOCAL ops and commands ------------------------------------------------------------------------------------- */

void test_a_local_op_runs_for_c_and_is_refused_to_a_command(void) {
  mk(3);
  uint32_t seen = 0;
  const tc_ptr_t args = {.p = &seen};

  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(3, TC, OP_LOCAL, &args));
  TEST_ASSERT_EQUAL_UINT32(3, seen);

  seen = 0;
  err_h e = sys_device_call_routed(3, CMD_DIR_WRITE, TC_OP_LOCAL,
                                   (cmd_in_t){.data = (const uint8_t*)&args, .len = sizeof args}, NULL);
  const err_h cause = unwrap(e, 3, TC_OP_LOCAL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_LOCAL_OP, err_tag(cause));
  TEST_ASSERT_EQUAL_HEX16(TC_OP_LOCAL, ERR_DATA(cause, ERR_DEV_LOCAL_OP)->op);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, seen);
}

void test_a_command_runs_an_op_that_is_not_local(void) {
  mk(3);
  const tc_level_t args = {.ch = 1, .v = 300};

  TEST_ASSERT_NULL(sys_device_call_routed(3, CMD_DIR_WRITE, TC_OP_LEVEL,
                                          (cmd_in_t){.data = (const uint8_t*)&args, .len = sizeof args}, NULL));

  TEST_ASSERT_EQUAL_UINT16(300, level_of(3, 1));
}

/* ---- a call inside an op ---------------------------------------------------------------------------------------- */

/** @brief Makes device `by` call `target` on `dir` with `op` and the bytes given; `out` gets the answer. */
static err_h call_via(uint8_t by, uint8_t target, cmd_dir_e dir, uint16_t op, const void* data, uint8_t len,
                      cmd_out_t* out) {
  tc_call_t args = {.target = target, .dir = dir, .op = op, .len = len};
  memcpy(args.data, data, len);
  return sys_device_call(by, CMD_DIR_WRITE, TC_OP_CALL, (cmd_in_t){.data = (const uint8_t*)&args, .len = sizeof args},
                         out);
}

void test_a_call_inside_an_op_runs_as_the_device_it_reaches_and_sees_the_caller(void) {
  mk(3);
  mk(4);
  const tc_level_t level = {.ch = 0, .v = 9};

  TEST_ASSERT_NULL(call_via(3, 4, CMD_DIR_WRITE, TC_OP_LEVEL, &level, sizeof level, NULL));

  TEST_ASSERT_EQUAL_UINT8(3, tspy_seen[3].self);
  TEST_ASSERT_EQUAL_UINT8(NONE, tspy_seen[3].caller);
  TEST_ASSERT_EQUAL_UINT8(4, tspy_seen[4].self);
  TEST_ASSERT_EQUAL_UINT8(3, tspy_seen[4].caller);
  TEST_ASSERT_EQUAL_UINT16(9, level_of(4, 0));
  TEST_ASSERT_EQUAL_UINT8(NONE, sys_device_self()); /* both frames are gone */
}

void test_a_read_inside_an_op_answers_into_the_outer_callers_buffer(void) {
  mk(3);
  mk(4);
  TEST_ASSERT_NULL(level_w(4, 1, 77));
  const tc_ch_t key = {.ch = 1};
  tc_level_t got = {0};
  cmd_out_t out = {.data = (uint8_t*)&got, .cap = sizeof got, .len = 0};

  TEST_ASSERT_NULL(call_via(3, 4, CMD_DIR_READ, TC_OP_LEVEL, &key, sizeof key, &out));

  TEST_ASSERT_EQUAL_UINT32(sizeof got, out.len);
  TEST_ASSERT_EQUAL_UINT8(1, got.ch);
  TEST_ASSERT_EQUAL_UINT16(77, got.v);
}

void test_a_device_that_calls_itself_inside_its_op_is_reentry(void) {
  mk(3);
  const tc_level_t level = {.ch = 0, .v = 9};

  err_h e = call_via(3, 3, CMD_DIR_WRITE, TC_OP_LEVEL, &level, sizeof level, NULL);

  const err_h inner = unwrap(e, 3, TC_OP_CALL, CMD_DIR_WRITE);
  const err_h cause = unwrap(inner, 3, TC_OP_LEVEL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_REENTRY, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(cause, ERR_DEV_REENTRY)->id);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT16(0, level_of(3, 0));
}

void test_an_error_of_a_nested_call_is_wrapped_by_each_device_on_the_way(void) {
  mk(3);
  mk(4);
  tspy_fail[4] = FAIL_LEVEL;
  const tc_level_t level = {.ch = 0, .v = 9};

  err_h e = call_via(3, 4, CMD_DIR_WRITE, TC_OP_LEVEL, &level, sizeof level, NULL);

  const err_h inner = unwrap(e, 3, TC_OP_CALL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_UINT8(4, ERR_DATA(unwrap(inner, 4, TC_OP_LEVEL, CMD_DIR_WRITE), ERR_T_LOW)->a);
  err_free(e);
}

void test_a_call_in_create_runs_as_the_device_being_created(void) {
  mk(4);

  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, NONE, NONE, 4)));

  TEST_ASSERT_EQUAL_UINT8(3, tspy_seen[4].caller);
  TEST_ASSERT_EQUAL_UINT16(3, level_of(4, 0));
}

/* ---- the lock --------------------------------------------------------------------------------------------------- */

void test_a_call_waits_for_the_lock_another_task_holds_and_runs_after_it(void) {
  mk(3);
  job_t hold = {.id = 3, .op = TC_OP_HOLD, .ms = CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS / 2};
  start_job(&hold);
  const uint64_t t0 = host_now_ms();

  TEST_ASSERT_NULL(level_w(3, 0, 5));

  TEST_ASSERT_TRUE(hold.done);
  TEST_ASSERT_NULL(hold.err);
  TEST_ASSERT_EQUAL_STRING("C3 H3 W3 ", tspy_trace);
  TEST_ASSERT_UINT64_WITHIN(20, CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS / 2, host_now_ms() - t0);
}

void test_a_call_that_waits_past_the_timeout_is_busy_with_the_op_that_holds_the_lock(void) {
  mk(3);
  job_t hold = {.id = 3, .op = TC_OP_HOLD, .ms = CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS * 2};
  start_job(&hold);
  const uint64_t t0 = host_now_ms();

  err_h e = level_w(3, 0, 5);

  TEST_ASSERT_UINT64_WITHIN(20, CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS, host_now_ms() - t0);
  const err_h cause = unwrap(e, 3, TC_OP_LEVEL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BUSY, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(cause, ERR_DEV_BUSY)->id);
  TEST_ASSERT_EQUAL_HEX16(TC_OP_HOLD, ERR_DATA(cause, ERR_DEV_BUSY)->op);
  err_free(e);
  TEST_ASSERT_FALSE(hold.done);
  host_ms(CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS * 2);
  TEST_ASSERT_TRUE(hold.done);
  TEST_ASSERT_EQUAL_STRING("C3 H3 ", tspy_trace);
}

void test_a_lock_another_device_holds_does_not_hold_up_this_one(void) {
  mk(3);
  mk(4);
  job_t hold = {.id = 3, .op = TC_OP_HOLD, .ms = 200};
  start_job(&hold);
  const uint64_t t0 = host_now_ms();

  TEST_ASSERT_NULL(level_w(4, 0, 5));

  TEST_ASSERT_EQUAL_UINT64(t0, host_now_ms());
  host_ms(250);
}

/* ---- NOLOCK ops ------------------------------------------------------------------------------------------------- */

void test_a_nolock_op_runs_without_the_lock_so_a_locked_op_runs_meanwhile(void) {
  mk(3);
  job_t slow = {.id = 3, .op = TC_OP_SLOW, .ms = 200};
  start_job(&slow);
  const uint64_t t0 = host_now_ms();

  TEST_ASSERT_NULL(level_w(3, 0, 5));

  TEST_ASSERT_EQUAL_UINT64(t0, host_now_ms());
  TEST_ASSERT_FALSE(slow.done);
  TEST_ASSERT_EQUAL_UINT16(5, tspy_seen[3].v); /* the write ran while the slow op waits */
  host_ms(250);
  TEST_ASSERT_TRUE(slow.done);
  TEST_ASSERT_NULL(slow.err);
  TEST_ASSERT_EQUAL_STRING("C3 W3 N3 ", tspy_trace);
}

void test_two_nolock_calls_of_one_device_run_side_by_side(void) {
  mk(3);
  job_t a = {.id = 3, .op = TC_OP_SLOW, .ms = 100};
  job_t b = {.id = 3, .op = TC_OP_SLOW, .ms = 100};
  start_job(&a);
  start_job(&b);

  host_ms(110);

  TEST_ASSERT_TRUE(a.done);
  TEST_ASSERT_TRUE(b.done);
}

void test_remove_waits_for_the_nolock_calls_in_flight_before_it_suspends(void) {
  mk(3);
  job_t slow = {.id = 3, .op = TC_OP_SLOW, .ms = 200};
  start_job(&slow);
  const uint64_t t0 = host_now_ms();

  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_TRUE(slow.done);
  TEST_ASSERT_EQUAL_STRING("C3 N3 S3 ", tspy_trace);
  TEST_ASSERT_UINT64_WITHIN(20, 200, host_now_ms() - t0);
  TEST_ASSERT_FALSE(exists(3));
}

void test_a_nolock_call_that_ended_leaves_nothing_in_flight(void) {
  mk(3);
  const tc_ms_t args = {.ms = 0};
  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(3, TC, OP_SLOW, &args));
  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(3, TC, OP_SLOW, &args));
  const uint64_t t0 = host_now_ms();

  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_EQUAL_UINT64(t0, host_now_ms());
}

void test_a_nolock_write_of_a_suspended_device_is_refused_and_counts_nothing_in_flight(void) {
  mk(3);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  const tc_ms_t args = {.ms = 50};

  assert_call_err(ERR_DEV_SUSPENDED, SYS_DEVICE_WRITE(3, TC, OP_SLOW, &args), 3, TC_OP_SLOW, CMD_DIR_WRITE);

  const uint64_t t0 = host_now_ms();
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_UINT64(t0, host_now_ms());
  TEST_ASSERT_EQUAL_STRING("C3 S3 ", tspy_trace);
}

void test_a_nolock_op_that_fails_gives_its_error_and_leaves_nothing_in_flight(void) {
  mk(3);
  tspy_fail[3] = FAIL_LEVEL;
  const tc_ms_t args = {.ms = 0};

  err_h e = SYS_DEVICE_WRITE(3, TC, OP_SLOW, &args);

  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(unwrap(e, 3, TC_OP_SLOW, CMD_DIR_WRITE), ERR_T_LOW)->a);
  err_free(e);
  const uint64_t t0 = host_now_ms();
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_UINT64(t0, host_now_ms());
}

void test_a_nolock_op_runs_as_its_device_and_sees_its_caller(void) {
  mk(3);
  mk(4);
  const tc_ms_t ms = {.ms = 0};

  TEST_ASSERT_NULL(call_via(4, 3, CMD_DIR_WRITE, TC_OP_SLOW, &ms, sizeof ms, NULL));

  TEST_ASSERT_EQUAL_UINT8(3, tspy_seen[3].self);
  TEST_ASSERT_EQUAL_UINT8(4, tspy_seen[3].caller);
}
