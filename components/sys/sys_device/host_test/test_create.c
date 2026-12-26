/**
 * @file test_create.c
 * @brief A device's life (sys_device.md "A device"): CREATE and its checks, the generation, a create() that fails, the
 *        board's own devices, INFO, LIST, OPS, SUSPEND, RESUME, RESET and REMOVE, and the resources.
 */
#include "host_err.h"
#include "devtest.h"

void setUp(void) {
  dev_setup();
}

void tearDown(void) {
  dev_teardown();
}

/* ---- CREATE ----------------------------------------------------------------------------------------------------- */

void test_create_runs_the_drivers_create_with_its_id_and_a_zeroed_struct(void) {
  mk(3);

  TEST_ASSERT_EQUAL_STRING("C3 ", tspy_trace);
  TEST_ASSERT_TRUE(tspy_seen[3].zeroed);
  TEST_ASSERT_EQUAL_UINT8(3, tspy_seen[3].self);       /* create() runs as the device */
  TEST_ASSERT_EQUAL_UINT8(NONE, tspy_seen[3].caller);  /* called by no device */
  TEST_ASSERT_EQUAL_UINT8(sys_device_gen(3), tspy_seen[3].gen); /* the new generation already */
  TEST_ASSERT_NOT_EQUAL(0, tspy_seen[3].gen);
  TEST_ASSERT_EQUAL_HEX16(TDEV_TYPE_ID, info_of(3).type_id);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).suspended);
}

void test_create_publishes_created_with_the_generation_once_the_call_is_over(void) {
  mk(4);

  TEST_ASSERT_EQUAL_UINT32(1, s_dev_events.count);
  TEST_ASSERT_EQUAL_HEX32(SYS_DEVICE_EV_CREATED, host_event(&s_dev_events, 0)->key.tag);
  TEST_ASSERT_EQUAL_UINT16(4, host_event(&s_dev_events, 0)->key.source);
  TEST_ASSERT_EQUAL_UINT8(sys_device_gen(4), ev_gen(0));
}

void test_the_generation_counts_the_creates_of_an_id_and_removed_carries_the_removed_ones(void) {
  const uint8_t before = sys_device_gen(5);
  mk(5);
  TEST_ASSERT_EQUAL_UINT8(before + 1u, sys_device_gen(5));
  TEST_ASSERT_NULL(op_write(5, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_UINT8(before + 1u, sys_device_gen(5)); /* a free slot keeps it */
  TEST_ASSERT_EQUAL_HEX32(SYS_DEVICE_EV_REMOVED, host_event(&s_dev_events, 1)->key.tag);
  TEST_ASSERT_EQUAL_UINT8(before + 1u, ev_gen(1));

  tspy_fail[5] = FAIL_CREATE;
  err_free(create_tdev(5, TDEV_CFG()));
  TEST_ASSERT_EQUAL_UINT8(before + 2u, sys_device_gen(5)); /* a failed CREATE uses one up */
  tspy_fail[5] = 0;
  mk(5);
  TEST_ASSERT_EQUAL_UINT8(before + 3u, sys_device_gen(5));
  TEST_ASSERT_EQUAL_UINT8(before + 3u, ev_gen(2));
}

void test_the_generation_of_an_id_never_used_is_0_and_past_the_table_too(void) {
  TEST_ASSERT_EQUAL_UINT8(0, sys_device_gen(50));
  TEST_ASSERT_EQUAL_UINT8(0, sys_device_gen(SYS_DEVICE_COUNT));
  TEST_ASSERT_EQUAL_UINT8(0, sys_device_gen(NONE));
}

void test_the_generation_goes_from_255_to_1_never_0(void) {
  while (sys_device_gen(41) != UINT8_MAX) {
    mk(41);
    TEST_ASSERT_NULL(op_write(41, CONTRACT_SYS_DEVICE_OP_REMOVE));
  }
  mk(41);

  TEST_ASSERT_EQUAL_UINT8(1, sys_device_gen(41));
}

void test_create_of_an_id_taken_is_refused_and_runs_no_create(void) {
  mk(6);
  tspy_trace[0] = '\0';
  const uint8_t gen = sys_device_gen(6);

  err_h e = create_tdev(6, TDEV_CFG());

  const err_h cause = unwrap(e, 6, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_ID_TAKEN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(6, ERR_DATA(cause, ERR_DEV_ID_TAKEN)->id);
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  TEST_ASSERT_EQUAL_UINT8(gen, sys_device_gen(6)); /* the device that is there keeps its generation */
  TEST_ASSERT_EQUAL_UINT32(1, s_dev_events.count);              /* its own CREATED only */
}

void test_create_of_a_type_no_driver_defines_is_type_unknown(void) {
  const tdev_cfg_t cfg = TDEV_CFG();
  err_h e = create_raw(7, 0x7F7Fu, 0, &cfg, sizeof cfg);

  const err_h cause = unwrap(e, 7, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_TYPE_UNKNOWN, err_tag(cause));
  TEST_ASSERT_EQUAL_HEX16(0x7F7F, ERR_DATA(cause, ERR_DEV_TYPE_UNKNOWN)->type);
  err_free(e);
  TEST_ASSERT_FALSE(exists(7));
}

void test_create_shorter_than_its_header_is_bad_len(void) {
  const uint8_t frame[2] = {0x01, 0x7F};
  err_h e = sys_device_write(7, CONTRACT_SYS_DEVICE_OP_CREATE, frame, sizeof frame);

  const err_h cause = unwrap(e, 7, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT16(2, ERR_DATA(cause, ERR_CMD_BAD_LEN)->got);
  TEST_ASSERT_EQUAL_UINT16(SYS_DEVICE_CREATE_HDR, ERR_DATA(cause, ERR_CMD_BAD_LEN)->need);
  err_free(e);
}

void test_create_with_the_header_alone_is_bad_len_for_a_type_with_a_create_struct(void) {
  const uint16_t type = TDEV_TYPE_ID;
  err_h e = create_raw(7, type, 0, NULL, 0);

  const err_h cause = unwrap(e, 7, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT16(0, ERR_DATA(cause, ERR_CMD_BAD_LEN)->got);
  TEST_ASSERT_EQUAL_UINT16(sizeof(tdev_cfg_t), ERR_DATA(cause, ERR_CMD_BAD_LEN)->need);
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
}

void test_create_with_a_create_struct_one_byte_long_is_bad_len(void) {
  uint8_t cfg[sizeof(tdev_cfg_t) + 1] = {0, NONE, NONE, NONE, 0};
  err_h e = create_raw(7, TDEV_TYPE_ID, 0, cfg, sizeof cfg);

  const err_h cause = unwrap(e, 7, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT16(sizeof cfg, ERR_DATA(cause, ERR_CMD_BAD_LEN)->got);
  err_free(e);
}

void test_create_with_a_flag_it_does_not_know_is_bad_arg(void) {
  const tdev_cfg_t cfg = TDEV_CFG();
  err_h e = create_raw(7, TDEV_TYPE_ID, 0x04, &cfg, sizeof cfg);

  TEST_ASSERT_EQUAL_HEX32(ERR_BAD_ARG, err_tag(unwrap(e, 7, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE)));
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
}

void test_create_as_a_read_is_an_unknown_op(void) {
  const tdev_cfg_t cfg = TDEV_CFG();
  uint8_t frame[SYS_DEVICE_CREATE_HDR + sizeof cfg] = {0x01, 0x7F, 0};
  memcpy(frame + SYS_DEVICE_CREATE_HDR, &cfg, sizeof cfg);
  for (uint16_t op = CONTRACT_SYS_DEVICE_OP_CREATE; op <= CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE;
       op += CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE - CONTRACT_SYS_DEVICE_OP_CREATE) {
    err_h e = sys_device_call(7, CMD_DIR_READ, op, (cmd_in_t){.data = frame, .len = sizeof frame}, NULL);
    const err_h cause = unwrap(e, 7, op, CMD_DIR_READ);
    TEST_ASSERT_EQUAL_HEX32(ERR_DEV_UNKNOWN_OP, err_tag(cause));
    TEST_ASSERT_EQUAL_HEX16(op, ERR_DATA(cause, ERR_DEV_UNKNOWN_OP)->op);
    err_free(e);
  }
  TEST_ASSERT_FALSE(exists(7));
}

void test_create_past_the_table_is_a_bad_id(void) {
  err_h e = create_tdev(SYS_DEVICE_COUNT, TDEV_CFG());

  const err_h cause = unwrap(e, SYS_DEVICE_COUNT, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_ID, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_COUNT, ERR_DATA(cause, ERR_DEV_BAD_ID)->id);
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
}

/* ---- a create() that fails -------------------------------------------------------------------------------------- */

void test_a_failed_create_releases_its_resources_last_first_and_leaves_the_id_free(void) {
  tspy_fail[8] = FAIL_CREATE;

  err_h e = create_tdev(8, tcfg(3, NONE, NONE, NONE));

  const err_h install = unwrap(e, 8, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_INSTALL, err_tag(install));
  TEST_ASSERT_EQUAL_UINT8(8, ERR_DATA(install, ERR_DEV_INSTALL)->id);
  TEST_ASSERT_EQUAL_HEX16(TDEV_TYPE_ID, ERR_DATA(install, ERR_DEV_INSTALL)->type);
  const err_h cause = err_cause(install);
  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(8, ERR_DATA(cause, ERR_T_LOW)->a);
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("C8 L82 L81 L80 ", tspy_trace);
  TEST_ASSERT_FALSE(exists(8));
  TEST_ASSERT_EQUAL_UINT32(0, s_dev_events.count); /* no CREATED */
}

void test_a_failed_create_keeps_its_own_error_first_and_still_releases_every_resource(void) {
  tspy_fail[8] = FAIL_CREATE | FAIL_RELEASE;

  err_h e = create_tdev(8, tcfg(2, NONE, NONE, NONE));

  const err_h install = unwrap(e, 8, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_UINT8(8, ERR_DATA(err_cause(install), ERR_T_LOW)->a);
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("C8 L81 L80 ", tspy_trace);
  tspy_fail[8] = 0;
  mk(8); /* the id is free and its resources can be added again */
}

void test_a_failed_create_frees_the_devices_it_declared_it_uses(void) {
  mk(9);
  tspy_fail[10] = FAIL_CREATE;
  err_free(create_tdev(10, tcfg(0, 9, NONE, NONE)));

  TEST_ASSERT_NULL(op_write(9, CONTRACT_SYS_DEVICE_OP_REMOVE));
}

/* ---- the board's own devices ------------------------------------------------------------------------------------ */

void test_a_system_device_cannot_be_removed_and_the_remove_sweep_leaves_it(void) {
  const tdev_cfg_t cfg = TDEV_CFG();
  TEST_ASSERT_NULL(sys_device_create_system(63, TDEV_TYPE_ID, &cfg, sizeof cfg));
  s_kept++;
  TEST_ASSERT_EQUAL_STRING("C63 ", tspy_trace);

  err_h e = op_write(63, CONTRACT_SYS_DEVICE_OP_REMOVE);

  const err_h cause = unwrap(e, 63, CONTRACT_SYS_DEVICE_OP_REMOVE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SYSTEM, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(63, ERR_DATA(cause, ERR_DEV_SYSTEM)->id);
  err_free(e);
  TEST_ASSERT_TRUE(exists(63));
  TEST_ASSERT_EQUAL_STRING("C63 ", tspy_trace); /* not even suspended */
}

void test_create_system_takes_a_create_struct_up_to_its_limit_and_no_more(void) {
  uint8_t big[SYS_DEVICE_CREATE_CFG_MAX + 1] = {0};

  err_h e = sys_device_create_system(11, TDEV_TYPE_ID, big, sizeof big);

  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(sizeof big, ERR_DATA(e, ERR_CMD_BAD_LEN)->got);
  TEST_ASSERT_EQUAL_UINT16(SYS_DEVICE_CREATE_CFG_MAX, ERR_DATA(e, ERR_CMD_BAD_LEN)->need);
  err_free(e);
  /* At the limit it is the type's size that refuses it: the frame was built. */
  e = sys_device_create_system(11, TDEV_TYPE_ID, big, SYS_DEVICE_CREATE_CFG_MAX);
  const err_h cause = unwrap(e, 11, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_UINT16(SYS_DEVICE_CREATE_CFG_MAX, ERR_DATA(cause, ERR_CMD_BAD_LEN)->got);
  err_free(e);
}

void test_create_system_sends_a_create_struct_of_one_byte(void) {
  const tplain_cfg_t cfg = {.no_level = 0xA5};

  TEST_ASSERT_NULL(sys_device_create_system(61, TPLAIN_TYPE_ID, &cfg, sizeof cfg));
  s_kept++;

  TEST_ASSERT_EQUAL_UINT16(0xA5, tspy_seen[61].v);
}

void test_create_system_with_no_create_struct_sends_the_header_alone(void) {
  err_h e = sys_device_create_system(11, TDEV_TYPE_ID, NULL, 0);

  const err_h cause = unwrap(e, 11, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT16(0, ERR_DATA(cause, ERR_CMD_BAD_LEN)->got);
  err_free(e);
}

/* ---- device 0 ---------------------------------------------------------------------------------------------------- */

void test_device_0_is_a_device_like_any_other(void) {
  mk(0);
  sys_device_list_row_t rows[SYS_DEVICE_COUNT];
  cmd_out_t out = {.data = (uint8_t*)rows, .cap = sizeof rows, .len = 0};
  TEST_ASSERT_NULL(sys_device_list(&out));
  TEST_ASSERT_EQUAL_UINT8(0, rows[0].id);
  TEST_ASSERT_EQUAL_HEX16(TDEV_TYPE_ID, rows[0].type_id);
  TEST_ASSERT_NULL(level_w(0, 1, 3));
  TEST_ASSERT_EQUAL_UINT16(3, level_of(0, 1));

  job_t hold = {.id = 0, .op = TC_OP_HOLD, .ms = CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS * 2};
  start_job(&hold);
  assert_call_err(ERR_DEV_BUSY, level_w(0, 1, 4), 0, TC_OP_LEVEL, CMD_DIR_WRITE); /* it has a lock of its own */
  host_ms(CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS * 2);
  TEST_ASSERT_TRUE(hold.done);
}

/* ---- INFO, LIST, OPS -------------------------------------------------------------------------------------------- */

void test_info_answers_the_type_and_whether_the_device_is_suspended(void) {
  mk(12);
  mk_plain(13, 0);
  TEST_ASSERT_NULL(op_write(13, CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_EQUAL_HEX16(TDEV_TYPE_ID, info_of(12).type_id);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(12).suspended);
  TEST_ASSERT_EQUAL_HEX16(TPLAIN_TYPE_ID, info_of(13).type_id);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(13).suspended);
}

void test_info_of_a_free_id_is_not_found(void) {
  sys_device_info_t info;
  err_h e = SYS_DEVICE_GET(14, CONTRACT_SYS_DEVICE, OP_INFO, &info);

  const err_h cause = unwrap(e, 14, CONTRACT_SYS_DEVICE_OP_INFO, CMD_DIR_READ);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_NOT_FOUND, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(14, ERR_DATA(cause, ERR_DEV_NOT_FOUND)->id);
  err_free(e);
}

void test_list_answers_a_row_per_device_in_id_order(void) {
  mk(20);
  mk_plain(2, 0);
  mk(33);
  TEST_ASSERT_NULL(op_write(20, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  sys_device_list_row_t rows[SYS_DEVICE_COUNT];
  cmd_out_t out = {.data = (uint8_t*)rows, .cap = sizeof rows, .len = 0};

  TEST_ASSERT_NULL(sys_device_list(&out));

  TEST_ASSERT_EQUAL_UINT32((3 + s_kept) * sizeof(sys_device_list_row_t), out.len);
  TEST_ASSERT_EQUAL_UINT8(2, rows[0].id);
  TEST_ASSERT_EQUAL_HEX16(TPLAIN_TYPE_ID, rows[0].type_id);
  TEST_ASSERT_EQUAL_UINT8(0, rows[0].suspended);
  TEST_ASSERT_EQUAL_UINT8(20, rows[1].id);
  TEST_ASSERT_EQUAL_HEX16(TDEV_TYPE_ID, rows[1].type_id);
  TEST_ASSERT_EQUAL_UINT8(1, rows[1].suspended);
  TEST_ASSERT_EQUAL_UINT8(33, rows[2].id);
  TEST_ASSERT_EQUAL_UINT8(0, rows[2].suspended);
}

void test_list_of_no_device_is_empty(void) {
  sys_device_list_row_t rows[SYS_DEVICE_COUNT];
  cmd_out_t out = {.data = (uint8_t*)rows, .cap = sizeof rows, .len = 0};

  TEST_ASSERT_NULL(sys_device_list(&out));

  TEST_ASSERT_EQUAL_UINT32(s_kept * sizeof(sys_device_list_row_t), out.len);
}

void test_list_that_does_not_fit_its_answer_is_out_full(void) {
  mk(20);
  mk(21);
  sys_device_list_row_t rows[2];
  cmd_out_t out = {.data = (uint8_t*)rows, .cap = sizeof rows - 1, .len = 0};

  TEST_ASSERT_ERR_IS(ERR_CMD_OUT_FULL, sys_device_list(&out));
}

/** @brief Reads OPS of `id` into `rows` ([op u16][sides u8] each) and gives how many came. */
static uint32_t ops_of(uint8_t id, uint8_t* rows, uint32_t cap) {
  cmd_out_t out = {.data = rows, .cap = cap, .len = 0};
  TEST_ASSERT_NULL(sys_device_call(id, CMD_DIR_READ, CONTRACT_SYS_DEVICE_OP_OPS, (cmd_in_t){0}, &out));
  TEST_ASSERT_EQUAL_UINT32(0, out.len % 3u);
  return out.len / 3u;
}

/** @brief Asserts OPS row `i` of `rows`. */
static void assert_row(const uint8_t* rows, uint32_t i, uint16_t op, uint8_t sides) {
  uint16_t got;
  memcpy(&got, rows + i * 3u, sizeof got);
  TEST_ASSERT_EQUAL_HEX16_MESSAGE(op, got, "op");
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(sides, rows[i * 3u + 2u], "sides");
}

void test_ops_lists_the_registrys_ops_then_the_types_with_their_sides_but_no_local_op(void) {
  mk(15);
  uint8_t rows[64 * 3];

  TEST_ASSERT_EQUAL_UINT32(18, ops_of(15, rows, sizeof rows));

  assert_row(rows, 0, CONTRACT_SYS_DEVICE_OP_SUSPEND, 2);
  assert_row(rows, 1, CONTRACT_SYS_DEVICE_OP_RESUME, 2);
  assert_row(rows, 2, CONTRACT_SYS_DEVICE_OP_REMOVE, 2);
  assert_row(rows, 3, CONTRACT_SYS_DEVICE_OP_INFO, 1);
  assert_row(rows, 4, CONTRACT_SYS_DEVICE_OP_OPS, 1);
  assert_row(rows, 5, TC_OP_LEVEL, 3);
  assert_row(rows, 6, TC_OP_ALWAYS, 2);
  assert_row(rows, 7, TC_OP_SLOW, 2); /* TC_OP_LOCAL left out */
  assert_row(rows, 8, TC_OP_HOLD, 2);
  assert_row(rows, 9, TC_OP_CALL, 2);
  assert_row(rows, 10, TC_OP_DIRECT, 1);
  assert_row(rows, 11, TI_OP_SET, 3);
  assert_row(rows, 12, TI_OP_BYTE, 2);
  assert_row(rows, 13, CONTRACT_SYS_DEVICE_OP_RESET, 2);
  assert_row(rows, 14, OWN_TDEV_OP_EVENT, 2); /* OWN_TDEV_OP_TICK left out */
  assert_row(rows, 15, OWN_TDEV_OP_PUBLISH, 2);
  assert_row(rows, 16, OWN_TDEV_OP_USE, 2);
  assert_row(rows, 17, OWN_TDEV_OP_PLAIN, 2);
}

void test_has_op_tells_a_side_of_an_op_of_a_device_that_exists(void) {
  mk(15);

  TEST_ASSERT_TRUE(sys_device_has_op(15, CMD_DIR_WRITE, CONTRACT_SYS_DEVICE_OP_RESET));
  TEST_ASSERT_FALSE(sys_device_has_op(15, CMD_DIR_READ, CONTRACT_SYS_DEVICE_OP_RESET));
  TEST_ASSERT_FALSE(sys_device_has_op(15, CMD_DIR_WRITE, 0x7F01));
  TEST_ASSERT_FALSE(sys_device_has_op(16, CMD_DIR_WRITE, CONTRACT_SYS_DEVICE_OP_RESET));
  TEST_ASSERT_FALSE(sys_device_has_op(SYS_DEVICE_COUNT, CMD_DIR_WRITE, CONTRACT_SYS_DEVICE_OP_RESET));
}

void test_ops_that_does_not_fit_its_answer_is_out_full(void) {
  mk(15);
  uint8_t rows[64 * 3];
  for (uint32_t cap = 1; cap < 17u * 3u; cap += 14u) { /* in the registry's rows and in the type's */
    cmd_out_t out = {.data = rows, .cap = cap, .len = 0};
    err_h e = sys_device_call(15, CMD_DIR_READ, CONTRACT_SYS_DEVICE_OP_OPS, (cmd_in_t){0}, &out);
    TEST_ASSERT_EQUAL_HEX32(ERR_CMD_OUT_FULL, err_tag(unwrap(e, 15, CONTRACT_SYS_DEVICE_OP_OPS, CMD_DIR_READ)));
    err_free(e);
  }
}

void test_an_op_has_op_refuses_is_left_out_of_ops_and_unknown_to_a_call(void) {
  mk_plain(16, 1);
  mk_plain(17, 0);
  uint8_t rows[64 * 3];

  TEST_ASSERT_EQUAL_UINT32(6, ops_of(16, rows, sizeof rows));
  assert_row(rows, 5, TC_OP_ALWAYS, 2);
  TEST_ASSERT_EQUAL_UINT32(7, ops_of(17, rows, sizeof rows));
  assert_row(rows, 5, TC_OP_LEVEL, 1);
  assert_row(rows, 6, TC_OP_ALWAYS, 2);

  tc_level_t got;
  err_h e = SYS_DEVICE_GET(16, TC, OP_LEVEL, &got, .ch = 0);
  const err_h cause = unwrap(e, 16, TC_OP_LEVEL, CMD_DIR_READ);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_UNKNOWN_OP, err_tag(cause));
  TEST_ASSERT_EQUAL_HEX16(TC_OP_LEVEL, ERR_DATA(cause, ERR_DEV_UNKNOWN_OP)->op);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT16(TPLAIN_LEVEL, level_of(17, 0));
}

/* ---- SUSPEND, RESUME, RESET ------------------------------------------------------------------------------------- */

void test_suspend_runs_the_hook_and_sets_the_flag_even_when_the_hook_fails(void) {
  mk(18);
  tspy_fail[18] = FAIL_SUSPEND;
  tspy_trace[0] = '\0';

  err_h e = op_write(18, CONTRACT_SYS_DEVICE_OP_SUSPEND);

  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_tag(unwrap(e, 18, CONTRACT_SYS_DEVICE_OP_SUSPEND, CMD_DIR_WRITE)));
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("S18 ", tspy_trace);
  TEST_ASSERT_FALSE(tspy_seen[18].suspended); /* in suspend() it is not suspended yet */
  TEST_ASSERT_EQUAL_UINT8(1, info_of(18).suspended);
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_SUSPENDED, 18));
}

void test_suspend_of_a_suspended_device_runs_the_hook_again_and_tells_no_change(void) {
  mk(18);
  TEST_ASSERT_NULL(op_write(18, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  tspy_trace[0] = '\0';

  TEST_ASSERT_NULL(op_write(18, CONTRACT_SYS_DEVICE_OP_SUSPEND));

  TEST_ASSERT_EQUAL_STRING("S18 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_SUSPENDED, 18));
}

void test_resume_runs_the_hook_while_suspended_and_clears_the_flag(void) {
  mk(19);
  TEST_ASSERT_NULL(op_write(19, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  tspy_trace[0] = '\0';

  TEST_ASSERT_NULL(op_write(19, CONTRACT_SYS_DEVICE_OP_RESUME));

  TEST_ASSERT_EQUAL_STRING("R19 ", tspy_trace);
  TEST_ASSERT_TRUE(tspy_seen[19].suspended); /* in resume() it is still suspended */
  TEST_ASSERT_EQUAL_UINT8(0, info_of(19).suspended);
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_RESUMED, 19));
}

void test_resume_of_a_device_not_suspended_runs_no_hook_and_tells_nothing(void) {
  mk(19);
  tspy_trace[0] = '\0';

  TEST_ASSERT_NULL(op_write(19, CONTRACT_SYS_DEVICE_OP_RESUME));

  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  TEST_ASSERT_EQUAL_UINT32(0, evs_of(SYS_DEVICE_EV_RESUMED, 19));
}

void test_a_resume_hook_that_fails_leaves_the_device_suspended(void) {
  mk(19);
  TEST_ASSERT_NULL(op_write(19, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  tspy_fail[19] = FAIL_RESUME;

  err_h e = op_write(19, CONTRACT_SYS_DEVICE_OP_RESUME);

  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_tag(unwrap(e, 19, CONTRACT_SYS_DEVICE_OP_RESUME, CMD_DIR_WRITE)));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(19).suspended);
  TEST_ASSERT_EQUAL_UINT32(0, evs_of(SYS_DEVICE_EV_RESUMED, 19));
}

void test_reset_runs_the_types_reset_and_tells_of_it(void) {
  mk(22);
  TEST_ASSERT_NULL(level_w(22, 1, 500));
  tspy_trace[0] = '\0';

  TEST_ASSERT_NULL(op_write(22, CONTRACT_SYS_DEVICE_OP_RESET));

  TEST_ASSERT_EQUAL_STRING("X22 ", tspy_trace);
  TEST_ASSERT_EQUAL_UINT16(0, level_of(22, 1));
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_RESET, 22));
}

void test_a_reset_that_fails_tells_nothing(void) {
  mk(22);
  tspy_fail[22] = FAIL_RESET;

  err_h e = op_write(22, CONTRACT_SYS_DEVICE_OP_RESET);

  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_tag(unwrap(e, 22, CONTRACT_SYS_DEVICE_OP_RESET, CMD_DIR_WRITE)));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, evs_of(SYS_DEVICE_EV_RESET, 22));
}

void test_reset_of_a_type_without_one_is_an_unknown_op(void) {
  mk_plain(23, 0);

  assert_call_err(ERR_DEV_UNKNOWN_OP, op_write(23, CONTRACT_SYS_DEVICE_OP_RESET), 23, CONTRACT_SYS_DEVICE_OP_RESET,
                  CMD_DIR_WRITE);
}

void test_a_registry_op_on_its_other_side_is_an_unknown_op(void) {
  mk(24);

  assert_call_err(ERR_DEV_UNKNOWN_OP, sys_device_call(24, CMD_DIR_READ, CONTRACT_SYS_DEVICE_OP_SUSPEND, (cmd_in_t){0},
                                                      NULL),
                  24, CONTRACT_SYS_DEVICE_OP_SUSPEND, CMD_DIR_READ);
  assert_call_err(ERR_DEV_UNKNOWN_OP, op_write(24, CONTRACT_SYS_DEVICE_OP_INFO), 24, CONTRACT_SYS_DEVICE_OP_INFO,
                  CMD_DIR_WRITE);
  assert_call_err(ERR_DEV_UNKNOWN_OP, op_write(24, CONTRACT_SYS_DEVICE_OP_LIST), 24, CONTRACT_SYS_DEVICE_OP_LIST,
                  CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(24).suspended);
}

/* ---- REMOVE ----------------------------------------------------------------------------------------------------- */

void test_remove_suspends_the_device_then_releases_its_resources_last_first(void) {
  TEST_ASSERT_NULL(create_tdev(25, tcfg(3, NONE, NONE, NONE)));
  tspy_trace[0] = '\0';
  const uint8_t gen = sys_device_gen(25);

  TEST_ASSERT_NULL(op_write(25, CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_EQUAL_STRING("S25 L252 L251 L250 ", tspy_trace);
  TEST_ASSERT_FALSE(exists(25));
  TEST_ASSERT_EQUAL_UINT32(1, evs_of(SYS_DEVICE_EV_REMOVED, 25));
  TEST_ASSERT_EQUAL_UINT8(gen, ev_gen(s_dev_events.count - 1));
  TEST_ASSERT_EQUAL_UINT32(0, evs_of(SYS_DEVICE_EV_SUSPENDED, 25)); /* the change is REMOVED */
}

void test_remove_of_a_suspended_device_runs_no_suspend(void) {
  TEST_ASSERT_NULL(create_tdev(25, tcfg(1, NONE, NONE, NONE)));
  TEST_ASSERT_NULL(op_write(25, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  tspy_trace[0] = '\0';

  TEST_ASSERT_NULL(op_write(25, CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_EQUAL_STRING("L250 ", tspy_trace);
}

void test_remove_frees_the_id_when_suspend_and_the_releases_fail_and_keeps_the_first_error(void) {
  TEST_ASSERT_NULL(create_tdev(21, tcfg(2, NONE, NONE, NONE)));
  tspy_fail[21] = FAIL_SUSPEND | FAIL_RELEASE;
  tspy_trace[0] = '\0';

  err_h e = op_write(21, CONTRACT_SYS_DEVICE_OP_REMOVE);

  const err_h cause = unwrap(e, 21, CONTRACT_SYS_DEVICE_OP_REMOVE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_UINT8(21, ERR_DATA(cause, ERR_T_LOW)->a); /* suspend()'s, not a release's */
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("S21 L211 L210 ", tspy_trace);
  TEST_ASSERT_FALSE(exists(21));
  tspy_fail[21] = 0;
  TEST_ASSERT_NULL(create_tdev(21, tcfg(2, NONE, NONE, NONE))); /* the resources' nodes were let go */
}

void test_remove_whose_release_fails_gives_the_first_release_error(void) {
  TEST_ASSERT_NULL(create_tdev(21, tcfg(2, NONE, NONE, NONE)));
  tspy_fail[21] = FAIL_RELEASE;

  err_h e = op_write(21, CONTRACT_SYS_DEVICE_OP_REMOVE);

  TEST_ASSERT_EQUAL_UINT8(211, ERR_DATA(unwrap(e, 21, CONTRACT_SYS_DEVICE_OP_REMOVE, CMD_DIR_WRITE), ERR_T_LOW)->a);
  err_free(e);
  TEST_ASSERT_FALSE(exists(21));
}

void test_remove_of_a_free_id_is_not_found(void) {
  const err_h e = op_write(27, CONTRACT_SYS_DEVICE_OP_REMOVE);

  assert_call_err(ERR_DEV_NOT_FOUND, e, 27, CONTRACT_SYS_DEVICE_OP_REMOVE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_UINT32(0, s_dev_events.count);
}

/* ---- resources -------------------------------------------------------------------------------------------------- */

static err_h never(void* arg) {
  (void)arg;
  TEST_FAIL_MESSAGE("released");
  return NULL;
}

void test_res_add_refuses_no_node_no_release_and_a_node_added_already(void) {
  sys_device_res_t node = {0};
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_res_add(28, NULL, never, NULL));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_res_add(28, &node, NULL, NULL));
  node.release = never;
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_res_add(28, &node, never, NULL));
}

void test_res_add_without_the_owners_lock_is_refused_and_leaves_the_node_not_added(void) {
  mk(28);
  sys_device_res_t node = {0};

  err_h e = sys_device_res_add(28, &node, never, &node);

  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_NOT_LOCKED, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(28, ERR_DATA(e, ERR_DEV_NOT_LOCKED)->id);
  err_free(e);
  TEST_ASSERT_NULL(node.release);
  e = sys_device_res_add(SYS_DEVICE_COUNT, &node, never, &node);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_ID, err_tag(e));
  err_free(e);
  TEST_ASSERT_NULL(node.release);
}
