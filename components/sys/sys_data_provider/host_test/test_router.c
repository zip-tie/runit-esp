/**
 * @file test_router.c
 * @brief The router of MODULE_ID_PROVIDER (router/sys_data_provider_router.c): the header [dir][id][op u16] after the
 *        key, a frame too short refused; CREATE [type][flags][cfg] with its SYSTEM flag; REMOVE; LIST [count][rows]
 *        and an answer that does not fit; an op of the contract in the wrong direction or unknown refused; a driver's
 *        own op with its args; the router reached through router_route.
 */
#include "host_err.h"
#include "provtest.h"

#include "router.h"

#define OP_CREATE ((uint16_t)((MODULE_ID_PROVIDER << 8) | 0x00u))
#define OP_REMOVE ((uint16_t)((MODULE_ID_PROVIDER << 8) | 0x01u))
#define OP_LIST   ((uint16_t)((MODULE_ID_PROVIDER << 8) | 0x02u))

void setUp(void) {
  prov_setup();
}

void tearDown(void) {
  prov_teardown();
}

static err_h tprov_bare_create(sys_data_provider_t* p, const void* cfg) {
  (void)p, (void)cfg;
  return NULL;
}

static void tprov_bare_remove(sys_data_provider_t* p) {
  (void)p;
}

static void tprov_bare_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                          cmd_in_t body) {
  (void)self, (void)from, (void)flags, (void)head, (void)body;
}

static uint8_t s_frame[64];
static uint8_t s_ans[64];
static uint32_t s_ans_len;

/** @brief Sends [key][dir][id][op][args] to the router, its answer into s_ans with room for `cap` bytes. */
static err_h call_cap(cmd_dir_e dir, uint8_t id, uint16_t op, const uint8_t* args, uint32_t len, uint32_t cap) {
  s_frame[0] = MODULE_ID_PROVIDER;
  const sys_data_provider_router_hdr_t h = {.dir = dir, .id = id, .op = op};
  memcpy(s_frame + 1, &h, sizeof h);
  if (len > 0) {
    memcpy(s_frame + 1 + sizeof h, args, len);
  }
  memset(s_ans, 0xA5, sizeof s_ans);
  cmd_out_t out = {.data = s_ans, .cap = cap, .len = 0};
  const err_h e = sys_data_provider_router(NULL, (cmd_in_t){.data = s_frame, .len = 1 + sizeof h + len}, &out);
  s_ans_len = out.len;
  return e;
}

static err_h call(cmd_dir_e dir, uint8_t id, uint16_t op, const uint8_t* args, uint32_t len) {
  return call_cap(dir, id, op, args, len, sizeof s_ans);
}

/** @brief CREATE of TPA `id` with `flags`, its create() setting `state`. */
static err_h create_a(uint8_t id, uint8_t flags, sys_data_provider_state_e state) {
  const uint8_t args[2 + sizeof(tpa_cfg_t)] = {TPA, flags, state, 0};
  return call(CMD_DIR_WRITE, id, OP_CREATE, args, sizeof args);
}

void test_a_frame_shorter_than_its_header_is_refused(void) {
  cmd_out_t out = {.data = s_ans, .cap = sizeof s_ans, .len = 0};
  const uint8_t frame[4] = {MODULE_ID_PROVIDER, CMD_DIR_READ, 5, 0};
  assert_bad_len(0, 4, sys_data_provider_router(NULL, (cmd_in_t){.data = frame, .len = 0}, &out));
  assert_bad_len(0, 4, sys_data_provider_router(NULL, (cmd_in_t){.data = frame, .len = 1}, &out));
  assert_bad_len(3, 4, sys_data_provider_router(NULL, (cmd_in_t){.data = frame, .len = 4}, &out));
  TEST_ASSERT_EQUAL_UINT32(0, out.len);
}

void test_create_makes_the_provider_its_args_name(void) {
  TEST_ASSERT_NULL(create_a(5, 0, SYS_DATA_PROVIDER_STATE_FRAMED));
  TEST_ASSERT_EQUAL_UINT32(0, s_ans_len);
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_FRAMED, sys_data_provider_state(5));
  const uint8_t b[] = {TPB, 0, 1, 2, 3};
  TEST_ASSERT_NULL(call(CMD_DIR_WRITE, 6, OP_CREATE, b, sizeof b));
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_WIRED, sys_data_provider_state(6));
  assert_bad_len(2, sizeof(tpb_cfg_t), call(CMD_DIR_WRITE, 7, OP_CREATE, b, 4));  // the cfg's own size checked
}

void test_create_of_a_type_without_a_cfg_takes_only_type_and_flags(void) {
  static const sys_data_provider_type_t bare = {.type = 0xD5, .cfg_size = 0, .create = tprov_bare_create,
                                                .remove = tprov_bare_remove, .in = tprov_bare_in};
  sys_data_provider_type_register(&bare);  // a type of the test file's: registered once
  const uint8_t args[2] = {0xD5, 0};
  TEST_ASSERT_NULL(call(CMD_DIR_WRITE, 5, OP_CREATE, args, sizeof args));
  TEST_ASSERT_TRUE(listed(5));
}

void test_create_s_flags_bit_0_makes_it_system(void) {
  TEST_ASSERT_NULL(create_a(42, SYS_DATA_PROVIDER_CREATE_SYSTEM, 0));
  s_kept++;
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_SYSTEM, sys_data_provider_state(42));
  assert_prov_err(ERR_PROV_SYSTEM, 42, call(CMD_DIR_WRITE, 42, OP_REMOVE, NULL, 0));
  TEST_ASSERT_NULL(create_a(5, 0xFE, 0));  // the other bits are not SYSTEM
  TEST_ASSERT_EQUAL_HEX8(0, sys_data_provider_state(5));
}

void test_create_needs_its_type_and_flags(void) {
  const uint8_t args[1] = {TPA};
  assert_bad_len(0, 2, call(CMD_DIR_WRITE, 5, OP_CREATE, NULL, 0));
  assert_bad_len(1, 2, call(CMD_DIR_WRITE, 5, OP_CREATE, args, 1));
  TEST_ASSERT_FALSE(listed(5));
}

void test_remove_removes_the_header_s_id(void) {
  TEST_ASSERT_NULL(create_a(5, 0, 0));
  TEST_ASSERT_NULL(create_a(6, 0, 0));
  TEST_ASSERT_NULL(call(CMD_DIR_WRITE, 6, OP_REMOVE, NULL, 0));
  TEST_ASSERT_TRUE(listed(5));
  TEST_ASSERT_FALSE(listed(6));
  assert_prov_err(ERR_PROV_NOT_FOUND, 6, call(CMD_DIR_WRITE, 6, OP_REMOVE, NULL, 0));
}

void test_list_answers_the_count_and_the_rows(void) {
  TEST_ASSERT_NULL(call(CMD_DIR_READ, SYS_DATA_PROVIDER_ID_NONE, OP_LIST, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(1 + 3 * s_kept, s_ans_len);
  TEST_ASSERT_EQUAL_UINT8(s_kept, s_ans[0]);
  TEST_ASSERT_NULL(create_a(5, 0, SYS_DATA_PROVIDER_STATE_UP));
  const uint8_t b[] = {TPB, 0, 1, 2, 3};
  TEST_ASSERT_NULL(call(CMD_DIR_WRITE, 6, OP_CREATE, b, sizeof b));
  TEST_ASSERT_NULL(call(CMD_DIR_READ, 0, OP_LIST, NULL, 0));  // any id
  TEST_ASSERT_EQUAL_UINT32(1 + 3 * (s_kept + 2), s_ans_len);
  TEST_ASSERT_EQUAL_UINT8(s_kept + 2, s_ans[0]);
  const uint8_t* row = s_ans + 1 + 3 * s_kept;
  const uint8_t want[] = {5, TPA, SYS_DATA_PROVIDER_STATE_UP, 6, TPB, SYS_DATA_PROVIDER_STATE_WIRED};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, row, sizeof want);
}

void test_list_that_does_not_fit_is_out_full(void) {
  TEST_ASSERT_NULL(create_a(5, 0, 0));
  const uint32_t whole = 1 + 3 * (s_kept + 1);
  TEST_ASSERT_NULL(call_cap(CMD_DIR_READ, 0, OP_LIST, NULL, 0, whole));
  TEST_ASSERT_EQUAL_UINT32(whole, s_ans_len);
  TEST_ASSERT_ERR_ONLY(ERR_CMD_OUT_FULL, call_cap(CMD_DIR_READ, 0, OP_LIST, NULL, 0, whole - 1));
  TEST_ASSERT_ERR_ONLY(ERR_CMD_OUT_FULL, call_cap(CMD_DIR_READ, 0, OP_LIST, NULL, 0, 0));
}

void test_a_contract_op_in_the_wrong_direction_or_unknown_is_refused(void) {
  TEST_ASSERT_NULL(create_a(5, 0, 0));
  const uint8_t args[2 + sizeof(tpa_cfg_t)] = {TPA, 0, 0, 0};
  assert_unknown_op(OP_CREATE, call(CMD_DIR_READ, 6, OP_CREATE, args, sizeof args));
  TEST_ASSERT_FALSE(listed(6));
  assert_unknown_op(OP_REMOVE, call(CMD_DIR_READ, 5, OP_REMOVE, NULL, 0));
  TEST_ASSERT_TRUE(listed(5));
  assert_unknown_op(OP_LIST, call(CMD_DIR_WRITE, 5, OP_LIST, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(0, s_ans_len);
  const uint16_t other = (uint16_t)((MODULE_ID_PROVIDER << 8) | 0x03u);
  assert_unknown_op(other, call(CMD_DIR_READ, 5, other, NULL, 0));
  assert_unknown_op(0xFE01, call(CMD_DIR_READ, 5, 0xFE01, NULL, 0));
  assert_unknown_op(OP_CREATE, call(7, 6, OP_CREATE, args, sizeof args));  // neither direction
  TEST_ASSERT_FALSE(listed(6));
}

void test_an_own_op_reaches_the_driver_with_its_args(void) {
  TEST_ASSERT_NULL(create_a(5, 0, 0));
  const uint8_t v = 41;
  TEST_ASSERT_NULL(call(CMD_DIR_WRITE, 5, OP_VAL, &v, 1));
  TEST_ASSERT_NULL(call(CMD_DIR_READ, 5, OP_VAL, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(1, s_ans_len);
  TEST_ASSERT_EQUAL_UINT8(42, s_ans[0]);
  assert_prov_err(ERR_PROV_NOT_FOUND, 6, call(CMD_DIR_READ, 6, OP_VAL, NULL, 0));
  assert_unknown_op(OP_COUNT, call(CMD_DIR_WRITE, 5, OP_COUNT, &v, 1));
}

void test_router_route_reaches_the_module(void) {
  const sys_data_provider_router_hdr_t h = {.dir = CMD_DIR_READ, .id = 0, .op = OP_LIST};
  uint8_t frame[1 + sizeof h] = {MODULE_ID_PROVIDER};
  memcpy(frame + 1, &h, sizeof h);
  cmd_out_t out = {.data = s_ans, .cap = sizeof s_ans, .len = 0};
  TEST_ASSERT_NULL(router_route((cmd_in_t){.data = frame, .len = sizeof frame}, &out));
  TEST_ASSERT_EQUAL_UINT32(1 + 3 * s_kept, out.len);
  TEST_ASSERT_EQUAL_UINT8(s_kept, s_ans[0]);
}
