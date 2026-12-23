/**
 * @file test_api.c
 * @brief The calls on an open session (sys_session.c): its port and peer, whether it is wired, its dead-man set and
 *        read, the peer leaving, a broadcast to every open board session but one, and this board's calls to a peer
 *        (sys_session_request / _wait) with their end when the session ends.
 */
#include "host_err.h"
#include "sesstest.h"

void setUp(void) {
  sess_setup();
}

void tearDown(void) {
  sess_teardown();
}

void test_port_and_peer_need_an_open_session(void) {
  data_matrix_port_id_t port = 0x5555;
  err_h e = sys_session_port(PEER, MODULE_ID_ROUTER, &port);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_SESSION_NO_ROUTE, err_tag(e));
  TEST_ASSERT_EQUAL_HEX8(PEER, ERR_DATA(e, ERR_SESSION_NO_ROUTE)->dst);
  err_free(e);
  open_session(3, PEER);
  TEST_ASSERT_ERR_ONLY(ERR_SESSION_NO_ROUTE, sys_session_port(PEER, MOD2, &port));  // no such sub-port
  TEST_ASSERT_EQUAL_HEX16(0x5555, port);
  TEST_ASSERT_ERR_ONLY(ERR_SESSION_NO_ROUTE, sys_session_port(PEER2, MODULE_ID_ROUTER, &port));
  TEST_ASSERT_FALSE(sys_session_find(PEER, MOD2, &port));
  TEST_ASSERT_FALSE(sys_session_find(PEER2, MODULE_ID_ROUTER, &port));
  TEST_ASSERT_EQUAL_HEX16(0x5555, port);
  TEST_ASSERT_TRUE(sys_session_find(PEER, STREAM, &port));
  TEST_ASSERT_EQUAL_HEX16(SYS_SESSION_PORT(3, STREAM), port);
  uint8_t peer = 0x55;
  TEST_ASSERT_FALSE(sys_session_peer(SYS_SESSION_PORT(4, MODULE_ID_ROUTER), &peer));  // no session on 4
  TEST_ASSERT_FALSE(sys_session_peer(port_of(3), &peer));                             // not a session's port
  TEST_ASSERT_FALSE(sys_session_peer(DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, 3), &peer));
  TEST_ASSERT_EQUAL_HEX8(0x55, peer);
  ctrl_from(3, PEER, SYS_SESSION_NO_SESSION);
  TEST_ASSERT_FALSE(sys_session_peer(SYS_SESSION_PORT(3, MODULE_ID_ROUTER), &peer));  // not open
  TEST_ASSERT_FALSE(sys_session_find(PEER, STREAM, &port));
  TEST_ASSERT_ERR_ONLY(ERR_SESSION_NO_ROUTE, sys_session_port(PEER, MODULE_ID_ROUTER, &port));
}

void test_wired_is_the_open_session_s_provider_s(void) {
  TEST_ASSERT_FALSE(sys_session_wired(PEER));
  open_session(3, PEER);
  TEST_ASSERT_FALSE(sys_session_wired(PEER));
  TEST_ASSERT_NULL(mk_a(4, FRAMED_UP | SYS_DATA_PROVIDER_STATE_WIRED));
  host_idle();
  TEST_ASSERT_NULL(sys_session_attach(4, 0, 0, NULL, 0));
  hello_from(4, PEER2, 1, 2);
  TEST_ASSERT_TRUE(sys_session_wired(PEER2));
  ctrl_from(4, PEER2, SYS_SESSION_NO_SESSION);
  TEST_ASSERT_FALSE(sys_session_wired(PEER2));
}

void test_deadman_set_and_get(void) {
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_deadman_set(PEER, 1, false));
  err_h e = sys_session_deadman_set(PEER, 300, false);
  TEST_ASSERT_EQUAL_HEX32(ERR_SESSION_NO_ROUTE, err_tag(e));
  TEST_ASSERT_EQUAL_HEX8(PEER, ERR_DATA(e, ERR_SESSION_NO_ROUTE)->dst);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, sys_session_deadman_get(PEER));
  open_session(3, PEER);
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_deadman_set(PEER, SYS_SESSION_DEADMAN_MIN_MS - 1, false));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_deadman_set(PEER, SYS_SESSION_DEADMAN_MAX_MS + 1, false));
  TEST_ASSERT_NULL(sys_session_deadman_set(PEER, SYS_SESSION_DEADMAN_MAX_MS, true));
  TEST_ASSERT_EQUAL_UINT32(SYS_SESSION_DEADMAN_MAX_MS, sys_session_deadman_get(PEER));
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).safety);
  TEST_ASSERT_EQUAL_UINT16(SYS_SESSION_DEADMAN_MAX_MS, info_of(3).deadman_ms);
  TEST_ASSERT_NULL(sys_session_deadman_set(PEER, SYS_SESSION_DEADMAN_MIN_MS, false));
  TEST_ASSERT_EQUAL_UINT32(SYS_SESSION_DEADMAN_MIN_MS, sys_session_deadman_get(PEER));
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).safety);
  TEST_ASSERT_NULL(sys_session_deadman_set(PEER, 0, true));  // no dead-man: no safety either
  TEST_ASSERT_EQUAL_UINT32(0, sys_session_deadman_get(PEER));
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).safety);
  TEST_ASSERT_EQUAL_UINT32(0, sys_session_deadman_get(PEER2));
}

void test_leave_turns_the_dead_man_off_and_publishes_left(void) {
  err_h e = sys_session_leave(PEER);
  TEST_ASSERT_EQUAL_HEX32(ERR_SESSION_NO_ROUTE, err_tag(e));
  TEST_ASSERT_EQUAL_HEX8(PEER, ERR_DATA(e, ERR_SESSION_NO_ROUTE)->dst);
  err_free(e);
  open_with_modules(3, PEER, 300, SYS_SESSION_SAFETY);
  TEST_ASSERT_NULL(sys_session_leave(PEER));
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_sev(0, SESSION_EV_LEFT, PEER);
  TEST_ASSERT_EQUAL_UINT16(1, host_event(&s_sess_events, 0)->len);
  TEST_ASSERT_EQUAL_UINT8(3, host_event(&s_sess_events, 0)->data[0]);
  TEST_ASSERT_EQUAL_UINT32(0, sys_session_deadman_get(PEER));
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).safety);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);  // it stays open
}

/* ---- broadcast --------------------------------------------------------------------------------------------------- */

static const uint8_t k_req[] = {0x2B, CMD_DIR_WRITE, 0x07, 0x08};

/** @brief Asserts that packet `i` is the broadcast of k_req on `prov`'s line with `urgent`. */
static void assert_broadcast(uint32_t i, uint8_t prov, uint8_t urgent) {
  const tprov_pkt_t* k = out_at(i);
  TEST_ASSERT_EQUAL_UINT8(prov, k->id);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_REQUEST) | ROUTER_FLAG_NOREPLY | urgent, k->data[0]);
  TEST_ASSERT_EQUAL_HEX8(ME, k->data[1]);
  TEST_ASSERT_EQUAL_HEX8(k_req[0], k->data[2]);
  TEST_ASSERT_EQUAL_HEX8(0, k->data[3]);
  TEST_ASSERT_EQUAL_HEX8(0, k->data[4]);
  TEST_ASSERT_EQUAL_UINT16(CMD_HEAD + sizeof k_req - 1, k->len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(k_req + 1, k->data + CMD_HEAD, sizeof k_req - 1);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT | urgent, k->flags);
}

/** @brief Open sessions: boards FIRST on 2, PEER on 3, PEER2 on 4 and the last board id on 7, a client on 5, a board
 *         with no id on 8; a session not open on 6. */
static void many_sessions(void) {
  open_session(2, CMD_SRC_BOARD_FIRST);
  open_session(3, PEER);
  open_session(4, PEER2);
  open_session(5, CLIENT);
  open_session(7, CMD_SRC_BOARD_LAST);
  open_session(8, CMD_SRC_NONE);
  mk_line(6, FRAMED_UP);
  TEST_ASSERT_NULL(sys_session_attach(6, 0, 0, NULL, 0));
  tprov_logged = 0;
}

void test_broadcast_goes_to_every_open_board_session(void) {
  many_sessions();
  TEST_ASSERT_NULL(sys_session_broadcast((cmd_in_t){.data = k_req, .len = sizeof k_req}, 0));
  TEST_ASSERT_EQUAL_UINT32(4, tprov_logged);
  assert_broadcast(0, 2, 0);
  assert_broadcast(1, 3, 0);
  assert_broadcast(2, 4, 0);
  assert_broadcast(3, 7, 0);
}

void test_broadcast_except_leaves_one_out(void) {
  many_sessions();
  TEST_ASSERT_NULL(sys_session_broadcast_except((cmd_in_t){.data = k_req, .len = sizeof k_req}, 0xFF, PEER2));
  TEST_ASSERT_EQUAL_UINT32(3, tprov_logged);
  assert_broadcast(0, 2, ROUTER_FLAG_URGENT);  // of the flags only URGENT
  assert_broadcast(1, 3, ROUTER_FLAG_URGENT);
  assert_broadcast(2, 7, ROUTER_FLAG_URGENT);
}

void test_broadcast_refuses_a_command_of_a_bad_size(void) {
  open_session(3, PEER);
  static uint8_t big[CMD_DATA_MAX + 2];
  big[0] = 0x2B;
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_broadcast((cmd_in_t){.data = NULL, .len = 4}, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_broadcast((cmd_in_t){.data = k_req, .len = 1}, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_broadcast((cmd_in_t){.data = big, .len = CMD_DATA_MAX + 2}, 0));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_NULL(sys_session_broadcast((cmd_in_t){.data = big, .len = CMD_DATA_MAX + 1}, 0));
  TEST_ASSERT_NULL(sys_session_broadcast((cmd_in_t){.data = k_req, .len = 2}, 0));
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  TEST_ASSERT_EQUAL_UINT16(CMD_FRAME_MAX, out_at(0)->len);
  TEST_ASSERT_EQUAL_UINT16(CMD_HEAD + 1, out_at(1)->len);
}

/* ---- this board's calls to a peer -------------------------------------------------------------------------------- */

static struct {
  uint32_t calls;
  uint8_t status;
  uint32_t len;
  uint8_t data[16];
} s_done;

static err_h done(void* ctx, const cmd_req_t* cmd, uint8_t status, const uint8_t* data, uint32_t len) {
  (void)ctx, (void)cmd;
  s_done.calls++;
  s_done.status = status;
  s_done.len = len;
  memcpy(s_done.data, data, len < sizeof s_done.data ? len : sizeof s_done.data);
  return NULL;
}

static const uint8_t k_call[] = {0x2B, CMD_DIR_READ, 0x05};

/** @brief An open session with PEER on 3 whose command sub-port is linked to the router's port (its answers). */
static void callable(void) {
  open_session(3, PEER);
  link_ok(SYS_SESSION_PORT(3, MODULE_ID_ROUTER), ROUTER_PORT);
  memset(&s_done, 0, sizeof s_done);
}

/** @brief The seq of the request that went onto 3's line as packet `i`, after checking it is k_call's. */
static uint16_t request_out(uint32_t i) {
  const tprov_pkt_t* k = out_at(i);
  TEST_ASSERT_EQUAL_UINT8(3, k->id);
  TEST_ASSERT_EQUAL_HEX8(CMD_REQUEST, CMD_KIND_OF(k->data[0]));
  TEST_ASSERT_EQUAL_HEX8(ME, k->data[1]);
  TEST_ASSERT_EQUAL_HEX8(k_call[0], k->data[2]);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(k_call + 1, k->data + CMD_HEAD, sizeof k_call - 1);
  uint16_t seq = 0;
  memcpy(&seq, k->data + 3, sizeof seq);
  return seq;
}

void test_request_needs_an_open_session(void) {
  const cmd_in_t req = {.data = k_call, .len = sizeof k_call};
  TEST_ASSERT_ERR_ONLY(ERR_SESSION_NO_ROUTE, sys_session_request(PEER, req, 0, 500, done, NULL));
  uint8_t buf[8];
  uint32_t len = 0;
  TEST_ASSERT_ERR_ONLY(ERR_SESSION_NO_ROUTE, sys_session_request_wait(PEER, req, 0, 500, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_request_goes_to_the_peer_and_its_answer_comes_back(void) {
  callable();
  TEST_ASSERT_NULL(sys_session_request(PEER, (cmd_in_t){.data = k_call, .len = sizeof k_call}, 0, 500, done, NULL));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  const uint16_t seq = request_out(0);
  const uint8_t ans[] = {0x42, 0x43};
  peer_send(3, frame(CMD_TYPE(CMD_ANSWER), PEER, k_call[0], seq, ans, sizeof ans));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, s_done.status);
  TEST_ASSERT_EQUAL_UINT32(sizeof ans, s_done.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(ans, s_done.data, sizeof ans);
}

void test_the_end_of_the_session_ends_its_calls(void) {
  callable();
  TEST_ASSERT_NULL(sys_session_request(PEER, (cmd_in_t){.data = k_call, .len = sizeof k_call}, 0, 5000, done, NULL));
  ctrl_from(3, PEER, SYS_SESSION_NO_SESSION);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);  // at once, not at its timeout
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_done.status);
}

void test_detach_ends_its_calls(void) {
  callable();
  TEST_ASSERT_NULL(sys_session_request(PEER, (cmd_in_t){.data = k_call, .len = sizeof k_call}, 0, 5000, done, NULL));
  TEST_ASSERT_NULL(sys_session_detach(3));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_done.status);
}

void test_the_dead_man_s_end_ends_its_calls(void) {
  open_with_modules(3, PEER, 150, 0);
  link_ok(SYS_SESSION_PORT(3, MODULE_ID_ROUTER), ROUTER_PORT);
  memset(&s_done, 0, sizeof s_done);
  TEST_ASSERT_NULL(sys_session_request(PEER, (cmd_in_t){.data = k_call, .len = sizeof k_call}, 0, 5000, done, NULL));
  host_ms(200);
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_done.status);
}

/** @brief The peer on 3: answers the first request on its line with [0x99, its seq's low byte]. */
static void responder(void* arg) {
  (void)arg;
  while (tprov_logged == 0) {
    vTaskDelay(1);
  }
  const uint16_t seq = request_out(0);
  const uint8_t ans[] = {0x99, (uint8_t)seq};
  peer_send(3, frame(CMD_TYPE(CMD_ANSWER), PEER, k_call[0], seq, ans, sizeof ans));
  vTaskDelete(NULL);
}

void test_request_wait_returns_the_answer(void) {
  callable();
  TaskHandle_t h = NULL;
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(responder, "peer", 4096, NULL, 5, &h));
  uint8_t buf[8] = {0};
  uint32_t len = 0;
  TEST_ASSERT_NULL(
      sys_session_request_wait(PEER, (cmd_in_t){.data = k_call, .len = sizeof k_call}, 0, 500, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT32(2, len);
  TEST_ASSERT_EQUAL_HEX8(0x99, buf[0]);
}
