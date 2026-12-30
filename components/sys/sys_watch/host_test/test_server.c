/**
 * @file test_server.c
 * @brief Host tests of sys_watch server side (sys_watch.c, router/sys_watch_router.c): ADD/REMOVE/LIST validation
 *        and router ops, periodic and on-change triggers, CRC change detection, max_silence, single error reporting,
 *        oversized-answer self-removal, replacement, SESSION_EV_GONE cleanup, and an entry's way: its owner's session
 *        and the raw outputs.
 */
#include "host_err.h"
#include "../../sys_session/host_test/sesstest.h"

#include "kconfig/sys_watch.h"
#include "router.h"
#include "router_table.h"
#include "sys_watch.h"
#include "sys_watch_internal.h"
#include "sys_watch_router.h"

#define WT_KEY    0x7Au
#define MOD_WATCH DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_WATCH)

#define WT_OPERATIONS(X, P)                       \
  X(P, OP_VAL,  0x01, cmd_none_t, cmd_none_t, 0)  \
  X(P, OP_HUGE, 0x02, cmd_none_t, cmd_none_t, 0)  \
  X(P, OP_MAX,  0x03, cmd_none_t, cmd_none_t, 0)
CMD_TABLE_DECLARE(WT)

static uint8_t s_val[16];
static uint32_t s_val_len;
static bool s_val_fail;
static uint32_t s_val_reads;

ROUTER_READ_OUT(WT, OP_VAL) {
  (void)c, (void)args;
  s_val_reads++;
  if (s_val_fail) {
    return ERR_NEW(ERR_BAD_ARG);
  }
  return cmd_reply(out, s_val, s_val_len);
}

ROUTER_WRITE(WT, OP_VAL) {
  (void)c, (void)args, (void)out;
  return NULL;
}

ROUTER_READ_OUT(WT, OP_HUGE) {
  (void)c, (void)args;
  memset(out->data, 0x55, CMD_DATA_MAX);
  out->len = CMD_DATA_MAX;
  return NULL;
}

ROUTER_READ_OUT(WT, OP_MAX) {
  (void)c, (void)args;
  const uint32_t n = CMD_DATA_MAX - SYS_WATCH_ENTRY_HEAD;
  memset(out->data, 0x66, n);
  out->len = n;
  return NULL;
}

static const router_op_t k_wt_ops[] = {
    ROUTER_ENTRY(WT, OP_VAL),
    ROUTER_ENTRY_R(WT, OP_HUGE),
    ROUTER_ENTRY_R(WT, OP_MAX),
};
ROUTER_MODULE(static wt_router, k_wt_ops)
ROUTER_MODULE_REGISTER(WT_KEY, wt_router)

static const uint8_t k_read_val[] = {WT_KEY, CMD_DIR_READ, WT_OP_VAL};
static const uint8_t k_read_huge[] = {WT_KEY, CMD_DIR_READ, WT_OP_HUGE};
static const uint8_t k_read_max[] = {WT_KEY, CMD_DIR_READ, WT_OP_MAX};
static const uint8_t k_write_val[] = {WT_KEY, CMD_DIR_WRITE, WT_OP_VAL};

/** @brief A board has the sub-ports that open_watcher lists; the test links them. */
static const sys_session_sub_t k_peer_rows[] = {{MODULE_ID_ROUTER, 0}, {MODULE_ID_WATCH, 0}};

static mod_t* s_watch_sink;
static mod_t* s_req_sink;

void setUp(void) {
  sess_setup();
  TEST_ASSERT_NULL(sys_session_set_boards(k_peer_rows, ARRAY_LEN(k_peer_rows)));
  s_val_len = 2;
  s_val[0] = 0x11;
  s_val[1] = 0x22;
  s_val_fail = false;
  s_val_reads = 0;
  s_watch_sink = reg_mod(0, 0x6A);
  s_req_sink = reg_mod(1, 0x6B);
  link_ok(MOD_WATCH, s_watch_sink->port.id);
  link_ok(ROUTER_PORT, s_req_sink->port.id);
}

void tearDown(void) {
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, CMD_SRC_ALL, 0));
  host_idle();
  host_reports_clear();
  sess_teardown();
}

void test_add_validation_and_table_limit(void) {
  const sys_watch_head_t ok = {.id = 1, .trigger = SYS_WATCH_PERIODIC, .period = 2};
  const cmd_in_t rd = {k_read_val, sizeof k_read_val};
  sys_watch_head_t bad = ok;

  bad.id = 0;
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_watch_add(&bad, rd, CLIENT));
  bad = ok;
  bad.period = 0;
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_watch_add(&bad, rd, CLIENT));
  bad = ok;
  bad.trigger = SYS_WATCH_ON_CHANGE + 1;
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_watch_add(&bad, rd, CLIENT));
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_watch_add(&ok, (cmd_in_t){k_read_val, 1}, CLIENT));
  static const uint8_t big[SYS_WATCH_READ_MAX + 1] = {WT_KEY, CMD_DIR_READ};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_watch_add(&ok, (cmd_in_t){big, sizeof big}, CLIENT));
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_watch_add(&ok, rd, CMD_SRC_NONE));
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_watch_add(&ok, rd, CMD_SRC_CLIENT_LAST + 1));

  err_h e = sys_watch_add(&ok, (cmd_in_t){k_write_val, sizeof k_write_val}, CLIENT);
  TEST_ASSERT_EQUAL_HEX32(ERR_WATCH_NOT_READ, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(1, ERR_DATA(e, ERR_WATCH_NOT_READ)->id);
  err_free(e);

  /* Boundary valid args: read.len == 2, read.len == SYS_WATCH_READ_MAX, owner == CMD_SRC_CLIENT_LAST. */
  const uint8_t rd2[2] = {WT_KEY, CMD_DIR_READ};
  uint8_t rdmax[SYS_WATCH_READ_MAX] = {WT_KEY, CMD_DIR_READ};
  const sys_watch_head_t hb1 = {.id = 10, .trigger = SYS_WATCH_PERIODIC, .period = 100};
  const sys_watch_head_t hb2 = {.id = 11, .trigger = SYS_WATCH_PERIODIC, .period = 100};
  TEST_ASSERT_NULL(sys_watch_add(&hb1, (cmd_in_t){rd2, sizeof rd2}, CMD_SRC_CLIENT_LAST));
  TEST_ASSERT_NULL(sys_watch_add(&hb2, (cmd_in_t){rdmax, sizeof rdmax}, CLIENT));
  TEST_ASSERT_NULL(sys_watch_remove(CMD_SRC_CLIENT_LAST, 10));
  TEST_ASSERT_NULL(sys_watch_remove(CLIENT, 11));

  /* Fill all CONFIG_SYS_WATCH_MAX slots. */
  for (uint8_t i = 0; i < CONFIG_SYS_WATCH_MAX; i++) {
    const sys_watch_head_t h = {.id = (uint8_t)(i + 1u), .trigger = SYS_WATCH_PERIODIC, .period = 100};
    TEST_ASSERT_NULL(sys_watch_add(&h, rd, CLIENT));
  }
  /* Replacing an existing (owner, id) succeeds even when full. */
  TEST_ASSERT_NULL(sys_watch_add(&ok, rd, CLIENT));

  /* One more fails with ERR_FULL. */
  const sys_watch_head_t extra = {.id = 1, .trigger = SYS_WATCH_PERIODIC, .period = 100};
  e = sys_watch_add(&extra, rd, PEER);
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(CONFIG_SYS_WATCH_MAX, ERR_DATA(e, ERR_FULL)->max);
  err_free(e);
}

/** @brief What the check of ADD got, and whether it refuses. */
static struct {
  uint32_t calls;
  uint8_t owner;
  uint32_t len;
  bool refuse;
} s_checked;

static err_h check_add(cmd_in_t read, uint8_t owner) {
  s_checked.calls++;
  s_checked.owner = owner;
  s_checked.len = read.len;
  return s_checked.refuse ? ERR_NEW(ERR_BUSY) : NULL;
}

void test_the_check_of_add_refuses_a_read_to_its_owner(void) {
  const cmd_in_t rd = {k_read_val, sizeof k_read_val};
  const sys_watch_head_t first = {.id = 1, .trigger = SYS_WATCH_PERIODIC, .period = 2};
  const sys_watch_head_t second = {.id = 1, .trigger = SYS_WATCH_PERIODIC, .period = 7};
  s_checked.calls = 0;
  s_checked.refuse = false;
  sys_watch_set_check(check_add);

  TEST_ASSERT_NULL(sys_watch_add(&first, rd, PEER));
  TEST_ASSERT_EQUAL_UINT32(1, s_checked.calls);
  TEST_ASSERT_EQUAL_UINT8(PEER, s_checked.owner);
  TEST_ASSERT_EQUAL_UINT32(sizeof k_read_val, s_checked.len);

  s_checked.refuse = true;
  const err_h e = sys_watch_add(&second, rd, PEER);
  sys_watch_set_check(NULL);
  TEST_ASSERT_ERR_ONLY(ERR_BUSY, e);

  /* The watch the refused ADD would have replaced is as it was. */
  sys_watch_info_t rows[CONFIG_SYS_WATCH_MAX];
  TEST_ASSERT_EQUAL_UINT8(1, sys_watch_list(rows, CONFIG_SYS_WATCH_MAX));
  TEST_ASSERT_EQUAL_UINT16(2, rows[0].head.period);
}

void test_periodic_watch_fires_every_period(void) {
  const sys_watch_head_t h = {.id = 5, .trigger = SYS_WATCH_PERIODIC, .period = 3};
  TEST_ASSERT_NULL(sys_watch_add(&h, (cmd_in_t){k_read_val, sizeof k_read_val}, CLIENT));

  /* First read runs on the very next watch tick (10 ms). */
  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_watch_sink->calls);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_PUSH), s_watch_sink->data[0]);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_WATCH, s_watch_sink->data[2]);
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + SYS_WATCH_ENTRY_HEAD + 2u, s_watch_sink->len);
  TEST_ASSERT_EQUAL_HEX8(CLIENT, s_watch_sink->data[CMD_HEAD]);
  TEST_ASSERT_EQUAL_UINT8(5, s_watch_sink->data[CMD_HEAD + 1]);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, s_watch_sink->data[CMD_HEAD + 2]);
  TEST_ASSERT_EQUAL_HEX8(0x11, s_watch_sink->data[CMD_HEAD + 3]);
  TEST_ASSERT_EQUAL_HEX8(0x22, s_watch_sink->data[CMD_HEAD + 4]);

  /* Next read after 3 ticks (30 ms), not after 2 ticks (20 ms). */
  host_ms(2 * SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_watch_sink->calls);
  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(2, s_watch_sink->calls);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_on_change_watch_sends_on_change_max_silence_and_single_error(void) {
  const sys_watch_head_t h = {.id = 2, .trigger = SYS_WATCH_ON_CHANGE, .period = 2, .max_silence = 5};
  TEST_ASSERT_NULL(sys_watch_add(&h, (cmd_in_t){k_read_val, sizeof k_read_val}, CLIENT));

  /* Initial read sends immediately. */
  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_watch_sink->calls);

  /* Unchanged reads at +20 ms (since_sent=2) and +40 ms (since_sent=4 < 5) do NOT send; +60 ms (6 >= 5) sends. */
  host_ms(4 * SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_watch_sink->calls);
  host_ms(2 * SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(2, s_watch_sink->calls);

  /* max_silence == 1 sends on every unchanged period. */
  const sys_watch_head_t h1 = {.id = 2, .trigger = SYS_WATCH_ON_CHANGE, .period = 2, .max_silence = 1};
  TEST_ASSERT_NULL(sys_watch_add(&h1, (cmd_in_t){k_read_val, sizeof k_read_val}, CLIENT));
  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(3, s_watch_sink->calls);
  host_ms(2 * SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(4, s_watch_sink->calls);
  TEST_ASSERT_NULL(sys_watch_add(&h, (cmd_in_t){k_read_val, sizeof k_read_val}, CLIENT));
  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(5, s_watch_sink->calls);

  /* Changed value sends on next period. */
  s_val[0] = 0x99;
  host_ms(2 * SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(6, s_watch_sink->calls);
  TEST_ASSERT_EQUAL_HEX8(0x99, s_watch_sink->data[CMD_HEAD + 3]);

  /* Error sends once, then suppressed until OK returns. */
  s_val_fail = true;
  host_ms(2 * SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(7, s_watch_sink->calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_watch_sink->data[CMD_HEAD + 2]);
  host_ms(4 * SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(7, s_watch_sink->calls);  // suppressed even across periods

  /* Recovery to OK sends even though value matches pre-error value. */
  s_val_fail = false;
  host_ms(2 * SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(8, s_watch_sink->calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, s_watch_sink->data[CMD_HEAD + 2]);
}

void test_an_error_that_stays_is_sent_again_after_max_silence(void) {
  const sys_watch_head_t h = {.id = 2, .trigger = SYS_WATCH_ON_CHANGE, .period = 2, .max_silence = 4};
  TEST_ASSERT_NULL(sys_watch_add(&h, (cmd_in_t){k_read_val, sizeof k_read_val}, CLIENT));
  s_val_fail = true;

  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_watch_sink->calls);
  host_ms(2 * SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_watch_sink->calls);
  host_ms(2 * SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(2, s_watch_sink->calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_watch_sink->data[CMD_HEAD + 2]);
}

void test_an_error_of_a_watch_with_no_max_silence_is_sent_once(void) {
  const sys_watch_head_t h = {.id = 2, .trigger = SYS_WATCH_PERIODIC, .period = 1};
  TEST_ASSERT_NULL(sys_watch_add(&h, (cmd_in_t){k_read_val, sizeof k_read_val}, CLIENT));
  s_val_fail = true;

  host_ms(50 * SYS_WATCH_TICK_MS);

  TEST_ASSERT_EQUAL_UINT32(1, s_watch_sink->calls);
}

void test_oversized_answer_removes_watch_and_reports_out_full(void) {
  /* Exact maximum answer (CMD_DATA_MAX - SYS_WATCH_ENTRY_HEAD) is accepted. */
  const sys_watch_head_t hmax = {.id = 6, .trigger = SYS_WATCH_PERIODIC, .period = 10};
  TEST_ASSERT_NULL(sys_watch_add(&hmax, (cmd_in_t){k_read_max, sizeof k_read_max}, CLIENT));
  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_watch_sink->calls);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
  TEST_ASSERT_NULL(sys_watch_remove(CLIENT, 6));
  s_watch_sink->calls = 0;

  const sys_watch_head_t h = {.id = 7, .trigger = SYS_WATCH_PERIODIC, .period = 1};
  TEST_ASSERT_NULL(sys_watch_add(&h, (cmd_in_t){k_read_huge, sizeof k_read_huge}, CLIENT));

  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(0, s_watch_sink->calls);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_OUT_FULL, err_tag(host_report(0)));
  host_reports_clear();

  sys_watch_info_t list[CONFIG_SYS_WATCH_MAX];
  TEST_ASSERT_EQUAL_UINT8(0, sys_watch_list(list, CONFIG_SYS_WATCH_MAX));
}

void test_remove_and_session_gone(void) {
  const sys_watch_head_t h1 = {.id = 1, .trigger = SYS_WATCH_PERIODIC, .period = 10};
  const sys_watch_head_t h2 = {.id = 2, .trigger = SYS_WATCH_PERIODIC, .period = 10};
  const cmd_in_t rd = {k_read_val, sizeof k_read_val};
  TEST_ASSERT_NULL(sys_watch_add(&h1, rd, CLIENT));
  TEST_ASSERT_NULL(sys_watch_add(&h2, rd, CLIENT));
  TEST_ASSERT_NULL(sys_watch_add(&h1, rd, PEER));

  TEST_ASSERT_ERR_ROOT(ERR_WATCH_NOT_FOUND, sys_watch_remove(CLIENT, 0));
  TEST_ASSERT_ERR_ROOT(ERR_WATCH_NOT_FOUND, sys_watch_remove(CMD_SRC_ALL, 1));
  TEST_ASSERT_ERR_ROOT(ERR_WATCH_NOT_FOUND, sys_watch_remove(PEER, 2));
  TEST_ASSERT_NULL(sys_watch_remove(CLIENT, 1));

  sys_watch_info_t list[CONFIG_SYS_WATCH_MAX];
  TEST_ASSERT_EQUAL_UINT8(2, sys_watch_list(list, CONFIG_SYS_WATCH_MAX));

  memset(list, 0, sizeof list);
  TEST_ASSERT_EQUAL_UINT8(2, sys_watch_list(list, 1)); /* told of both, one written */
  TEST_ASSERT_NOT_EQUAL_UINT8(0, list[0].head.id);
  TEST_ASSERT_EQUAL_UINT8(0, list[1].head.id);

  /* SESSION_EV_GONE removes only CLIENT's remaining watch. */
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, CLIENT, 0));
  host_idle();
  TEST_ASSERT_EQUAL_UINT8(1, sys_watch_list(list, CONFIG_SYS_WATCH_MAX));
  TEST_ASSERT_EQUAL_HEX8(PEER, list[0].owner);
  TEST_ASSERT_EQUAL_UINT8(1, list[0].head.id);
}

/** @brief A session of `peer` on `prov` with a WATCH sub-port, linked as the console's: WATCH out to it. */
static void open_watcher(uint8_t prov, uint8_t peer) {
  mk_line(prov, FRAMED_UP);
  const uint8_t mods[] = {MODULE_ID_ROUTER, MODULE_ID_WATCH};
  TEST_ASSERT_NULL(sys_session_attach(prov, 0, 0, mods, sizeof mods));
  link_ok(MOD_WATCH, SYS_SESSION_PORT(prov, MODULE_ID_WATCH));
  hello_from(prov, peer, 0xB0070000u + peer, 0xB111D000u + peer);
  tprov_logged = 0;
}

void test_an_entry_goes_to_its_owner_s_session_and_the_raw_outputs_only(void) {
  open_watcher(3, PEER);
  open_watcher(4, CLIENT);
  const sys_watch_head_t h = {.id = 1, .trigger = SYS_WATCH_PERIODIC, .period = 1};
  const cmd_in_t rd = {k_read_val, sizeof k_read_val};

  TEST_ASSERT_NULL(sys_watch_add(&h, rd, PEER));
  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_watch_sink->calls);  // the sink is no session: a raw output
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_UINT8(3, out_at(0)->id);
  TEST_ASSERT_EQUAL_HEX8(ME, out_at(0)->data[1]);
  TEST_ASSERT_EQUAL_HEX8(PEER, out_at(0)->data[CMD_HEAD]);
  TEST_ASSERT_NULL(sys_watch_remove(PEER, 1));

  TEST_ASSERT_NULL(sys_watch_add(&h, rd, CLIENT));
  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(2, s_watch_sink->calls);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  TEST_ASSERT_EQUAL_UINT8(4, out_at(1)->id);
}

void test_an_entry_of_an_owner_with_no_watch_sub_port_goes_to_the_raw_outputs_only(void) {
  open_watcher(3, PEER);
  open_session(4, CLIENT);  // ROUTER and STREAM only, as the app's BLE session
  tprov_logged = 0;
  const sys_watch_head_t h = {.id = 1, .trigger = SYS_WATCH_PERIODIC, .period = 1};
  TEST_ASSERT_NULL(sys_watch_add(&h, (cmd_in_t){k_read_val, sizeof k_read_val}, CLIENT));
  host_ms(SYS_WATCH_TICK_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_watch_sink->calls);
  TEST_ASSERT_EQUAL_HEX8(CLIENT, s_watch_sink->data[CMD_HEAD]);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

static uint8_t queue_watch(uint8_t src, cmd_dir_e dir, uint8_t op, const void* payload, uint32_t len) {
  uint8_t f[CMD_HEAD + 2u + 32u];
  const cmd_hdr_t h = {.type = CMD_TYPE(CMD_REQUEST), .src = src, .key = MODULE_ID_WATCH, .seq = 1};
  memcpy(f, &h, CMD_HEAD);
  f[CMD_HEAD] = dir;
  f[CMD_HEAD + 1] = op;
  if (len > 0) {
    memcpy(f + CMD_HEAD + 2, payload, len);
  }
  s_req_sink->calls = 0;
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_req_sink->port, ROUTER_PORT, 0,
                                       (cmd_in_t){f, CMD_HEAD + 2u + len}, (cmd_in_t){0}));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_req_sink->calls);
  return (s_req_sink->data[0] & CMD_TYPE_STATUS) != 0 ? ROUTER_STATUS_ERROR : ROUTER_STATUS_OK;
}

void test_router_add_list_remove_and_origin_guards(void) {
  uint8_t add_p[sizeof(sys_watch_head_t) + sizeof k_read_val];
  const sys_watch_head_t h = {.id = 3, .trigger = SYS_WATCH_ON_CHANGE, .period = 5, .max_silence = 10};
  memcpy(add_p, &h, sizeof h);
  memcpy(add_p + sizeof h, k_read_val, sizeof k_read_val);

  /* Direct router_route without origin fails for ADD and REMOVE. */
  uint8_t req[3 + sizeof add_p] = {MODULE_ID_WATCH, CMD_DIR_WRITE, WATCH_OP_ADD};
  memcpy(req + 3, add_p, sizeof add_p);
  uint8_t ans[64];
  cmd_out_t out = {.data = ans, .cap = sizeof ans};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, router_route((cmd_in_t){req, sizeof req}, &out));

  const uint8_t rm_req[] = {MODULE_ID_WATCH, CMD_DIR_WRITE, WATCH_OP_REMOVE, 3};
  out.len = 0;
  TEST_ASSERT_ERR_ROOT(ERR_WATCH_NOT_FOUND, router_route((cmd_in_t){rm_req, sizeof rm_req}, &out));

  /* Through router_queue: ADD, LIST, REMOVE. */
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_watch(CLIENT, CMD_DIR_WRITE, WATCH_OP_ADD, add_p, sizeof add_p));

  const uint8_t ls_req[] = {MODULE_ID_WATCH, CMD_DIR_READ, WATCH_OP_LIST};
  out.len = 0;
  TEST_ASSERT_NULL(router_route((cmd_in_t){ls_req, sizeof ls_req}, &out));
  TEST_ASSERT_EQUAL_UINT32(1u + sizeof(sys_watch_info_t), out.len);
  TEST_ASSERT_EQUAL_UINT8(1, ans[0]);
  sys_watch_info_t info;
  memcpy(&info, ans + 1, sizeof info);
  TEST_ASSERT_EQUAL_UINT8(3, info.head.id);
  TEST_ASSERT_EQUAL_HEX8(CLIENT, info.owner);
  TEST_ASSERT_EQUAL_UINT8(sizeof k_read_val, info.read_len);

  const sys_watch_ref_t ref = {.id = 3};
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_watch(CLIENT, CMD_DIR_WRITE, WATCH_OP_REMOVE, &ref, sizeof ref));
  out.len = 0;
  TEST_ASSERT_NULL(router_route((cmd_in_t){ls_req, sizeof ls_req}, &out));
  TEST_ASSERT_EQUAL_UINT32(1u, out.len);
  TEST_ASSERT_EQUAL_UINT8(0, ans[0]);
}
