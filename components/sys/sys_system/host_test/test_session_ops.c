/**
 * @file test_session_ops.c
 * @brief Host tests of sys_system dead-man, BYE and the clock shared by boards (sys_system.c, router/sys_system_router.c),
 *        with real sys_session and router_queue (sesstest.h).
 */
#include "host_err.h"
#include "../../sys_session/host_test/sesstest.h"

#include "board_time.h"
#include "kconfig/router_queue.h"
#include "kconfig/sys_system.h"
#include "router.h"
#include "sys_system.h"
#include "sys_system_events.h"
#include "sys_system_router.h"

/** @brief A client's time in the tests, and the clock every test starts with. */
#define T0    1700000000000ULL
#define T_OLD 1600000000000ULL

static uint8_t s_ans[128];
static uint32_t s_ans_len;
static mod_t* s_peer_ans;

static err_h route(cmd_dir_e dir, uint8_t op, const void* payload, uint32_t len) {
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
static uint8_t queue_sys(uint8_t src, cmd_dir_e dir, uint8_t op, const void* payload, uint32_t len, uint8_t* body,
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
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_peer_ans->port, ROUTER_PORT, 0,
                                       (cmd_in_t){f, CMD_HEAD + 2u + len}, (cmd_in_t){0}));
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
  TEST_ASSERT_NULL(sys_system_time_set(T_OLD, PEER));  // another board's: nothing to give, nothing to ask for
  err_free(sys_system_leave_safe_state());
  s_peer_ans = reg_mod(0, 0x69);
  link_ok(ROUTER_PORT, DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, 0x69));
}

void tearDown(void) {
  fake_board_time_fail_set(false);
  TEST_ASSERT_NULL(sys_system_time_set(T_OLD, PEER));
  err_free(sys_system_leave_safe_state());
  sess_teardown();
}

/* ---- dead-man on SESSION_EV_GONE --------------------------------------------------------------------------------- */

void test_session_gone_without_safety_does_nothing(void) {
  open_session(3, PEER);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, CLIENT, 0, .safety = 0, .provider = 4, .silent = 1));
  host_idle();

  sys_system_safe_reason_e reason = 0;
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

  sys_system_safe_reason_e reason = 0;
  uint32_t for_ms = 0;
  sys_system_safe_state_get(&reason, &for_ms);
  TEST_ASSERT_EQUAL_UINT8(SYS_SYSTEM_SAFE_DEADMAN, reason);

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

/** @brief The power came on: no clock (the sessions of a test are open before it, so none of them asks for the time). */
static void no_clock(void) {
  TEST_ASSERT_NULL(sys_system_time_set(0, PEER));
}

void test_time_not_set_returns_zero_and_broadcasts_nothing(void) {
  open_session(3, PEER);
  no_clock();
  TEST_ASSERT_NULL(route(CMD_DIR_READ, SYS_OP_TIME, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(sizeof(sys_system_time_t), s_ans_len);
  sys_system_time_t tm = {.unix_ms = 1};
  memcpy(&tm, s_ans, sizeof tm);
  TEST_ASSERT_EQUAL_UINT64(0, tm.unix_ms);

  host_ms(CONFIG_SYS_SYSTEM_TIME_PERIOD_S * 1000u);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_time_write_failure_returns_bad_arg(void) {
  open_session(3, PEER);
  fake_board_time_fail_set(true);
  const sys_system_time_t tm = {.unix_ms = 1700000000000ULL};

  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, route(CMD_DIR_WRITE, SYS_OP_TIME, &tm, sizeof tm));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

/** @brief TIME written by `src` through the router: it must be taken. */
static void write_time(uint8_t src, uint64_t unix_ms) {
  const sys_system_time_t tm = {.unix_ms = unix_ms};
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_sys(src, CMD_DIR_WRITE, SYS_OP_TIME, &tm, sizeof tm, NULL, 0));
}

/** @brief A session's REACHED of `peer`, delivered. */
static void reached(uint8_t peer) {
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_REACHED, peer, 0));
  host_idle();
}

void test_a_time_a_client_gives_goes_to_every_board(void) {
  open_session(3, PEER);
  open_session(4, PEER2);
  open_session(5, CLIENT);

  write_time(CLIENT, T0);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_time_bcast(0, 3, T0);
  assert_time_bcast(1, 4, T0);

  TEST_ASSERT_NULL(route(CMD_DIR_READ, SYS_OP_TIME, NULL, 0));
  sys_system_time_t got = {0};
  memcpy(&got, s_ans, sizeof got);
  TEST_ASSERT_TRUE(got.unix_ms >= T0);
}

void test_a_time_this_board_gives_itself_goes_to_every_board(void) {
  open_session(3, PEER);
  open_session(4, PEER2);
  const sys_system_time_t tm = {.unix_ms = T0};
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SYS_OP_TIME, &tm, sizeof tm));  // no origin: the board's own code
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
}

void test_a_clock_a_client_gave_is_sent_periodically_and_to_a_board_reached(void) {
  open_session(3, PEER);
  write_time(CLIENT, T0);
  tprov_logged = 0;

  reached(CMD_SRC_NONE);
  reached(CLIENT);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  reached(CMD_SRC_BOARD_FIRST);
  reached(CMD_SRC_BOARD_LAST);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_time_bcast(0, 3, T0);
  assert_time_bcast(1, 3, T0);

  tprov_logged = 0;
  host_ms(CONFIG_SYS_SYSTEM_TIME_PERIOD_S * 1000u);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_time_bcast(0, 3, T0);
}

void test_a_clock_a_board_gave_is_not_sent_on(void) {
  open_session(3, PEER);
  open_session(4, PEER2);
  write_time(CLIENT, T0);
  tprov_logged = 0;

  write_time(PEER, T0 + 5000u);  // taken, and from now on it is that board's to give
  TEST_ASSERT_TRUE(board_time_unix_ms() >= T0 + 5000u);
  write_time(CMD_SRC_NONE, T0 + 6000u);  // a board no id was given to
  reached(PEER2);
  host_ms(2u * CONFIG_SYS_SYSTEM_TIME_PERIOD_S * 1000u);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);

  write_time(CLIENT, T0 + 9000u);  // a client's again
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
}

void test_the_first_time_a_board_gets_is_passed_on_once(void) {
  open_session(3, PEER);
  open_session(4, PEER2);
  no_clock();
  write_time(PEER, T0);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);  // not back to PEER
  assert_time_bcast(0, 4, T0);
  write_time(PEER2, T0);  // it came round a ring
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
}

/** @brief Reaches PEER on session 3 with no clock and returns the seq of the TIME read it is asked with. */
static uint16_t asked(void) {
  no_clock();
  tprov_logged = 0;
  reached(PEER);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  const tprov_pkt_t* k = out_at(0);
  TEST_ASSERT_EQUAL_UINT8(3, k->id);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_REQUEST), k->data[0]);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_SYS, k->data[2]);
  TEST_ASSERT_EQUAL_UINT16(CMD_HEAD + 2u, k->len);
  TEST_ASSERT_EQUAL_HEX8(CMD_DIR_READ, k->data[CMD_HEAD]);
  TEST_ASSERT_EQUAL_HEX8(SYS_OP_TIME, k->data[CMD_HEAD + 1]);
  cmd_hdr_t hdr;
  memcpy(&hdr, k->data, CMD_HEAD);
  tprov_logged = 0;
  return hdr.seq;
}

/** @brief PEER answers that read with its clock. */
static void answer_time(uint16_t seq, uint64_t unix_ms) {
  const sys_system_time_t tm = {.unix_ms = unix_ms};
  peer_send(3, frame(CMD_TYPE(CMD_ANSWER), PEER, MODULE_ID_SYS, seq, &tm, sizeof tm));
  host_idle();
}

void test_a_board_with_no_clock_asks_the_board_it_reached(void) {
  open_session(3, PEER);
  open_session(4, PEER2);
  link_ok(SYS_SESSION_PORT(3, MODULE_ID_ROUTER), ROUTER_PORT);
  answer_time(asked(), T0);
  TEST_ASSERT_TRUE(board_time_unix_ms() >= T0);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);  // its first clock: the others hear it
  assert_time_bcast(0, 4, T0);
  tprov_logged = 0;
  reached(PEER);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);  // it has one now
}

void test_an_answer_with_no_clock_or_a_late_one_changes_nothing(void) {
  open_session(3, PEER);
  link_ok(SYS_SESSION_PORT(3, MODULE_ID_ROUTER), ROUTER_PORT);
  answer_time(asked(), 0);
  TEST_ASSERT_EQUAL_UINT64(0, board_time_unix_ms());

  const uint16_t seq = asked();
  write_time(CLIENT, T0 + 5000u);
  answer_time(seq, T0);
  TEST_ASSERT_TRUE(board_time_unix_ms() >= T0 + 5000u);
}

void test_a_question_with_no_answer_is_reported(void) {
  open_session(3, PEER);
  asked();
  host_ms(CONFIG_ROUTER_CALL_TIMEOUT_MS + 100u);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  host_reports_clear();
  TEST_ASSERT_EQUAL_UINT64(0, board_time_unix_ms());
}
