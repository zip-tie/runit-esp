/**
 * @file test_session_ops.c
 * @brief Host tests of sys_system dead-man, BYE and TIME broadcast (sys_system.c, router/sys_system_router.c),
 *        with real sys_session and router_queue (sesstest.h).
 */
#include "host_err.h"
#include "../../sys_session/host_test/sesstest.h"

#include "board_time.h"
#include "kconfig/sys_system.h"
#include "router.h"
#include "sys_system.h"
#include "sys_system_events.h"
#include "sys_system_router.h"

static uint8_t s_ans[128];
static uint32_t s_ans_len;
static mod_t* s_peer_ans;

static err_h route(uint8_t dir, uint8_t op, const void* payload, uint32_t len) {
  uint8_t req[64] = {MODULE_ID_SYS, dir, op};
  if (len > 0) {
    memcpy(req + 3, payload, len);
  }
  cmd_out_t out = {.data = s_ans, .cap = sizeof s_ans, .len = 0};
  const err_h e = router_route((cmd_in_t){req, 3u + len}, &out);
  s_ans_len = out.len;
  return e;
}

/** @brief Sends a SYS request via router_queue with `src`, returns the answer status byte. */
static uint8_t queue_sys(uint8_t src, uint8_t dir, uint8_t op, const void* payload, uint32_t len, uint8_t* body,
                         uint32_t* body_len) {
  uint8_t f[CMD_HEAD + 2u + 32u];
  const cmd_hdr_t h = {.type = CMD_TYPE(CMD_REQUEST), .src = src, .key = MODULE_ID_SYS, .seq = 1};
  memcpy(f, &h, CMD_HEAD);
  f[CMD_HEAD] = dir;
  f[CMD_HEAD + 1] = op;
  if (len > 0) {
    memcpy(f + CMD_HEAD + 2, payload, len);
  }
  s_peer_ans->calls = 0;
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_peer_ans->port, ROUTER_PORT, 0, f, CMD_HEAD + 2u + len));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_peer_ans->calls);
  TEST_ASSERT_TRUE(s_peer_ans->len >= CMD_HEAD);
  const uint32_t bl = s_peer_ans->len - CMD_HEAD;
  if (body != NULL && bl > 0) {
    memcpy(body, s_peer_ans->data + CMD_HEAD, bl);
  }
  if (body_len != NULL) {
    *body_len = bl;
  }
  return (s_peer_ans->data[0] & CMD_TYPE_STATUS) != 0 ? ROUTER_STATUS_ERROR : ROUTER_STATUS_OK;
}

void setUp(void) {
  sess_setup();
  fake_board_time_fail_set(false);
  TEST_ASSERT_TRUE(board_time_set(0));
  err_free(sys_system_leave_safe_state());
  s_peer_ans = reg_mod(0, 0x69);
  link_ok(ROUTER_PORT, DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, 0x69));
}

void tearDown(void) {
  fake_board_time_fail_set(false);
  TEST_ASSERT_TRUE(board_time_set(0));
  err_free(sys_system_leave_safe_state());
  sess_teardown();
}

/* ---- dead-man on SESSION_EV_GONE --------------------------------------------------------------------------------- */

void test_session_gone_without_safety_does_nothing(void) {
  open_session(3, PEER);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, CLIENT, 0, .safety = 0, .provider = 4, .silent = 1));
  host_idle();

  uint8_t reason = 0;
  uint32_t for_ms = 0;
  sys_system_safe_state_get(&reason, &for_ms);
  TEST_ASSERT_EQUAL_UINT8(0, reason);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_session_gone_with_safety_triggers_deadman_safe_state_and_urgent_stop(void) {
  open_session(3, PEER);
  open_session(4, PEER2);
  open_session(5, CLIENT);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, CLIENT, 0, .safety = 1, .provider = 5, .silent = 1));
  host_idle();

  uint8_t reason = 0;
  uint32_t for_ms = 0;
  sys_system_safe_state_get(&reason, &for_ms);
  TEST_ASSERT_EQUAL_UINT8(SYS_SAFE_DEADMAN, reason);

  /* Urgent STOP broadcast to every open board session, never to clients. */
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  for (uint32_t i = 0; i < 2; i++) {
    const tprov_pkt_t* k = out_at(i);
    TEST_ASSERT_EQUAL_UINT8(i == 0 ? 3 : 4, k->id);
    TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_REQUEST) | ROUTER_FLAG_NOREPLY | ROUTER_FLAG_URGENT, k->data[0]);
    TEST_ASSERT_EQUAL_HEX8(MODULE_ID_SYS, k->data[2]);
    TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT | CMD_SEND_URGENT, k->flags);
    TEST_ASSERT_EQUAL_UINT16(CMD_HEAD + 2u, k->len);
    TEST_ASSERT_EQUAL_HEX8(CMD_DIR_WRITE, k->data[CMD_HEAD]);
    TEST_ASSERT_EQUAL_HEX8(SYS_OP_STOP, k->data[CMD_HEAD + 1]);
  }
}

/* ---- DEADMAN and BYE router ops ---------------------------------------------------------------------------------- */

void test_deadman_and_bye_refused_without_session_origin(void) {
  const sys_system_deadman_t dm = {.timeout_ms = 500};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, route(CMD_DIR_READ, SYS_OP_DEADMAN, NULL, 0));
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, route(CMD_DIR_WRITE, SYS_OP_DEADMAN, &dm, sizeof dm));
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, route(CMD_DIR_WRITE, SYS_OP_BYE, NULL, 0));

  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_sys(CMD_SRC_NONE, CMD_DIR_READ, SYS_OP_DEADMAN, NULL, 0, NULL, 0));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_sys(CMD_SRC_SELF, CMD_DIR_READ, SYS_OP_DEADMAN, NULL, 0, NULL, 0));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR,
                          queue_sys(CMD_SRC_NONE, CMD_DIR_WRITE, SYS_OP_DEADMAN, &dm, sizeof dm, NULL, 0));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR,
                          queue_sys(CMD_SRC_SELF, CMD_DIR_WRITE, SYS_OP_DEADMAN, &dm, sizeof dm, NULL, 0));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_sys(CMD_SRC_NONE, CMD_DIR_WRITE, SYS_OP_BYE, NULL, 0, NULL, 0));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_sys(CMD_SRC_SELF, CMD_DIR_WRITE, SYS_OP_BYE, NULL, 0, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(6, host_reports_count());
  host_reports_clear();
}

void test_deadman_read_write_and_bye_for_open_session(void) {
  open_session(3, CLIENT);
  const sys_system_deadman_t dm = {.timeout_ms = 600};

  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_sys(CLIENT, CMD_DIR_WRITE, SYS_OP_DEADMAN, &dm, sizeof dm, NULL, 0));
  TEST_ASSERT_EQUAL_UINT16(600, info_of(3).deadman_ms);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).safety);

  sys_system_deadman_t got = {0};
  uint32_t bl = 0;
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK,
                          queue_sys(CLIENT, CMD_DIR_READ, SYS_OP_DEADMAN, NULL, 0, (uint8_t*)&got, &bl));
  TEST_ASSERT_EQUAL_UINT32(sizeof got, bl);
  TEST_ASSERT_EQUAL_UINT32(600, got.timeout_ms);

  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_sys(CLIENT, CMD_DIR_WRITE, SYS_OP_BYE, NULL, 0, NULL, 0));
  TEST_ASSERT_EQUAL_UINT16(0, info_of(3).deadman_ms);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).safety);
  TEST_ASSERT_LOGGED("sys_system_router.c", "client left: dead-man off");

  /* BYE for a peer with no open session fails. */
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_sys(PEER, CMD_DIR_WRITE, SYS_OP_BYE, NULL, 0, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  host_reports_clear();
}

/* ---- TIME read, write and broadcast ------------------------------------------------------------------------------ */

static void assert_time_bcast(uint32_t idx, uint8_t prov, uint64_t min_ms) {
  const tprov_pkt_t* k = out_at(idx);
  TEST_ASSERT_EQUAL_UINT8(prov, k->id);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_REQUEST) | ROUTER_FLAG_NOREPLY, k->data[0]);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_SYS, k->data[2]);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT, k->flags);
  TEST_ASSERT_EQUAL_UINT16(CMD_HEAD + 2u + sizeof(uint64_t), k->len);
  TEST_ASSERT_EQUAL_HEX8(CMD_DIR_WRITE, k->data[CMD_HEAD]);
  TEST_ASSERT_EQUAL_HEX8(SYS_OP_TIME, k->data[CMD_HEAD + 1]);
  uint64_t sent = 0;
  memcpy(&sent, k->data + CMD_HEAD + 2u, sizeof sent);
  TEST_ASSERT_TRUE(sent >= min_ms);
}

void test_time_not_set_returns_zero_and_broadcasts_nothing(void) {
  open_session(3, PEER);
  TEST_ASSERT_NULL(route(CMD_DIR_READ, SYS_OP_TIME, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(sizeof(sys_system_time_t), s_ans_len);
  sys_system_time_t tm = {.unix_ms = 1};
  memcpy(&tm, s_ans, sizeof tm);
  TEST_ASSERT_EQUAL_UINT64(0, tm.unix_ms);

  sys_system_broadcast_time();
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_REACHED, PEER, 0));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_time_write_failure_returns_bad_arg(void) {
  open_session(3, PEER);
  fake_board_time_fail_set(true);
  const sys_system_time_t tm = {.unix_ms = 1700000000000ULL};

  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, route(CMD_DIR_WRITE, SYS_OP_TIME, &tm, sizeof tm));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_time_write_sets_clock_and_broadcasts_except_sender(void) {
  open_session(3, PEER);
  open_session(4, PEER2);
  open_session(5, CLIENT);
  const sys_system_time_t tm = {.unix_ms = 1700000000000ULL};

  /* Direct router_route (no origin): broadcasts to all open boards. */
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SYS_OP_TIME, &tm, sizeof tm));
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_time_bcast(0, 3, tm.unix_ms);
  assert_time_bcast(1, 4, tm.unix_ms);

  /* Read back returns the set time. */
  TEST_ASSERT_NULL(route(CMD_DIR_READ, SYS_OP_TIME, NULL, 0));
  sys_system_time_t got = {0};
  memcpy(&got, s_ans, sizeof got);
  TEST_ASSERT_EQUAL_UINT64(tm.unix_ms, got.unix_ms);

  /* Through router_queue from PEER: skips PEER, sends only to PEER2. */
  tprov_logged = 0;
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_sys(PEER, CMD_DIR_WRITE, SYS_OP_TIME, &tm, sizeof tm, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_time_bcast(0, 4, tm.unix_ms);
}

void test_time_broadcasts_on_board_reached_and_periodically(void) {
  open_session(3, PEER);
  TEST_ASSERT_TRUE(board_time_set(1700000000000ULL));

  /* Client or CMD_SRC_NONE reached -> no broadcast. */
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_REACHED, CMD_SRC_NONE, 0));
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_REACHED, CLIENT, 0));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);

  /* First and last board IDs -> broadcast. */
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_REACHED, CMD_SRC_BOARD_FIRST, 0));
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_REACHED, CMD_SRC_BOARD_LAST, 0));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_time_bcast(0, 3, 1700000000000ULL);
  assert_time_bcast(1, 3, 1700000000000ULL);

  /* Periodic broadcast fires every CONFIG_SYS_SYSTEM_TIME_PERIOD_S * 1000 ms (sync first, then measure one period). */
  tprov_logged = 0;
  host_ms(CONFIG_SYS_SYSTEM_TIME_PERIOD_S * 1000u);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_time_bcast(0, 3, 1700000000000ULL);
  tprov_logged = 0;
  host_ms(CONFIG_SYS_SYSTEM_TIME_PERIOD_S * 1000u);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
}
