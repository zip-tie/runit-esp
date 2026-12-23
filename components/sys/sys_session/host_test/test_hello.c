/**
 * @file test_hello.c
 * @brief The hello (sys_session.c): a peer's hello opens the session and is answered (a board's first only, a
 *        client's every one), a short one ignored, an id that is this board's, nobody's or another open session's
 *        refused; a new boot id or a new id ends the session first; before the session is open anything else is
 *        answered with NO_SESSION and a hello; NO_SESSION ends an open session; a new session starts with the attach's
 *        dead-man.
 */
#include "host_err.h"
#include "sesstest.h"

void setUp(void) {
  sess_setup();
}

void tearDown(void) {
  sess_teardown();
}

static const uint8_t k_mods[] = {MODULE_ID_ROUTER, STREAM};

/** @brief An attached, not open session (modules ROUTER and STREAM) on up provider `prov`; nothing logged yet. */
static void attached(uint8_t prov, uint32_t ms, uint8_t flags) {
  mk_line(prov, FRAMED_UP);
  TEST_ASSERT_NULL(sys_session_attach(prov, ms, flags, k_mods, sizeof k_mods));
  tprov_logged = 0;
}

/** @brief Asserts that one ERR_SESSION_ID_TAKEN was reported, and forgets it. */
static void assert_id_taken(void) {
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_SESSION_ID_TAKEN, err_tag(host_report(0)));
  host_reports_clear();
}

void test_a_board_s_hello_opens_the_session_and_is_answered(void) {
  attached(3, 0, 0);
  hello_from(3, PEER, 0x1234, 0xABCD);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_sev(0, SESSION_EV_REACHED, PEER);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3);
  const sys_session_info_t i = info_of(3);
  TEST_ASSERT_EQUAL_UINT8(1, i.open);
  TEST_ASSERT_EQUAL_HEX8(PEER, i.peer_id);
  TEST_ASSERT_EQUAL_HEX32(0xABCD, i.build_id);
  data_matrix_port_id_t port = 0;
  TEST_ASSERT_NULL(sys_session_port(PEER, MODULE_ID_ROUTER, &port));
  TEST_ASSERT_EQUAL_HEX16(SYS_SESSION_PORT(3, MODULE_ID_ROUTER), port);
  TEST_ASSERT_NULL(sys_session_port(PEER, STREAM, &port));
  TEST_ASSERT_EQUAL_HEX16(SYS_SESSION_PORT(3, STREAM), port);
  uint8_t peer = 0;
  TEST_ASSERT_TRUE(sys_session_peer(SYS_SESSION_PORT(3, STREAM), &peer));
  TEST_ASSERT_EQUAL_HEX8(PEER, peer);
  peer = 0;
  TEST_ASSERT_TRUE(sys_session_peer(SYS_SESSION_PORT(3, 0), &peer));
  TEST_ASSERT_EQUAL_HEX8(PEER, peer);
}

/** @brief A listener of REACHED that sends to the peer at once, as the ones that share the clock and the watches do. */
static err_h send_on_reached(const sys_event_t* event, void* ctx) {
  (void)ctx;
  static const uint8_t k_call[] = {0x2B, CMD_DIR_READ, 0x05};
  return sys_session_request((uint8_t)event->key.source, (cmd_in_t){k_call, sizeof k_call}, 0, 0, NULL, NULL);
}

void test_what_a_listener_of_reached_sends_comes_after_the_hello(void) {
  uint16_t handle = 0;
  TEST_ASSERT_NULL(sys_event_subscribe(SYS_EVENT_FILTER(SESSION_EV_REACHED), send_on_reached, NULL, SYS_EVENT_RUN_INLINE,
                                       &handle));
  attached(3, 0, 0);
  hello_from(3, PEER, 1, 2);
  TEST_ASSERT_NULL(sys_event_unsubscribe(handle));
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_hello_out(0, 3);  // the peer takes nothing before it, and would end the session
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_REQUEST), out_at(1)->data[0]);
}

void test_a_board_is_answered_its_first_hello_only(void) {
  attached(3, 0, 0);
  hello_from(3, PEER, 1, 2);
  hello_from(3, PEER, 1, 2);
  hello_from(3, PEER, 1, 2);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
}

void test_a_client_is_answered_every_hello(void) {
  attached(3, 0, 0);
  hello_from(3, CLIENT, 1, 0);
  hello_from(3, CLIENT, 1, 0);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_hello_out(0, 3);
  assert_hello_out(1, 3);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);  // one REACHED
  hello_from(3, CMD_SRC_CLIENT_LAST, 1, 0);  // the last client id: the same start renamed
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_CLIENT_LAST, info_of(3).peer_id);
}

void test_a_short_hello_is_ignored(void) {
  attached(3, 0, 0);
  uint8_t body[sizeof(sys_session_hello_t)] = {SYS_SESSION_HELLO};  // a byte short
  peer_send(3, frame(CMD_TYPE(CMD_CONTROL), PEER, MODULE_ID_SESSION, 0, body, sizeof body));
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);
}

void test_a_hello_with_this_board_s_id_or_nobody_s_is_refused(void) {
  attached(3, 0, 0);
  hello_from(3, ME, 1, 2);
  assert_id_taken();
  hello_from(3, CMD_SRC_CLIENT_LAST + 1, 1, 2);
  assert_id_taken();
  hello_from(3, CMD_SRC_SELF, 1, 2);
  assert_id_taken();
  hello_from(3, CMD_SRC_ALL, 1, 2);
  assert_id_taken();
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);
  hello_from(3, CMD_SRC_BOARD_LAST, 1, 2);  // the last board id is a board's
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
}

void test_an_id_another_open_session_holds_is_refused(void) {
  attached(3, 0, 0);
  attached(4, 0, 0);
  hello_from(3, PEER, 1, 2);
  hello_from(4, PEER, 7, 8);
  assert_id_taken();
  TEST_ASSERT_EQUAL_UINT8(0, info_of(4).open);
  hello_from(3, PEER, 1, 2);  // its own session's again: no error
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_no_id_may_be_on_two_sessions(void) {
  attached(3, 0, 0);
  attached(4, 0, 0);
  hello_from(3, CMD_SRC_NONE, 1, 2);
  hello_from(4, CMD_SRC_NONE, 3, 4);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(4).open);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_a_new_boot_id_ends_the_session_first(void) {
  attached(3, 0, SYS_SESSION_SAFETY);
  hello_from(3, PEER, 1, 2);
  host_events_clear(&s_sess_events);
  tprov_logged = 0;
  hello_from(3, PEER, 9, 2);  // the peer restarted
  TEST_ASSERT_EQUAL_UINT32(2, s_sess_events.count);
  assert_gone(0, PEER, 1, 3, 0);
  assert_sev(1, SESSION_EV_REACHED, PEER);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);  // a new session: answered
  assert_hello_out(0, 3);
}

void test_a_new_id_with_the_same_boot_ends_it_without_safety(void) {
  attached(3, 0, SYS_SESSION_SAFETY);
  hello_from(3, PEER, 1, 2);
  host_events_clear(&s_sess_events);
  hello_from(3, PEER2, 1, 2);  // renamed
  TEST_ASSERT_EQUAL_UINT32(2, s_sess_events.count);
  assert_gone(0, PEER, 0, 3, 0);
  assert_sev(1, SESSION_EV_REACHED, PEER2);
  data_matrix_port_id_t port = 0;
  TEST_ASSERT_ERR_ONLY(ERR_SESSION_NO_ROUTE, sys_session_port(PEER, MODULE_ID_ROUTER, &port));
  TEST_ASSERT_NULL(sys_session_port(PEER2, MODULE_ID_ROUTER, &port));
}

void test_before_the_session_is_open_a_frame_is_answered_no_session_and_hello(void) {
  attached(3, 0, 0);
  const uint8_t args[] = {1, 2};
  peer_send(3, frame(CMD_TYPE(CMD_REQUEST), PEER, MODULE_ID_ROUTER, 5, args, sizeof args));
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_ctrl_out(0, 3, SYS_SESSION_NO_SESSION);
  assert_hello_out(1, 3);
  ctrl_from(3, PEER, SYS_SESSION_PING);
  TEST_ASSERT_EQUAL_UINT32(4, tprov_logged);
  assert_ctrl_out(2, 3, SYS_SESSION_NO_SESSION);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
}

void test_a_frame_shorter_than_a_header_is_dropped(void) {
  attached(3, 0, 0);
  peer_send(3, CMD_HEAD - 1);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  open_session(4, PEER);
  peer_send(4, CMD_HEAD - 1);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(4).open);
}

void test_no_session_ends_an_open_session_and_says_hello(void) {
  attached(3, 0, SYS_SESSION_SAFETY);
  hello_from(3, PEER, 1, 2);
  host_events_clear(&s_sess_events);
  tprov_logged = 0;
  ctrl_from(3, PEER, SYS_SESSION_NO_SESSION);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_gone(0, PEER, 1, 3, 0);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3);
  ctrl_from(3, PEER, SYS_SESSION_NO_SESSION);  // not open: only the hello
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  hello_from(3, PEER, 1, 2);  // the same boot opens it again
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  assert_sev(1, SESSION_EV_REACHED, PEER);
}

void test_a_new_session_starts_with_the_attach_s_dead_man(void) {
  attached(3, 300, SYS_SESSION_SAFETY);
  hello_from(3, PEER, 1, 2);
  TEST_ASSERT_NULL(sys_session_leave(PEER));
  TEST_ASSERT_EQUAL_UINT32(0, sys_session_deadman_get(PEER));
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).safety);
  hello_from(3, PEER, 1, 2);  // the same session: still off
  TEST_ASSERT_EQUAL_UINT32(0, sys_session_deadman_get(PEER));
  ctrl_from(3, PEER, SYS_SESSION_NO_SESSION);
  hello_from(3, PEER, 1, 2);  // a new one
  TEST_ASSERT_EQUAL_UINT32(300, sys_session_deadman_get(PEER));
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).safety);
}
