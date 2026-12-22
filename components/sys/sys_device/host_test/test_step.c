/**
 * @file test_step.c
 * @brief A step (sys_device_step) and a delivery (sys_device_deliver) (sys_device.md "Steps and deliveries"): each for
 *        one device of one generation; a step only when the device takes it now, a delivery waiting for the lock and
 *        running on a suspended device when its op is ALWAYS.
 */
#include "host_err.h"
#include "devtest.h"

void setUp(void) {
  dev_setup();
}

void tearDown(void) {
  dev_teardown();
}

/* ---- steps ------------------------------------------------------------------------------------------------------ */

void test_a_step_runs_the_devices_own_op_as_the_device(void) {
  mk(3);

  TEST_ASSERT_NULL(sys_device_step(3, sys_device_gen(3), OWN_TDEV_OP_TICK));

  TEST_ASSERT_EQUAL_STRING("C3 T3 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT8(3, tspy_seen[3].self);
  TEST_ASSERT_EQUAL_UINT8(NONE, tspy_seen[3].caller);
}

void test_a_step_whose_op_fails_gives_the_error_wrapped_like_a_call(void) {
  mk(3);
  tspy_fail[3] = FAIL_LEVEL;

  err_h e = sys_device_step(3, sys_device_gen(3), OWN_TDEV_OP_TICK);

  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(unwrap(e, 3, OWN_TDEV_OP_TICK, CMD_DIR_WRITE), ERR_T_LOW)->a);
  err_free(e);
}

void test_a_step_of_another_generation_is_skipped(void) {
  mk(3);
  const uint8_t gen = sys_device_gen(3);

  TEST_ASSERT_NULL(sys_device_step(3, (uint8_t)(gen + 1u), OWN_TDEV_OP_TICK));
  TEST_ASSERT_NULL(sys_device_step(3, (uint8_t)(gen - 1u), OWN_TDEV_OP_TICK));

  TEST_ASSERT_EQUAL_STRING("C3 ", tspy_trace);
}

void test_a_step_of_a_device_gone_or_replaced_is_skipped(void) {
  mk(3);
  const uint8_t old = sys_device_gen(3);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_NULL(sys_device_step(3, old, OWN_TDEV_OP_TICK));
  mk(3);
  TEST_ASSERT_NULL(sys_device_step(3, old, OWN_TDEV_OP_TICK));

  TEST_ASSERT_EQUAL_STRING("C3 S3 C3 ", tspy_trace);
}

void test_a_step_of_a_suspended_device_is_skipped(void) {
  mk(3);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_NULL(sys_device_step(3, sys_device_gen(3), OWN_TDEV_OP_TICK));

  TEST_ASSERT_EQUAL_STRING("C3 S3 ", tspy_trace);
}

void test_a_step_of_a_device_whose_lock_is_held_is_skipped_at_once(void) {
  mk(3);
  job_t hold = {.id = 3, .op = TC_OP_HOLD, .ms = 100};
  start_job(&hold);
  const uint64_t t0 = host_now_ms();

  TEST_ASSERT_NULL(sys_device_step(3, sys_device_gen(3), OWN_TDEV_OP_TICK));

  TEST_ASSERT_EQUAL_UINT64(t0, host_now_ms());
  TEST_ASSERT_EQUAL_STRING("C3 H3 ", tspy_trace);
  host_ms(150);
  TEST_ASSERT_NULL(sys_device_step(3, sys_device_gen(3), OWN_TDEV_OP_TICK)); /* the next one runs */
  TEST_ASSERT_EQUAL_STRING("C3 H3 T3 ", tspy_trace);
}

void test_a_step_during_a_suspend_sweep_is_skipped_on_a_device_not_reached_yet(void) {
  mk(3);
  mk(6);
  tspy_suspend_ms = 50;
  job_t sweep = {.op = CONTRACT_SYS_DEVICE_OP_SUSPEND, .sweep = true};
  start_job(&sweep);
  tspy_trace[0] = '\0';

  TEST_ASSERT_NULL(sys_device_step(6, sys_device_gen(6), OWN_TDEV_OP_TICK));

  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  host_ms(200);
  TEST_ASSERT_TRUE(sweep.done);
}

/** @brief Makes device `by` step `target`'s TICK inside its CALL op. */
static err_h step_via(uint8_t by, uint8_t target) {
  const tc_call_t args = {.target = target, .dir = TC_CALL_STEP, .op = OWN_TDEV_OP_TICK, .len = 0};
  return SYS_DEVICE_WRITE(by, TC, OP_CALL, &args);
}

void test_a_step_inside_an_op_of_its_own_device_finds_the_lock_taken_and_is_skipped(void) {
  mk(3);

  TEST_ASSERT_NULL(step_via(3, 3));

  TEST_ASSERT_EQUAL_STRING("C3 ", tspy_trace);
}

void test_a_step_inside_an_op_of_another_device_runs_and_sees_that_caller(void) {
  mk(3);
  mk(4);

  TEST_ASSERT_NULL(step_via(3, 4));

  TEST_ASSERT_EQUAL_STRING("C3 C4 T4 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT8(3, tspy_seen[4].caller);
}

void test_a_step_refuses_a_bad_id_generation_0_and_an_op_not_the_devices_own(void) {
  mk(3);
  const uint8_t gen = sys_device_gen(3);

  err_h e = sys_device_step(SYS_DEVICE_COUNT, gen, OWN_TDEV_OP_TICK);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_ID, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_COUNT, ERR_DATA(e, ERR_DEV_BAD_ID)->id);
  err_free(e);
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_step(3, 0, OWN_TDEV_OP_TICK));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_step(3, gen, TC_OP_HOLD));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_step(3, gen, CONTRACT_SYS_DEVICE_OP_RESET));
  TEST_ASSERT_EQUAL_STRING("C3 ", tspy_trace);
}

void test_a_step_of_an_id_never_used_is_skipped(void) {
  TEST_ASSERT_NULL(sys_device_step(44, 1, OWN_TDEV_OP_TICK));
}

/* ---- deliveries ------------------------------------------------------------------------------------------------- */

void test_a_delivery_runs_the_op_with_its_payload(void) {
  mk(3);
  const tdev_ev_t ev = {.v = 1234};

  TEST_ASSERT_NULL(sys_device_deliver(3, sys_device_gen(3), OWN_TDEV_OP_EVENT, &ev, sizeof ev));

  TEST_ASSERT_EQUAL_STRING("C3 E3 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT16(1234, tspy_seen[3].v);
  TEST_ASSERT_FALSE(tspy_seen[3].suspended);
}

void test_a_delivery_of_a_contracts_op_runs_it(void) {
  mk(3);
  const tc_level_t level = {.ch = 1, .v = 8};

  TEST_ASSERT_NULL(sys_device_deliver(3, sys_device_gen(3), TC_OP_LEVEL, &level, sizeof level));

  TEST_ASSERT_EQUAL_UINT16(8, level_of(3, 1));
}

void test_a_delivery_runs_an_always_op_on_a_suspended_device(void) {
  mk(3);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  const tdev_ev_t ev = {.v = 9};

  TEST_ASSERT_NULL(sys_device_deliver(3, sys_device_gen(3), OWN_TDEV_OP_EVENT, &ev, sizeof ev));

  TEST_ASSERT_EQUAL_STRING("C3 S3 E3 ", tspy_trace);
  TEST_ASSERT_TRUE(tspy_seen[3].suspended);
}

void test_a_delivery_of_another_op_to_a_suspended_device_is_refused(void) {
  mk(3);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));

  assert_call_err(ERR_DEV_SUSPENDED, sys_device_deliver(3, sys_device_gen(3), OWN_TDEV_OP_PLAIN, NULL, 0), 3,
                  OWN_TDEV_OP_PLAIN, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_STRING("C3 S3 ", tspy_trace);
}

void test_a_delivery_of_another_generation_or_to_a_device_gone_is_skipped(void) {
  mk(3);
  const uint8_t old = sys_device_gen(3);
  const tdev_ev_t ev = {.v = 9};
  TEST_ASSERT_NULL(sys_device_deliver(3, (uint8_t)(old + 1u), OWN_TDEV_OP_EVENT, &ev, sizeof ev));
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_NULL(sys_device_deliver(3, old, OWN_TDEV_OP_EVENT, &ev, sizeof ev));
  mk(3);
  TEST_ASSERT_NULL(sys_device_deliver(3, old, OWN_TDEV_OP_EVENT, &ev, sizeof ev));

  TEST_ASSERT_EQUAL_STRING("C3 S3 C3 ", tspy_trace);
}

void test_a_delivery_waits_for_the_lock_another_task_holds(void) {
  mk(3);
  job_t hold = {.id = 3, .op = TC_OP_HOLD, .ms = 50};
  start_job(&hold);
  const tdev_ev_t ev = {.v = 9};
  const uint64_t t0 = host_now_ms();

  TEST_ASSERT_NULL(sys_device_deliver(3, sys_device_gen(3), OWN_TDEV_OP_EVENT, &ev, sizeof ev));

  TEST_ASSERT_UINT64_WITHIN(20, 50, host_now_ms() - t0);
  TEST_ASSERT_EQUAL_STRING("C3 H3 E3 ", tspy_trace);
}

void test_a_delivery_refuses_a_bad_id_generation_0_and_a_registry_op(void) {
  mk(3);
  const uint8_t gen = sys_device_gen(3);

  err_h e = sys_device_deliver(SYS_DEVICE_COUNT, gen, OWN_TDEV_OP_EVENT, NULL, 0);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_ID, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_COUNT, ERR_DATA(e, ERR_DEV_BAD_ID)->id);
  err_free(e);
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_deliver(3, 0, OWN_TDEV_OP_PLAIN, NULL, 0));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_deliver(3, gen, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_deliver(3, gen, CONTRACT_SYS_DEVICE_OP_RESET, NULL, 0));
  TEST_ASSERT_TRUE(exists(3));
  TEST_ASSERT_EQUAL_STRING("C3 ", tspy_trace);
}
