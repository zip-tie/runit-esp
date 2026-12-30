/**
 * @file test_intercept.c
 * @brief A contract's interceptor (sys_device.md "Interceptors"): it sees a call of its contract before the device and
 *        may change what goes on or refuse it; its `done` is told how a call it let through ended. Interceptors are set
 *        at boot and stay: this file sets TI's in its first setUp.
 */
#include "host_err.h"
#include "devtest.h"

/** @brief What the interceptor of TI does: a value over 100 goes on as 100, 999 is refused. */
#define TI_LIMIT  100u
#define TI_REFUSE 999u

typedef struct {
  uint32_t calls;
  uint8_t id;
  cmd_dir_e dir;
  uint16_t op;
  uint16_t v;          /**< The value it got (0 for a read) */
  uint8_t call;        /**< A device whose LEVEL it writes first (NONE: none) */
  err_h call_err;
} seen_take_t;

typedef struct {
  uint32_t calls;
  uint8_t id;
  cmd_dir_e dir;
  uint16_t op;
  uint16_t passed;     /**< The value the device got */
  uint32_t passed_len;
  uint32_t err;        /**< The tag of the call's error, 0 for none */
} seen_done_t;

static seen_take_t s_take;
static seen_done_t s_done;
static uint32_t s_filler_calls;

static err_h take(uint8_t id, cmd_dir_e dir, uint16_t op, cmd_in_t in, cmd_out_t* out) {
  s_take.calls++;
  s_take.id = id;
  s_take.dir = dir;
  s_take.op = op;
  s_take.v = 0;
  if (s_take.call != NONE) {
    err_free(s_take.call_err);
    s_take.call_err = level_w(s_take.call, 0, 66);
  }
  if (dir == CMD_DIR_WRITE && op == TI_OP_BYTE && in.len == 1u && in.data[0] > TI_LIMIT) {
    out->data[0] = TI_LIMIT; /* one byte goes on */
    out->len = 1;
    return NULL;
  }
  if (dir != CMD_DIR_WRITE || in.len != sizeof(ti_value_t)) {
    return NULL;
  }
  ti_value_t v;
  memcpy(&v, in.data, sizeof v);
  s_take.v = v.v;
  if (v.v == TI_REFUSE) {
    return ERR_NEW(ERR_T_LOW, .a = 99);
  }
  if (v.v > TI_LIMIT) {
    const ti_value_t clamped = {.v = TI_LIMIT};
    memcpy(out->data, &clamped, sizeof clamped);
    out->len = sizeof clamped;
  }
  return NULL;
}

static void done(uint8_t id, cmd_dir_e dir, uint16_t op, cmd_in_t passed, err_h err) {
  s_done.calls++;
  s_done.id = id;
  s_done.dir = dir;
  s_done.op = op;
  s_done.passed_len = passed.len;
  s_done.passed = 0;
  if (passed.len == sizeof(ti_value_t)) {
    memcpy(&s_done.passed, passed.data, sizeof s_done.passed);
  }
  s_done.err = err != NULL ? err_tag(err) : 0;
}

static err_h filler(uint8_t id, cmd_dir_e dir, uint16_t op, cmd_in_t in, cmd_out_t* out) {
  (void)id;
  (void)dir;
  (void)op;
  (void)in;
  (void)out;
  s_filler_calls++;
  return NULL;
}

void setUp(void) {
  static bool set;
  if (!set) {
    TEST_ASSERT_NULL(sys_device_set_interceptor(TI_ID, take, done));
    set = true;
  }
  dev_setup();
  err_free(s_take.call_err);
  s_take = (seen_take_t){.call = NONE};
  s_done = (seen_done_t){0};
  s_filler_calls = 0;
}

void tearDown(void) {
  err_free(s_take.call_err);
  s_take.call_err = NULL;
  dev_teardown();
}

static err_h ti_set(uint8_t id, uint16_t v) {
  return SYS_DEVICE_SET(id, TI, OP_SET, .v = v);
}

void test_an_interceptor_sees_a_call_first_and_the_device_gets_the_value_it_passes_on(void) {
  mk(3);
  const ti_value_t mine = {.v = 500};

  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(3, TI, OP_SET, &mine));

  TEST_ASSERT_EQUAL_UINT32(1, s_take.calls);
  TEST_ASSERT_EQUAL_UINT8(3, s_take.id);
  TEST_ASSERT_EQUAL_UINT8(CMD_DIR_WRITE, s_take.dir);
  TEST_ASSERT_EQUAL_HEX16(TI_OP_SET, s_take.op);
  TEST_ASSERT_EQUAL_UINT16(500, s_take.v);
  TEST_ASSERT_EQUAL_UINT16(TI_LIMIT, tspy_seen[3].v);
  TEST_ASSERT_EQUAL_UINT16(500, mine.v); /* the caller's buffer is its own */
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_UINT16(TI_LIMIT, s_done.passed);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.err);
  TEST_ASSERT_EQUAL_UINT8(3, s_done.id);
  TEST_ASSERT_EQUAL_UINT8(CMD_DIR_WRITE, s_done.dir);
  TEST_ASSERT_EQUAL_HEX16(TI_OP_SET, s_done.op);
}

void test_an_interceptor_that_passes_nothing_on_lets_the_callers_payload_through(void) {
  mk(3);

  TEST_ASSERT_NULL(ti_set(3, 50));

  TEST_ASSERT_EQUAL_UINT16(50, tspy_seen[3].v);
  TEST_ASSERT_EQUAL_UINT16(50, s_done.passed);
  TEST_ASSERT_EQUAL_UINT32(sizeof(ti_value_t), s_done.passed_len);
}

void test_an_interceptor_may_pass_on_a_payload_of_one_byte(void) {
  mk(3);
  const tc_byte_t big = {.v = 200};

  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(3, TI, OP_BYTE, &big));

  TEST_ASSERT_EQUAL_UINT16(TI_LIMIT, tspy_seen[3].v);
}

void test_an_interceptor_that_refuses_keeps_the_call_from_the_device_and_is_not_told_of_it(void) {
  mk(3);
  TEST_ASSERT_NULL(ti_set(3, 7));
  s_done.calls = 0;

  err_h e = ti_set(3, TI_REFUSE);

  TEST_ASSERT_EQUAL_UINT8(99, ERR_DATA(unwrap(e, 3, TI_OP_SET, CMD_DIR_WRITE), ERR_T_LOW)->a);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT16(7, tspy_seen[3].v);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
}

void test_done_is_told_of_a_call_that_failed_at_the_device_with_the_error_unwrapped(void) {
  err_h e = ti_set(9, 5);

  assert_call_err(ERR_DEV_NOT_FOUND, e, 9, TI_OP_SET, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_NOT_FOUND, s_done.err);

  mk(3);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  assert_call_err(ERR_DEV_SUSPENDED, ti_set(3, 5), 3, TI_OP_SET, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_UINT32(2, s_done.calls);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SUSPENDED, s_done.err);
}

void test_a_read_and_a_command_of_the_contract_are_intercepted_too(void) {
  mk(3);
  TEST_ASSERT_NULL(ti_set(3, 40));
  ti_value_t got = {0};

  TEST_ASSERT_NULL(sys_device_read(3, TI_OP_SET, NULL, 0, &got, sizeof got));

  TEST_ASSERT_EQUAL_UINT16(40, got.v);
  TEST_ASSERT_EQUAL_UINT32(2, s_take.calls);
  TEST_ASSERT_EQUAL_UINT8(CMD_DIR_READ, s_take.dir);
  TEST_ASSERT_EQUAL_UINT8(CMD_DIR_READ, s_done.dir);
  const ti_value_t big = {.v = 300};
  TEST_ASSERT_NULL(sys_device_call_routed(3, CMD_DIR_WRITE, TI_OP_SET,
                                          (cmd_in_t){.data = (const uint8_t*)&big, .len = sizeof big}, NULL));
  TEST_ASSERT_EQUAL_UINT32(3, s_take.calls);
  TEST_ASSERT_EQUAL_UINT16(TI_LIMIT, tspy_seen[3].v);
}

void test_an_interceptor_sees_only_the_ops_of_its_contract(void) {
  mk(3);

  TEST_ASSERT_NULL(level_w(3, 0, 500));
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_EQUAL_UINT32(0, s_take.calls);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
}

void test_an_interceptor_runs_with_no_lock_so_it_may_call_the_device_itself(void) {
  mk(3);
  s_take.call = 3;

  TEST_ASSERT_NULL(ti_set(3, 5));

  TEST_ASSERT_NULL(s_take.call_err);
  TEST_ASSERT_EQUAL_UINT16(5, tspy_seen[3].v); /* the device got the call after the interceptor's own */
  TEST_ASSERT_EQUAL_UINT16(66, level_of(3, 0));
}

void test_set_interceptor_refuses_no_function_and_a_second_one_of_a_contract(void) {
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_set_interceptor(0x1Au, NULL, NULL));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_set_interceptor(TI_ID, take, done));
}

void test_set_interceptor_takes_up_to_its_limit_and_one_without_done_works(void) {
  uint32_t added = 0;
  err_h e = NULL;
  for (uint8_t contract = 0x00; e == NULL; contract++) { /* from 0: a free entry is zeroed, and no contract */
    e = sys_device_set_interceptor(contract, filler, NULL);
    if (e == NULL) {
      added++;
      if (1u + added < CONFIG_SYS_DEVICE_INTERCEPTORS) { /* not full: a second one of it is the refusal */
        TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_set_interceptor(contract, filler, NULL));
      }
    }
  }

  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT32(CONFIG_SYS_DEVICE_INTERCEPTORS, ERR_DATA(e, ERR_FULL)->max);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(CONFIG_SYS_DEVICE_INTERCEPTORS - 1u, added);
  mk(3);
  const uint16_t op = SYS_DEVICE_OP(0x00u, 0x01);
  assert_call_err(ERR_DEV_UNKNOWN_OP, op_write(3, op), 3, op, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_UINT32(1, s_filler_calls);
  TEST_ASSERT_NULL(ti_set(3, 5)); /* the first one still works */
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
}
