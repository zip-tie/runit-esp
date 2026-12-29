/**
 * @file test_router.c
 * @brief The tree of routers (router.md): the root finds the module by its key, the module finds the op and its side,
 *        and each level wraps a failure with where it passed. Two test modules are at the root (keys 0xF0, 0xF1).
 */
#include <stdarg.h>
#include <string.h>

#include "router.h"
#include "router_table.h"

#include "host_test.h"

/* ---- the test modules ------------------------------------------------------------------------------------------- */

typedef struct __attribute__((packed)) {
  uint16_t mv;
  uint8_t on;
} psu_t;

#define TA_OPERATIONS(X, P)                         \
  X(P, OP_PSU,   0x03, cmd_none_t, psu_t,      0)   \
  X(P, OP_LEVEL, 0x07, uint8_t,    uint16_t,   0)   \
  X(P, OP_FAIL,  0x09, cmd_none_t, cmd_none_t, 0)   \
  X(P, OP_GO,    0x0B, cmd_none_t, uint8_t,    0)
CMD_TABLE_DECLARE(TA)

static psu_t s_psu = {.mv = 0x1234, .on = 1};
static uint32_t s_sets;
static void* s_ctx_seen;

static err_h get_psu(psu_t* out) {
  *out = s_psu;
  return NULL;
}

static err_h set_psu(const psu_t* value) {
  s_sets++;
  s_psu = *value;
  return NULL;
}

ROUTER_GETTER(TA, OP_PSU, get_psu)
ROUTER_SETTER(TA, OP_PSU, set_psu)

/** @brief The level of a channel: channel * 0x100 + 1. */
ROUTER_READ(TA, OP_LEVEL) {
  s_ctx_seen = c;
  *value = (uint16_t)(*args * 0x100u + 1u);
  return NULL;
}

/** @brief Writes part of an answer, then fails. */
ROUTER_READ_OUT(TA, OP_FAIL) {
  ERR_TRY(cmd_reply(out, "xy", 2));
  return ERR_NEW(ERR_BAD_ARG);
}

ROUTER_WRITE(TA, OP_GO) {
  s_sets += *args;
  return NULL;
}

static const router_op_t k_ta_ops[] = {
    ROUTER_ENTRY(TA, OP_PSU),
    ROUTER_ENTRY_R(TA, OP_LEVEL),
    ROUTER_ENTRY_R(TA, OP_FAIL),
    ROUTER_ENTRY_W(TA, OP_GO),
};
ROUTER_MODULE(static ta_router, k_ta_ops)
ROUTER_MODULE_REGISTER(0xF0, ta_router)

#define TB_OPERATIONS(X, P) X(P, OP_ID, 0x01, cmd_none_t, uint8_t, 0)
CMD_TABLE_DECLARE(TB)
ROUTER_READ(TB, OP_ID) {
  *value = 0xB0;
  return NULL;
}
static const router_op_t k_tb_ops[] = {ROUTER_ENTRY_R(TB, OP_ID)};
ROUTER_MODULE(static tb_router, k_tb_ops)
ROUTER_MODULE_REGISTER(0xF1, tb_router)

/* ---- helpers ---------------------------------------------------------------------------------------------------- */

static uint8_t s_buf[16];
static cmd_out_t s_out;

void setUp(void) {
  memset(s_buf, 0, sizeof s_buf);
  s_out = (cmd_out_t){.data = s_buf, .cap = sizeof s_buf, .len = 7};
  s_psu = (psu_t){.mv = 0x1234, .on = 1};
  s_sets = 0;
  s_ctx_seen = (void*)1;
}

/** @brief Routes the bytes from the root. */
static err_h route(const uint8_t* frame, uint32_t len) {
  return router_route((cmd_in_t){.data = frame, .len = len}, &s_out);
}

/**
 * @brief Asserts a chain's tags, outermost first, and frees it.
 * @param e    The chain.
 * @param n    How many tags follow.
 */
static void assert_chain(err_h e, uint32_t n, ...) {
  va_list tags;
  va_start(tags, n);
  err_h node = e;
  for (uint32_t i = 0; i < n; i++) {
    TEST_ASSERT_NOT_NULL_MESSAGE(node, "the chain is shorter");
    TEST_ASSERT_EQUAL_HEX32(va_arg(tags, uint32_t), err_tag(node));
    node = err_cause(node);
  }
  va_end(tags);
  TEST_ASSERT_NULL_MESSAGE(node, "the chain is longer");
  err_free(e);
}

/* ---- routing ---------------------------------------------------------------------------------------------------- */

void test_router_route_runs_the_read_of_the_op_of_the_module_of_the_key(void) {
  static const uint8_t frame[] = {0xF0, CMD_DIR_READ, 0x03};
  static const uint8_t want[] = {0x34, 0x12, 0x01};

  TEST_ASSERT_NULL(route(frame, sizeof frame));

  TEST_ASSERT_EQUAL_UINT32(3, s_out.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s_buf, sizeof want);
}

void test_router_route_runs_the_write_of_the_op_with_the_args_after_the_code(void) {
  static const uint8_t frame[] = {0xF0, CMD_DIR_WRITE, 0x03, 0x88, 0x13, 0x00};

  TEST_ASSERT_NULL(route(frame, sizeof frame));

  TEST_ASSERT_EQUAL_UINT32(1, s_sets);
  TEST_ASSERT_EQUAL_HEX16(0x1388, s_psu.mv);
  TEST_ASSERT_EQUAL_UINT8(0, s_psu.on);
  TEST_ASSERT_EQUAL_UINT32(0, s_out.len); /* a write answers nothing; the old length is gone */
}

void test_router_route_passes_the_key_of_a_read_as_its_args(void) {
  static const uint8_t frame[] = {0xF0, CMD_DIR_READ, 0x07, 0x02};
  static const uint8_t want[] = {0x01, 0x02};

  TEST_ASSERT_NULL(route(frame, sizeof frame));

  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s_buf, 2);
  TEST_ASSERT_NULL(s_ctx_seen); /* the root gives no ctx */
}

void test_router_route_reaches_every_module_of_the_root(void) {
  static const uint8_t frame[] = {0xF1, CMD_DIR_READ, 0x01};

  TEST_ASSERT_NULL(route(frame, sizeof frame));

  TEST_ASSERT_EQUAL_UINT32(1, s_out.len);
  TEST_ASSERT_EQUAL_HEX8(0xB0, s_buf[0]);
}

void test_router_route_finds_an_op_past_the_first_row(void) {
  static const uint8_t frame[] = {0xF0, CMD_DIR_WRITE, 0x0B, 0x05};

  TEST_ASSERT_NULL(route(frame, sizeof frame));

  TEST_ASSERT_EQUAL_UINT32(5, s_sets);
}

/* ---- what the route refuses, and where ---------------------------------------------------------------------------- */

void test_router_route_of_nothing_is_no_key(void) {
  assert_chain(route(NULL, 0), 1, ERR_ROUTER_NO_KEY);
  TEST_ASSERT_EQUAL_UINT32(0, s_out.len);
}

void test_router_route_of_a_key_no_module_has_is_unknown_key(void) {
  static const uint8_t frame[] = {0xF2, CMD_DIR_READ, 0x03};

  err_h e = route(frame, sizeof frame);

  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_UNKNOWN_KEY, err_tag(e));
  TEST_ASSERT_EQUAL_HEX8(0xF2, ERR_DATA(e, ERR_ROUTER_UNKNOWN_KEY)->key);
  assert_chain(e, 1, ERR_ROUTER_UNKNOWN_KEY);
}

void test_router_route_of_a_key_alone_or_with_no_code_is_no_key_under_the_key(void) {
  static const uint8_t key_only[] = {0xF0};
  static const uint8_t no_code[] = {0xF0, CMD_DIR_READ};

  err_h a = route(key_only, sizeof key_only);
  TEST_ASSERT_EQUAL_HEX8(0xF0, ERR_DATA(a, ERR_ROUTER_KEY)->key);
  assert_chain(a, 2, ERR_ROUTER_KEY, ERR_ROUTER_NO_KEY);
  assert_chain(route(no_code, sizeof no_code), 2, ERR_ROUTER_KEY, ERR_ROUTER_NO_KEY);
}

void test_router_route_of_an_op_the_module_lacks_is_unknown_op_under_the_key(void) {
  static const uint8_t frame[] = {0xF0, CMD_DIR_READ, 0x04};

  err_h e = route(frame, sizeof frame);

  TEST_ASSERT_EQUAL_HEX8(0x04, ERR_DATA(err_cause(e), ERR_ROUTER_UNKNOWN_OP)->code);
  assert_chain(e, 2, ERR_ROUTER_KEY, ERR_ROUTER_UNKNOWN_OP);
}

void test_router_route_of_a_side_the_op_lacks_is_direction_under_the_op(void) {
  static const uint8_t write_of_a_read[] = {0xF0, CMD_DIR_WRITE, 0x07, 0x00, 0x00};
  static const uint8_t read_of_a_write[] = {0xF0, CMD_DIR_READ, 0x0B};

  err_h w = route(write_of_a_read, sizeof write_of_a_read);
  err_h r = route(read_of_a_write, sizeof read_of_a_write);

  TEST_ASSERT_EQUAL_HEX8(0x07, ERR_DATA(err_cause(w), ERR_ROUTER_OP)->code);
  TEST_ASSERT_EQUAL_UINT8(CMD_DIR_WRITE, ERR_DATA(err_cause(err_cause(w)), ERR_CMD_DIRECTION)->dir);
  assert_chain(w, 3, ERR_ROUTER_KEY, ERR_ROUTER_OP, ERR_CMD_DIRECTION);
  TEST_ASSERT_EQUAL_UINT8(CMD_DIR_READ, ERR_DATA(err_cause(err_cause(r)), ERR_CMD_DIRECTION)->dir);
  assert_chain(r, 3, ERR_ROUTER_KEY, ERR_ROUTER_OP, ERR_CMD_DIRECTION);
}

void test_router_route_of_a_direction_neither_read_nor_write_is_direction(void) {
  static const uint8_t frame[] = {0xF0, 0x02, 0x03}; /* an op with both sides */

  err_h e = route(frame, sizeof frame);

  TEST_ASSERT_EQUAL_UINT8(0x02, ERR_DATA(err_cause(err_cause(e)), ERR_CMD_DIRECTION)->dir);
  assert_chain(e, 3, ERR_ROUTER_KEY, ERR_ROUTER_OP, ERR_CMD_DIRECTION);
  TEST_ASSERT_EQUAL_UINT32(0, s_sets);
}

void test_router_route_of_args_of_another_size_is_the_handlers_bad_len(void) {
  static const uint8_t frame[] = {0xF0, CMD_DIR_WRITE, 0x03, 0x88, 0x13}; /* 2 of 3 bytes */

  err_h e = route(frame, sizeof frame);

  TEST_ASSERT_EQUAL_UINT16(2, ERR_DATA(err_cause(err_cause(e)), ERR_CMD_BAD_LEN)->got);
  assert_chain(e, 3, ERR_ROUTER_KEY, ERR_ROUTER_OP, ERR_CMD_BAD_LEN);
  TEST_ASSERT_EQUAL_UINT32(0, s_sets);
}

void test_router_route_of_a_failing_handler_wraps_its_error_and_drops_its_answer(void) {
  static const uint8_t frame[] = {0xF0, CMD_DIR_READ, 0x09};

  err_h e = route(frame, sizeof frame);

  TEST_ASSERT_EQUAL_HEX8(0xF0, ERR_DATA(e, ERR_ROUTER_KEY)->key);
  TEST_ASSERT_EQUAL_HEX8(0x09, ERR_DATA(err_cause(e), ERR_ROUTER_OP)->code);
  assert_chain(e, 3, ERR_ROUTER_KEY, ERR_ROUTER_OP, ERR_BAD_ARG);
  TEST_ASSERT_EQUAL_UINT32(0, s_out.len); /* the handler had written 2 bytes */
}

/* ---- the calls under the root ----------------------------------------------------------------------------------- */

static err_h entry_a(CMD_F_PARAMS) {
  (void)out;
  s_ctx_seen = ctx;
  return in.len == 2 && in.data[1] == 0x55 ? NULL : ERR_NEW(ERR_BAD_ARG);
}

static err_h entry_b(CMD_F_PARAMS) {
  (void)ctx;
  (void)in;
  (void)out;
  return ERR_NEW(ERR_FULL, .max = 1);
}

void test_router_call_gives_its_ctx_and_the_command_from_the_key_to_the_entry(void) {
  static const router_entry_t table[] = {{.key = 0x10, .fn = entry_b}, {.key = 0x20, .fn = entry_a}};
  static const uint8_t frame[] = {0x20, 0x55};
  int ctx;

  TEST_ASSERT_NULL(router_call(table, 2, &ctx, (cmd_in_t){frame, sizeof frame}, &s_out));

  TEST_ASSERT_EQUAL_PTR(&ctx, s_ctx_seen);
}

void test_router_call_looks_only_at_the_rows_it_is_given(void) {
  static const router_entry_t table[] = {{.key = 0x10, .fn = entry_b}, {.key = 0x20, .fn = entry_a}};
  static const uint8_t frame[] = {0x20, 0x55};

  err_h e = router_call(table, 1, NULL, (cmd_in_t){frame, sizeof frame}, &s_out);

  assert_chain(e, 1, ERR_ROUTER_UNKNOWN_KEY);
}

void test_router_call_wraps_the_entrys_error_in_its_key(void) {
  static const router_entry_t table[] = {{.key = 0x10, .fn = entry_b}};
  static const uint8_t frame[] = {0x10};

  err_h e = router_call(table, 1, NULL, (cmd_in_t){frame, sizeof frame}, &s_out);

  TEST_ASSERT_EQUAL_HEX8(0x10, ERR_DATA(e, ERR_ROUTER_KEY)->key);
  assert_chain(e, 2, ERR_ROUTER_KEY, ERR_FULL);
}

void test_router_call_op_gives_its_ctx_to_the_op(void) {
  static const uint8_t in[] = {CMD_DIR_READ, 0x07, 0x01};
  int ctx;

  TEST_ASSERT_NULL(router_call_op(k_ta_ops, 4, &ctx, (cmd_in_t){in, sizeof in}, &s_out));

  TEST_ASSERT_EQUAL_PTR(&ctx, s_ctx_seen);
  TEST_ASSERT_EQUAL_HEX8(0x01, s_buf[0]);
  TEST_ASSERT_EQUAL_HEX8(0x01, s_buf[1]);
}

void test_router_call_op_looks_only_at_the_rows_it_is_given(void) {
  static const uint8_t in[] = {CMD_DIR_WRITE, 0x0B, 0x01};

  err_h e = router_call_op(k_ta_ops, 3, NULL, (cmd_in_t){in, sizeof in}, &s_out);

  assert_chain(e, 1, ERR_ROUTER_UNKNOWN_OP);
}

void test_router_errors_of_the_route_are_context_and_of_the_refusals_high(void) {
  err_h key = ERR_NEW(ERR_ROUTER_KEY, .key = 1);
  err_h unknown = ERR_NEW(ERR_ROUTER_UNKNOWN_KEY, .key = 1);

  TEST_ASSERT_EQUAL_UINT8(ERR_SEV_NONE, err_sev(key)); /* router.c registered its tags */
  TEST_ASSERT_EQUAL_UINT8(ERR_SEV_HIGH, err_sev(unknown));
  err_free(key);
  err_free(unknown);
}
