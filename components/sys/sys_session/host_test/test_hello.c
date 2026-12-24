/**
 * @file test_hello.c
 * @brief The hello (sys_session.c): a peer's hello that names this board opens the session, one that does not is only
 *        answered; each hello of a side not open is answered, one of an open side is not; whichever hello is lost, said
 *        twice or crossed, nothing that was not open is GONE; a new boot id, a new id or a peer that lost its side ends
 *        the session first; a short hello is ignored, an id that is this board's, nobody's or another open session's
 *        refused; before the session is open anything else is answered with a hello; NO_SESSION ends an open session; a
 *        new session starts with the attach's dead-man.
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

/** @brief Asserts that one error was reported, with this tag, and forgets it. */
static void assert_refused(uint32_t tag) {
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(tag, err_tag(host_report(0)));
  host_reports_clear();
}

/** @brief Asserts that one ERR_SESSION_ID_TAKEN was reported, and forgets it. */
static void assert_id_taken(void) {
  assert_refused(ERR_SESSION_ID_TAKEN);
}

void test_a_board_s_hello_opens_the_session_and_is_answered(void) {
  attached(3, 0, 0);
  hello_from(3, PEER, 0x1234, 0xABCD);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_sev(0, SESSION_EV_REACHED, PEER);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3, 0x1234, 1);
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
  assert_hello_out(0, 3, 1, 1);  // the peer takes nothing before it
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_REQUEST), out_at(1)->data[0]);
}

/** @brief The peer's hello that has none of this board's: `boot`, not open. */
static void first_hello(uint8_t prov, uint8_t src, uint32_t boot) {
  say_hello(prov, src, (sys_session_hello_t){.boot_id = boot});
}

/** @brief The hello of a peer that is open with this board: `boot`. */
static void open_hello(uint8_t prov, uint8_t src, uint32_t boot) {
  say_hello(prov, src, (sys_session_hello_t){.boot_id = boot, .peer_boot_id = board_boot_id(), .open = 1});
}

void test_a_hello_that_names_no_one_is_answered_and_opens_nothing(void) {
  attached(3, 0, 0);
  first_hello(3, PEER, 7);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3, 7, 0);
  const sys_session_info_t i = info_of(3);
  TEST_ASSERT_EQUAL_UINT8(0, i.open);
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_NONE, i.peer_id);
  data_matrix_port_id_t port = 0;
  TEST_ASSERT_FALSE(sys_session_find(PEER, MODULE_ID_ROUTER, &port));
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);
}

void test_a_hello_that_names_another_start_of_this_board_opens_nothing(void) {
  attached(3, 0, 0);
  say_hello(3, PEER, (sys_session_hello_t){.boot_id = 7, .peer_boot_id = board_boot_id() + 1u, .open = 1});
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3, 7, 0);  // the peer is in a session of the start before: it hears the new one
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
}

void test_the_answer_of_an_open_peer_opens_the_session_and_is_not_answered(void) {
  attached(3, 0, 0);
  first_hello(3, PEER, 7);
  tprov_logged = 0;
  open_hello(3, PEER, 7);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_sev(0, SESSION_EV_REACHED, PEER);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  open_hello(3, PEER, 7);  // said twice
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
}

void test_two_hellos_that_cross_open_the_session_once(void) {
  attached(3, 0, SYS_SESSION_SAFETY);  // its first hello is on the way
  first_hello(3, PEER, 7);             // the peer's, said before it came
  hello_from(3, PEER, 7, 0);           // the peer's answer to it
  open_hello(3, PEER, 7);              // the peer's answer to the answer above
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_sev(0, SESSION_EV_REACHED, PEER);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_hello_out(0, 3, 7, 0);
  assert_hello_out(1, 3, 7, 1);
}

void test_a_peer_that_lost_the_answer_is_answered_again_and_ends_nothing(void) {
  static const uint8_t k_peers[] = {PEER, CLIENT};
  for (uint8_t i = 0; i < sizeof k_peers; i++) {  // a board and a client: the same
    const uint8_t prov = 3u + i;
    attached(prov, 0, SYS_SESSION_SAFETY);
    first_hello(prov, k_peers[i], 7);
    first_hello(prov, k_peers[i], 7);  // the first answer was lost
    TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
    assert_hello_out(1, prov, 7, 0);
    hello_from(prov, k_peers[i], 7, 0);
    hello_from(prov, k_peers[i], 7, 0);  // the open answer was lost
    TEST_ASSERT_EQUAL_UINT32(4, tprov_logged);
    assert_hello_out(3, prov, 7, 1);
    TEST_ASSERT_EQUAL_UINT8(1, info_of(prov).open);
    TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);  // one REACHED, no GONE
    host_events_clear(&s_sess_events);
  }
}

void test_each_opening_has_a_number_of_its_own(void) {
  attached(3, 0, 0);
  hello_from(3, PEER, 7, 0);
  const uint16_t first = info_of(3).open_seq;
  TEST_ASSERT_NOT_EQUAL(0, first);
  open_hello(3, PEER, 7);
  TEST_ASSERT_EQUAL_UINT16(first, info_of(3).open_seq);  // still the same session
  first_hello(3, PEER, 7);                               // the peer lost its side
  TEST_ASSERT_EQUAL_UINT16(0, info_of(3).open_seq);
  hello_from(3, PEER, 7, 0);
  const uint16_t second = info_of(3).open_seq;
  TEST_ASSERT_NOT_EQUAL(0, second);
  TEST_ASSERT_NOT_EQUAL(first, second);
  TEST_ASSERT_NULL(sys_session_detach(3));  // attached again: not the number it had
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, NULL, 0));
  hello_from(3, PEER, 7, 0);
  TEST_ASSERT_NOT_EQUAL(0, info_of(3).open_seq);
  TEST_ASSERT_NOT_EQUAL(second, info_of(3).open_seq);
}

void test_a_peer_that_lost_its_side_ends_the_session(void) {
  attached(3, 0, SYS_SESSION_SAFETY);
  hello_from(3, PEER, 7, 0);
  host_events_clear(&s_sess_events);
  tprov_logged = 0;
  first_hello(3, PEER, 7);  // the same start, but it has nothing of this board any more
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_gone(0, PEER, 1, 3, 0);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3, 7, 0);
  hello_from(3, PEER, 7, 0);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  assert_sev(1, SESSION_EV_REACHED, PEER);
  first_hello(3, PEER2, 7);  // lost, and renamed since: not only renamed
  assert_gone(2, PEER, 1, 3, 0);
}

void test_a_peer_open_in_a_session_this_side_lost_is_told_so(void) {
  attached(3, 0, 0);
  open_hello(3, PEER, 7);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);  // else the peer would never drop what it holds of the old one
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3, 0, 0);
  hello_from(3, PEER, 7, 0);  // it ended its side
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  open_hello(3, PEER, 8);  // another start of the peer, open in a session that is not this one
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  assert_gone(1, PEER, 0, 3, 0);
  assert_hello_out(2, 3, 0, 0);
}

void test_a_client_that_took_another_id_goes_on_under_it(void) {
  attached(3, 0, 0);
  hello_from(3, CLIENT, 1, 0);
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

void test_a_refused_hello_leaves_an_open_session_as_it_is(void) {
  attached(3, 0, SYS_SESSION_SAFETY);
  hello_from(3, PEER, 7, 0);
  hello_from(3, ME, 7, 0);
  assert_id_taken();
  tprov_logged = 0;
  hello_from(3, PEER, 7, 0);
  assert_hello_out(0, 3, 7, 1);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);  // the first REACHED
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

void test_a_second_app_is_refused_as_an_app_and_the_first_goes_on(void) {
  attached(3, 0, 0);
  attached(4, 0, 0);
  hello_from(3, CLIENT, 1, 2);
  tprov_logged = 0;
  hello_from(4, CLIENT, 7, 8);
  assert_refused(ERR_SESSION_CLIENT_TAKEN);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(4).open);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);  // not answered
}

void test_of_two_half_open_sessions_with_one_id_the_second_is_refused(void) {
  attached(3, 0, 0);
  attached(4, 0, 0);
  first_hello(3, PEER, 7);
  first_hello(4, PEER, 8);  // neither is open: both are answered
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
  hello_from(3, PEER, 7, 0);
  tprov_logged = 0;
  hello_from(4, PEER, 8, 0);
  assert_id_taken();
  TEST_ASSERT_EQUAL_UINT8(0, info_of(4).open);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  host_ms(1010);
  assert_hello_out(0, 4, 0, 0);  // and it is not named any more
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
  assert_hello_out(0, 3, 9, 1);
}

/** @brief A listener that takes the session off its line as soon as its peer is gone. */
static void detach_on_gone(const sys_event_t* e) {
  if (e->key.tag == SESSION_EV_GONE) {
    TEST_ASSERT_NULL(sys_session_detach(3));
  }
}

void test_a_hello_still_under_way_does_not_open_a_session_detached_meanwhile(void) {
  attached(3, 0, 0);
  hello_from(3, PEER, 1, 2);
  host_events_clear(&s_sess_events);
  s_sess_events.then = detach_on_gone;

  hello_from(3, PEER, 9, 2);  // the peer restarted: the session ends, then would open again
  s_sess_events.then = NULL;

  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_gone(0, PEER, 0, 3, 0);
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  TEST_ASSERT_EQUAL_UINT8(0, sessions(all));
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
  host_events_clear(&s_sess_events);
  tprov_logged = 0;
  open_hello(3, PEER, 1);  // renamed again, as an open board says it
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(2, s_sess_events.count);
  assert_gone(0, PEER2, 0, 3, 0);
  assert_sev(1, SESSION_EV_REACHED, PEER);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_before_the_session_is_open_a_frame_is_answered_with_a_hello(void) {
  attached(3, 0, 0);
  const uint8_t args[] = {1, 2};
  peer_send(3, frame(CMD_TYPE(CMD_REQUEST), PEER, MODULE_ID_ROUTER, 5, args, sizeof args));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3, 0, 0);
  first_hello(3, PEER, 7);
  ctrl_from(3, PEER, SYS_SESSION_PING);  // the hello that opens this side was lost: it asks for it
  TEST_ASSERT_EQUAL_UINT32(3, tprov_logged);
  assert_hello_out(2, 3, 7, 0);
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

void test_no_session_ends_an_open_session_and_is_not_answered(void) {
  attached(3, 0, SYS_SESSION_SAFETY);
  hello_from(3, PEER, 1, 2);
  host_events_clear(&s_sess_events);
  tprov_logged = 0;
  ctrl_from(3, PEER, SYS_SESSION_NO_SESSION);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_gone(0, PEER, 1, 3, 0);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  ctrl_from(3, PEER, SYS_SESSION_NO_SESSION);  // not open: nothing
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  hello_from(3, PEER, 1, 2);  // the same boot opens it again
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  assert_sev(1, SESSION_EV_REACHED, PEER);
}

void test_the_end_of_a_half_open_session_is_no_event(void) {
  attached(3, 0, SYS_SESSION_SAFETY);
  first_hello(3, PEER, 7);
  ctrl_from(3, PEER, SYS_SESSION_NO_SESSION);
  first_hello(3, PEER, 7);
  sys_data_provider_set_up(&tprov_seen[3].self->base, false);
  host_idle();
  first_hello(3, PEER, 7);
  first_hello(3, PEER, 8);  // the peer restarted
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);  // no GONE, so no safe state
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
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
