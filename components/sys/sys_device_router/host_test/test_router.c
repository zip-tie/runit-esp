/**
 * @file test_router.c
 * @brief The registry's remote interface (sys_device_router.md), through router_route() from the root key: a frame's
 *        op runs on its device with the frame's args, a local op is refused, a lifecycle write to "none" is a sweep and
 *        a LIST read to "none" the list, any other op to "none" is refused, and so are a short frame and a direction
 *        that is neither read nor write.
 *
 * It uses the sys_device suite's test drivers and setup (devtest.h): this suite builds with that suite's support files.
 */
#include "../../sys_device/host_test/devtest.h"
#include "sys_device_router.h"

static uint8_t s_buf[256];
static cmd_out_t s_out;

void setUp(void) {
  dev_setup();
  memset(s_buf, 0, sizeof s_buf);
  s_out = (cmd_out_t){.data = s_buf, .cap = sizeof s_buf, .len = 0};
}

void tearDown(void) {
  dev_teardown();
}

/** @brief Routes [MODULE_ID_SYS_DEVICE][dir][id][op][args] from the root. */
static err_h route(cmd_dir_e dir, uint8_t id, uint16_t op, const void* args, uint32_t len) {
  uint8_t frame[1 + sizeof(sys_device_router_hdr_t) + 16];
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(16, len);
  frame[0] = MODULE_ID_SYS_DEVICE;
  const sys_device_router_hdr_t h = {.dir = dir, .id = id, .op = op};
  memcpy(frame + 1, &h, sizeof h);
  if (len > 0) {
    memcpy(frame + 1 + sizeof h, args, len);
  }
  return router_route((cmd_in_t){.data = frame, .len = 1 + sizeof h + len}, &s_out);
}

/** @brief Gives what ERR_ROUTER_KEY{MODULE_ID_SYS_DEVICE} wraps (still owned by `e`). */
static err_h under_key(err_h e) {
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_KEY, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(MODULE_ID_SYS_DEVICE, ERR_DATA(e, ERR_ROUTER_KEY)->key);
  return err_cause(e);
}

/** @brief Whether device `id` is suspended: its INFO says so. */
static bool suspended(uint8_t id) {
  return info_of(id).suspended != 0u;
}

/** @brief Asserts `e` is the refusal of `op` sent to SYS_DEVICE_ID_NONE, and frees it: a write is a sweep of an op that
 * has none, a read a call of a device no one has. */
static void assert_to_none_refused(err_h e, uint16_t op, cmd_dir_e dir) {
  if (dir == CMD_DIR_WRITE) {
    TEST_ASSERT_EQUAL_HEX32(ERR_DEV_UNKNOWN_OP, err_tag(under_key(e)));
    TEST_ASSERT_EQUAL_HEX16(op, ERR_DATA(under_key(e), ERR_DEV_UNKNOWN_OP)->op);
  } else {
    TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_ID, err_tag(unwrap(under_key(e), NONE, op, dir)));
  }
  err_free(e);
}

void test_a_read_runs_on_the_device_with_the_frame_s_args(void) {
  mk(5);
  TEST_ASSERT_NULL(level_w(5, 1, 0x0BCD));
  const tc_ch_t key = {.ch = 1};
  TEST_ASSERT_NULL(route(CMD_DIR_READ, 5, TC_OP_LEVEL, &key, sizeof key));
  TEST_ASSERT_EQUAL_UINT32(sizeof(tc_level_t), s_out.len);
  tc_level_t got;
  memcpy(&got, s_buf, sizeof got);
  TEST_ASSERT_EQUAL_UINT8(1, got.ch);
  TEST_ASSERT_EQUAL_HEX16(0x0BCD, got.v);
  TEST_ASSERT_EQUAL_UINT8(5, tspy_seen[5].self);
}

void test_a_write_runs_on_the_device_with_the_frame_s_args(void) {
  mk(5);
  mk(6);
  const tc_level_t v = {.ch = 0, .v = 77};
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, 6, TC_OP_LEVEL, &v, sizeof v));
  TEST_ASSERT_EQUAL_UINT16(77, level_of(6, 0));
  TEST_ASSERT_EQUAL_UINT16(0, level_of(5, 0));
  TEST_ASSERT_EQUAL_UINT32(0, s_out.len);
}

void test_the_args_are_what_follows_the_header(void) {
  mk(5);
  tspy_reset();
  const uint8_t two[2] = {1, 2};
  err_h e = route(CMD_DIR_WRITE, 5, TC_OP_ALWAYS, two, sizeof two);
  const err_h cause = unwrap(under_key(e), 5, TC_OP_ALWAYS, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT16(2, ERR_DATA(cause, ERR_CMD_BAD_LEN)->got);
  TEST_ASSERT_EQUAL_UINT16(sizeof(tc_byte_t), ERR_DATA(cause, ERR_CMD_BAD_LEN)->need);
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, 5, TC_OP_ALWAYS, two, 1));
  TEST_ASSERT_EQUAL_STRING("A5 ", tspy_trace);
}

void test_a_local_op_is_refused(void) {
  mk(5);
  uint32_t seen = 0xFFFFu;
  const tc_ptr_t args = {.p = &seen};
  err_h e = route(CMD_DIR_WRITE, 5, TC_OP_LOCAL, &args, sizeof args);
  err_h in = under_key(e);
  for (uint32_t i = 0; i < 3 && err_tag(in) != ERR_DEV_LOCAL_OP; i++) {
    in = err_cause(in);
  }
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_LOCAL_OP, err_tag(in));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0xFFFFu, seen);
}

void test_a_lifecycle_write_to_none_is_a_sweep(void) {
  mk(5);
  mk(6);
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, NONE, CONTRACT_SYS_DEVICE_OP_SUSPEND, NULL, 0));
  TEST_ASSERT_TRUE(suspended(5));
  TEST_ASSERT_TRUE(suspended(6));
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, NONE, CONTRACT_SYS_DEVICE_OP_RESUME, NULL, 0));
  TEST_ASSERT_FALSE(suspended(5));
  TEST_ASSERT_FALSE(suspended(6));
  tspy_reset();
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, NONE, CONTRACT_SYS_DEVICE_OP_RESET, NULL, 0));
  TEST_ASSERT_NOT_NULL(strstr(tspy_trace, "X5 "));
  TEST_ASSERT_NOT_NULL(strstr(tspy_trace, "X6 "));
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, NONE, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0));
  TEST_ASSERT_FALSE(exists(5));
  TEST_ASSERT_FALSE(exists(6));
  TEST_ASSERT_EQUAL_UINT32(s_kept, listed());
}

void test_a_lifecycle_write_to_a_device_is_that_device_s(void) {
  mk(5);
  mk(6);
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, 5, CONTRACT_SYS_DEVICE_OP_SUSPEND, NULL, 0));
  TEST_ASSERT_TRUE(suspended(5));
  TEST_ASSERT_FALSE(suspended(6));
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, 5, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0));
  TEST_ASSERT_FALSE(exists(5));
  TEST_ASSERT_TRUE(exists(6));
}

void test_a_lifecycle_read_to_none_is_no_sweep(void) {
  mk(5);
  const uint16_t ops[] = {CONTRACT_SYS_DEVICE_OP_SUSPEND, CONTRACT_SYS_DEVICE_OP_REMOVE};
  for (uint32_t i = 0; i < 2; i++) {
    assert_to_none_refused(route(CMD_DIR_READ, NONE, ops[i], NULL, 0), ops[i], CMD_DIR_READ);
  }
  TEST_ASSERT_FALSE(suspended(5));
  TEST_ASSERT_TRUE(exists(5));
  TEST_ASSERT_NULL(strstr(tspy_trace, "S5"));
}

void test_a_list_read_to_none_lists_every_device(void) {
  mk(5);
  mk_plain(40, 0);
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, 40, CONTRACT_SYS_DEVICE_OP_SUSPEND, NULL, 0));
  TEST_ASSERT_NULL(route(CMD_DIR_READ, NONE, CONTRACT_SYS_DEVICE_OP_LIST, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32((2 + s_kept) * sizeof(sys_device_list_row_t), s_out.len);
  sys_device_list_row_t rows[2];
  memcpy(rows, s_buf, sizeof rows);
  TEST_ASSERT_EQUAL_UINT8(5, rows[0].id);
  TEST_ASSERT_EQUAL_HEX16(TDEV_TYPE_ID, rows[0].type_id);
  TEST_ASSERT_EQUAL_UINT8(0, rows[0].suspended);
  TEST_ASSERT_EQUAL_UINT8(40, rows[1].id);
  TEST_ASSERT_EQUAL_HEX16(TPLAIN_TYPE_ID, rows[1].type_id);
  TEST_ASSERT_EQUAL_UINT8(1, rows[1].suspended);
}

void test_a_list_other_than_a_read_to_none_is_no_list(void) {
  mk(5);
  assert_to_none_refused(route(CMD_DIR_WRITE, NONE, CONTRACT_SYS_DEVICE_OP_LIST, NULL, 0), CONTRACT_SYS_DEVICE_OP_LIST,
                         CMD_DIR_WRITE);
  err_h e = route(CMD_DIR_READ, 5, CONTRACT_SYS_DEVICE_OP_LIST, NULL, 0);
  TEST_ASSERT_NOT_NULL(e);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, s_out.len);
}

void test_another_op_to_none_is_refused(void) {
  mk(5);
  const tc_level_t v = {.ch = 0, .v = 9};
  assert_to_none_refused(route(CMD_DIR_WRITE, NONE, TC_OP_LEVEL, &v, sizeof v), TC_OP_LEVEL, CMD_DIR_WRITE);
  assert_to_none_refused(route(CMD_DIR_WRITE, NONE, CONTRACT_SYS_DEVICE_OP_CREATE, NULL, 0), CONTRACT_SYS_DEVICE_OP_CREATE,
                         CMD_DIR_WRITE);
  assert_to_none_refused(route(CMD_DIR_READ, NONE, CONTRACT_SYS_DEVICE_OP_INFO, NULL, 0), CONTRACT_SYS_DEVICE_OP_INFO,
                         CMD_DIR_READ);
  TEST_ASSERT_EQUAL_UINT16(0, level_of(5, 0));
}

void test_a_frame_shorter_than_the_header_is_a_bad_length(void) {
  const uint8_t frame[4] = {MODULE_ID_SYS_DEVICE, CMD_DIR_READ, NONE, 0x08};
  for (uint32_t len = 1; len <= sizeof frame; len++) {
    err_h e = router_route((cmd_in_t){.data = frame, .len = len}, &s_out);
    const err_h cause = under_key(e);
    TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(cause));
    TEST_ASSERT_EQUAL_UINT16(len - 1u, ERR_DATA(cause, ERR_CMD_BAD_LEN)->got);
    TEST_ASSERT_EQUAL_UINT16(sizeof(sys_device_router_hdr_t), ERR_DATA(cause, ERR_CMD_BAD_LEN)->need);
    err_free(e);
  }
  err_h e = sys_device_router(NULL, (cmd_in_t){.data = frame, .len = 0}, &s_out);  // no key at all
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(0, ERR_DATA(e, ERR_CMD_BAD_LEN)->got);
  err_free(e);
}

void test_a_direction_that_is_neither_read_nor_write_is_refused(void) {
  mk(5);
  tspy_reset();
  const tc_level_t v = {.ch = 0, .v = 9};
  const uint8_t ids[] = {5, NONE};
  for (uint32_t i = 0; i < 2; i++) {
    err_h e = route(2, ids[i], TC_OP_LEVEL, &v, sizeof v);
    const err_h cause = under_key(e);
    TEST_ASSERT_EQUAL_HEX32(ERR_CMD_DIRECTION, err_tag(cause));
    TEST_ASSERT_EQUAL_UINT8(2, ERR_DATA(cause, ERR_CMD_DIRECTION)->dir);
    err_free(e);
  }
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
  TEST_ASSERT_EQUAL_UINT16(0, level_of(5, 0));
}

void test_the_header_alone_is_an_op_without_args(void) {
  mk(5);
  TEST_ASSERT_NULL(route(CMD_DIR_READ, 5, TC_OP_DIRECT, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(sizeof(tc_byte_t), s_out.len);
  TEST_ASSERT_EQUAL_UINT8(5, s_buf[0]);
}

/* Last: the system device stays to the end of the file. */
void test_a_system_device_is_not_removed(void) {
  const tplain_cfg_t cfg = {0};
  TEST_ASSERT_NULL(sys_device_create_system(62, TPLAIN_TYPE_ID, &cfg, sizeof cfg));
  s_kept++;
  err_h e = route(CMD_DIR_WRITE, 62, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SYSTEM, err_tag(unwrap(under_key(e), 62, CONTRACT_SYS_DEVICE_OP_REMOVE,
                                                            CMD_DIR_WRITE)));
  err_free(e);
  TEST_ASSERT_TRUE(exists(62));
}
