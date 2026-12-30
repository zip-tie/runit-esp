/**
 * @file test_remote.c
 * @brief Remote devices (sys_device.md "Remote devices"): CREATE_REMOTE and its checks, the lookups, a call checked
 *        here and sent through the remote hook after the lock, and a remote device's lifecycle that runs no hook of
 *        its type.
 */
#include "devtest.h"

/** @brief What the hook got. */
typedef struct {
  uint32_t calls;
  sys_device_remote_t where;
  cmd_dir_e dir;
  uint16_t op;
  sys_device_op_flag_e op_flags;
  uint8_t in[8];
  uint32_t in_len;
  bool fail;          /**< Answer ERR_T_LOW{a = 77} */
  bool call_back;     /**< Read INFO of the device first */
  err_h back_err;
} seen_hook_t;

static seen_hook_t s_hook;

/** @brief The level the hook answers. */
#define REMOTE_LEVEL 4321u

static err_h hook(const sys_device_remote_t* where, cmd_dir_e dir, uint16_t op, sys_device_op_flag_e op_flags,
                  cmd_in_t in, cmd_out_t* out) {
  s_hook.calls++;
  s_hook.where = *where;
  s_hook.dir = dir;
  s_hook.op = op;
  s_hook.op_flags = op_flags;
  s_hook.in_len = in.len;
  memcpy(s_hook.in, in.data, in.len < sizeof s_hook.in ? in.len : sizeof s_hook.in);
  if (s_hook.call_back) {
    sys_device_info_t info;
    err_free(s_hook.back_err);
    s_hook.back_err = SYS_DEVICE_GET(sys_device_find_remote(where->board, where->remote_id), CONTRACT_SYS_DEVICE,
                                     OP_INFO, &info);
  }
  if (s_hook.fail) {
    return ERR_NEW(ERR_T_LOW, .a = 77);
  }
  if (dir == CMD_DIR_READ && op == TC_OP_LEVEL) {
    const tc_level_t v = {.ch = in.data[0], .v = REMOTE_LEVEL};
    return cmd_reply(out, &v, sizeof v);
  }
  return NULL;
}

void setUp(void) {
  dev_setup();
  s_hook = (seen_hook_t){0};
  sys_device_set_remote(hook);
}

void tearDown(void) {
  err_free(s_hook.back_err);
  s_hook.back_err = NULL;
  dev_teardown();
}

/** @brief Remote tdev `id`: device `remote_id` of board 2, wired. */
static void mk_remote(uint8_t id, uint8_t remote_id) {
  TEST_ASSERT_NULL(create_remote(id, TDEV_TYPE_ID, 2, remote_id, SYS_DEVICE_REMOTE_WIRED));
}

/* ---- CREATE_REMOTE ---------------------------------------------------------------------------------------------- */

void test_create_remote_makes_a_device_of_the_type_and_runs_no_create(void) {
  host_events_clear(&s_dev_events);

  mk_remote(3, 7);

  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  TEST_ASSERT_EQUAL_HEX16(TDEV_TYPE_ID, info_of(3).type_id);
  TEST_ASSERT_EQUAL_UINT8(3, sys_device_find_remote(2, 7));
  sys_device_remote_t where = {0};
  TEST_ASSERT_TRUE(sys_device_remote_of(3, &where));
  TEST_ASSERT_EQUAL_UINT8(2, where.board);
  TEST_ASSERT_EQUAL_UINT8(7, where.remote_id);
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_REMOTE_WIRED, where.flags);
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_CREATED, 3));
  TEST_ASSERT_EQUAL_UINT8(sys_device_gen(3), ev_gen(0));
  TEST_ASSERT_EQUAL_UINT32(1 + s_kept, listed());
  TEST_ASSERT_EQUAL_UINT32(0, s_hook.calls);
}

void test_list_tells_a_remote_device_from_a_device_of_this_board(void) {
  mk(3);
  mk_remote(4, 7);
  sys_device_list_row_t rows[SYS_DEVICE_COUNT];
  cmd_out_t out = {.data = (uint8_t*)rows, .cap = sizeof rows, .len = 0};

  TEST_ASSERT_NULL(sys_device_list(&out));

  TEST_ASSERT_EQUAL_UINT8(3, rows[0].id);
  TEST_ASSERT_EQUAL_UINT8(0, rows[0].remote);
  TEST_ASSERT_EQUAL_UINT8(4, rows[1].id);
  TEST_ASSERT_EQUAL_HEX16(TDEV_TYPE_ID, rows[1].type_id);
  TEST_ASSERT_EQUAL_UINT8(1, rows[1].remote);
}

void test_create_remote_takes_a_new_generation_of_its_id(void) {
  const uint8_t before = sys_device_gen(3);

  mk_remote(3, 7);

  TEST_ASSERT_EQUAL_UINT8(before + 1u, sys_device_gen(3));
}

void test_a_remote_device_under_id_0_is_found(void) {
  mk_remote(0, 7);

  TEST_ASSERT_EQUAL_UINT8(0, sys_device_find_remote(2, 7));
}

void test_create_remote_takes_a_wireless_device(void) {
  TEST_ASSERT_NULL(create_remote(3, TDEV_TYPE_ID, 4, SYS_DEVICE_COUNT - 1, SYS_DEVICE_REMOTE_WIRELESS));

  sys_device_remote_t where = {0};
  TEST_ASSERT_TRUE(sys_device_remote_of(3, &where));
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_REMOTE_WIRELESS, where.flags);
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_COUNT - 1, where.remote_id);
}

void test_create_remote_of_another_length_is_bad_len(void) {
  const uint8_t frame[6] = {0x01, 0x7F, 2, 7, SYS_DEVICE_REMOTE_WIRED, 0};
  for (uint32_t len = 4; len <= 6; len += 2) {
    err_h e = sys_device_write(3, CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, frame, len);
    const err_h cause = unwrap(e, 3, CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, CMD_DIR_WRITE);
    TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(cause));
    TEST_ASSERT_EQUAL_UINT16(len, ERR_DATA(cause, ERR_CMD_BAD_LEN)->got);
    TEST_ASSERT_EQUAL_UINT16(5, ERR_DATA(cause, ERR_CMD_BAD_LEN)->need);
    err_free(e);
  }
  TEST_ASSERT_FALSE(exists(3));
}

void test_create_remote_refuses_a_remote_id_past_a_boards_devices_and_flags_not_exactly_one(void) {
  const uint8_t bad_flags[] = {0, SYS_DEVICE_REMOTE_WIRED | SYS_DEVICE_REMOTE_WIRELESS, 0x04};
  for (uint32_t i = 0; i < sizeof bad_flags; i++) {
    assert_call_err(ERR_BAD_ARG, create_remote(3, TDEV_TYPE_ID, 2, 7, bad_flags[i]), 3,
                    CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, CMD_DIR_WRITE);
  }
  assert_call_err(ERR_BAD_ARG, create_remote(3, TDEV_TYPE_ID, 2, SYS_DEVICE_COUNT, SYS_DEVICE_REMOTE_WIRED), 3,
                  CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, CMD_DIR_WRITE);
  TEST_ASSERT_FALSE(exists(3));
}

void test_create_remote_of_a_type_this_firmware_has_not_is_type_unknown(void) {
  err_h e = create_remote(3, 0x7F7Fu, 2, 7, SYS_DEVICE_REMOTE_WIRED);

  const err_h cause = unwrap(e, 3, CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_TYPE_UNKNOWN, err_tag(cause));
  TEST_ASSERT_EQUAL_HEX16(0x7F7F, ERR_DATA(cause, ERR_DEV_TYPE_UNKNOWN)->type);
  err_free(e);
}

void test_create_remote_of_an_id_taken_is_refused(void) {
  mk(3);
  const uint8_t gen = sys_device_gen(3);

  err_h e = create_remote(3, TDEV_TYPE_ID, 2, 7, SYS_DEVICE_REMOTE_WIRED);

  const err_h cause = unwrap(e, 3, CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_ID_TAKEN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(cause, ERR_DEV_ID_TAKEN)->id);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT8(gen, sys_device_gen(3));
  TEST_ASSERT_EQUAL_UINT8(NONE, sys_device_find_remote(2, 7));
}

void test_create_remote_of_a_device_that_has_a_local_id_already_names_that_id(void) {
  mk_remote(3, 7);

  err_h e = create_remote(4, TDEV_TYPE_ID, 2, 7, SYS_DEVICE_REMOTE_WIRELESS);

  const err_h cause = unwrap(e, 4, CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_ID_TAKEN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(cause, ERR_DEV_ID_TAKEN)->id);
  err_free(e);
  TEST_ASSERT_FALSE(exists(4));
  TEST_ASSERT_NULL(create_remote(4, TDEV_TYPE_ID, 2, 8, SYS_DEVICE_REMOTE_WIRED)); /* another device of it */
  TEST_ASSERT_NULL(create_remote(5, TDEV_TYPE_ID, 3, 7, SYS_DEVICE_REMOTE_WIRED)); /* of another board */
  TEST_ASSERT_EQUAL_UINT8(4, sys_device_find_remote(2, 8));
  TEST_ASSERT_EQUAL_UINT8(5, sys_device_find_remote(3, 7));
}

void test_the_lookups_know_no_local_device(void) {
  mk(3);
  sys_device_remote_t where = {.board = 9};

  TEST_ASSERT_FALSE(sys_device_remote_of(3, &where));
  TEST_ASSERT_FALSE(sys_device_remote_of(4, &where));
  TEST_ASSERT_FALSE(sys_device_remote_of(NONE, &where));
  TEST_ASSERT_EQUAL_UINT8(9, where.board);
  TEST_ASSERT_EQUAL_UINT8(NONE, sys_device_find_remote(0, 3));
}

/* ---- calls ------------------------------------------------------------------------------------------------------ */

void test_a_call_of_a_remote_device_goes_to_the_hook_with_where_it_is(void) {
  mk_remote(3, 7);

  TEST_ASSERT_NULL(level_w(3, 1, 900));

  TEST_ASSERT_EQUAL_UINT32(1, s_hook.calls);
  TEST_ASSERT_EQUAL_UINT8(2, s_hook.where.board);
  TEST_ASSERT_EQUAL_UINT8(7, s_hook.where.remote_id);
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_REMOTE_WIRED, s_hook.where.flags);
  TEST_ASSERT_EQUAL_UINT8(CMD_DIR_WRITE, s_hook.dir);
  TEST_ASSERT_EQUAL_HEX16(TC_OP_LEVEL, s_hook.op);
  TEST_ASSERT_EQUAL_UINT8(0, s_hook.op_flags);
  const tc_level_t sent = {.ch = 1, .v = 900};
  TEST_ASSERT_EQUAL_UINT32(sizeof sent, s_hook.in_len);
  TEST_ASSERT_EQUAL_MEMORY(&sent, s_hook.in, sizeof sent);
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
}

void test_a_read_of_a_remote_device_answers_what_the_hook_answers(void) {
  mk_remote(3, 7);

  TEST_ASSERT_EQUAL_UINT16(REMOTE_LEVEL, level_of(3, 1));

  TEST_ASSERT_EQUAL_UINT8(CMD_DIR_READ, s_hook.dir);
}

void test_the_hook_gets_the_ops_flags(void) {
  mk_remote(3, 7);
  const tc_ms_t ms = {.ms = 5};
  uint8_t v;

  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(3, TC, OP_SLOW, &ms));
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_OP_NOLOCK, s_hook.op_flags);
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  err_free(sys_device_read(3, TC_OP_DIRECT, NULL, 0, &v, 1)); /* the hook answers nothing */
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_OP_DIRECT, s_hook.op_flags);
  const tc_byte_t b = {.v = 1};
  TEST_ASSERT_NULL(SYS_DEVICE_WRITE(3, TC, OP_ALWAYS, &b));
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_OP_ALWAYS, s_hook.op_flags);
  const uint64_t t0 = host_now_ms();
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE)); /* the NOLOCK call left nothing in flight */
  TEST_ASSERT_EQUAL_UINT64(t0, host_now_ms());
}

void test_an_error_of_the_hook_is_wrapped_like_a_calls(void) {
  mk_remote(3, 7);
  s_hook.fail = true;

  err_h e = level_w(3, 0, 1);

  TEST_ASSERT_EQUAL_UINT8(77, ERR_DATA(unwrap(e, 3, TC_OP_LEVEL, CMD_DIR_WRITE), ERR_T_LOW)->a);
  err_free(e);
}

void test_a_call_of_a_remote_device_without_a_hook_is_remote_down(void) {
  mk_remote(3, 7);
  sys_device_set_remote(NULL);

  err_h e = level_w(3, 0, 1);

  const err_h cause = unwrap(e, 3, TC_OP_LEVEL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_REMOTE_DOWN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(cause, ERR_DEV_REMOTE_DOWN)->id);
  TEST_ASSERT_EQUAL_UINT8(2, ERR_DATA(cause, ERR_DEV_REMOTE_DOWN)->board);
  err_free(e);
}

void test_the_hook_runs_with_no_lock_so_it_may_call_the_device(void) {
  mk_remote(3, 7);
  s_hook.call_back = true;

  TEST_ASSERT_NULL(level_w(3, 0, 1));

  TEST_ASSERT_NULL(s_hook.back_err);
}

void test_a_local_op_of_a_remote_device_is_refused_even_for_c(void) {
  mk_remote(3, 7);
  uint32_t seen = 0;
  const tc_ptr_t args = {.p = &seen};

  err_h e = SYS_DEVICE_WRITE(3, TC, OP_LOCAL, &args);

  const err_h cause = unwrap(e, 3, TC_OP_LOCAL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_LOCAL_OP, err_tag(cause));
  TEST_ASSERT_EQUAL_HEX16(TC_OP_LOCAL, ERR_DATA(cause, ERR_DEV_LOCAL_OP)->op);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, s_hook.calls);
}

void test_an_op_the_remote_type_has_not_is_unknown_and_never_sent(void) {
  mk_remote(3, 7);
  const uint16_t missing = SYS_DEVICE_OP(TC_ID, 0x20);

  assert_call_err(ERR_DEV_UNKNOWN_OP, op_write(3, missing), 3, missing, CMD_DIR_WRITE);

  TEST_ASSERT_EQUAL_UINT32(0, s_hook.calls);
}

void test_a_remote_devices_ops_are_its_types_table_whatever_its_wiring(void) {
  /* As a tplain_t the record {2, 1, WIRED} would say no_level: has_op is its board's, never asked here. */
  TEST_ASSERT_NULL(create_remote(3, TPLAIN_TYPE_ID, 2, 1, SYS_DEVICE_REMOTE_WIRED));
  uint8_t rows[16 * 3];
  cmd_out_t out = {.data = rows, .cap = sizeof rows, .len = 0};

  TEST_ASSERT_NULL(sys_device_call(3, CMD_DIR_READ, CONTRACT_SYS_DEVICE_OP_OPS, (cmd_in_t){0}, &out));

  TEST_ASSERT_EQUAL_UINT32(7 * 3, out.len);
  TEST_ASSERT_EQUAL_UINT16(REMOTE_LEVEL, level_of(3, 0));
  TEST_ASSERT_EQUAL_UINT32(1, s_hook.calls); /* OPS and INFO are this board's */
}

/* ---- lifecycle -------------------------------------------------------------------------------------------------- */

void test_a_suspended_remote_device_refuses_writes_before_the_hook_and_still_reads(void) {
  mk_remote(3, 7);

  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  TEST_ASSERT_EQUAL_UINT32(0, s_hook.calls);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).suspended);
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_SUSPENDED, 3));
  assert_call_err(ERR_DEV_SUSPENDED, level_w(3, 0, 1), 3, TC_OP_LEVEL, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_UINT32(0, s_hook.calls);
  TEST_ASSERT_EQUAL_UINT16(REMOTE_LEVEL, level_of(3, 0));
  TEST_ASSERT_EQUAL_UINT32(1, s_hook.calls);
}

void test_resume_of_a_remote_device_clears_the_flag_alone(void) {
  mk_remote(3, 7);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_RESUME));

  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  TEST_ASSERT_EQUAL_UINT32(0, s_hook.calls);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).suspended);
  TEST_ASSERT_NULL(level_w(3, 0, 1));
}

void test_reset_of_a_remote_device_goes_to_the_hook_and_is_its_boards_to_tell(void) {
  mk_remote(3, 7);

  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_RESET));

  TEST_ASSERT_EQUAL_HEX16(CONTRACT_SYS_DEVICE_OP_RESET, s_hook.op);
  TEST_ASSERT_EQUAL_UINT32(0, evs_of(SYS_DEVICE_EV_RESET, 3));
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
}

void test_remove_of_a_remote_device_runs_no_hook_and_forgets_where_it_was(void) {
  mk_remote(3, 7);
  const uint8_t gen = sys_device_gen(3);

  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  TEST_ASSERT_EQUAL_UINT32(0, s_hook.calls);
  TEST_ASSERT_FALSE(exists(3));
  TEST_ASSERT_EQUAL_UINT8(NONE, sys_device_find_remote(2, 7));
  sys_device_remote_t where;
  TEST_ASSERT_FALSE(sys_device_remote_of(3, &where));
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_REMOVED, 3));
  TEST_ASSERT_EQUAL_UINT8(gen, ev_gen(s_dev_events.count - 1));
  mk(3); /* the ID takes a local device again */
  TEST_ASSERT_EQUAL_UINT8(gen + 1u, sys_device_gen(3));
}
