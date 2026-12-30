/**
 * @file test_timer.c
 * @brief What the board timer and the provider events do to a session (sys_session.c): the dead-man's silence ends
 *        it, the pings go at a third of its time, a peer's frame resets the silence, no dead-man ends nothing; a
 *        session not open says hello every second, and what it has of its peer; its provider down or removed ends it,
 *        up says hello, made again links it again; a new board id is taken a tick after it is saved.
 */
#include "sesstest.h"

#include "board_timer.h"

void setUp(void) {
  sess_setup();
}

void tearDown(void) {
  sess_teardown();
}

/** @brief How many control frames `op` went onto `prov`'s line. */
static uint32_t ctrls_on(uint8_t prov, uint8_t op) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < tprov_logged && i < TPROV_LOG_MAX; i++) {
    const tprov_pkt_t* k = &tprov_log[i];
    n += k->id == prov && k->data[0] == CMD_TYPE(CMD_CONTROL) && k->len > CMD_HEAD && k->data[CMD_HEAD] == op;
  }
  return n;
}

/* ---- the dead-man ------------------------------------------------------------------------------------------------ */

void test_silence_past_the_dead_man_ends_the_session(void) {
  open_with_modules(3, PEER, 150, SYS_SESSION_SAFETY);
  host_ms(150);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);
  host_ms(10);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_gone(0, PEER, 1, 3, 1);
}

void test_the_silence_of_a_new_session_starts_at_its_hello(void) {
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED | SYS_DATA_PROVIDER_STATE_UP);
  TEST_ASSERT_NULL(sys_session_attach(3, 150, SYS_SESSION_SAFETY, NULL, 0));
  host_ms(500);  // nobody there yet
  hello_from(3, PEER, 1, 2);
  host_ms(150);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  host_ms(10);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
}

void test_pings_go_at_a_third_of_the_dead_man(void) {
  open_with_modules(3, PEER, 300, 0);
  for (uint32_t i = 0; i < 10; i++) {
    host_ms(100);
    ctrl_from(3, PEER, SYS_SESSION_PONG);  // the peer's answer: all that this dead-man hears
  }
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(10, ctrls_on(3, SYS_SESSION_PING));
  TEST_ASSERT_EQUAL_UINT32(10, tprov_logged);
  assert_ctrl_out(0, 3, SYS_SESSION_PING);
}

void test_pings_wait_for_a_full_third_after_attach_and_after_each_ping(void) {
  open_with_modules(3, PEER, 303, 0);  // third is 101 ms: 10 ticks (100 ms) is not yet a third
  host_ms(100);
  TEST_ASSERT_EQUAL_UINT32(0, ctrls_on(3, SYS_SESSION_PING));
  host_ms(10);
  TEST_ASSERT_EQUAL_UINT32(1, ctrls_on(3, SYS_SESSION_PING));
  ctrl_from(3, PEER, SYS_SESSION_PONG);
  host_ms(100);
  TEST_ASSERT_EQUAL_UINT32(1, ctrls_on(3, SYS_SESSION_PING));
  host_ms(10);
  TEST_ASSERT_EQUAL_UINT32(2, ctrls_on(3, SYS_SESSION_PING));
}

void test_a_frame_of_the_peer_resets_the_silence(void) {
  open_with_modules(3, PEER, 150, 0);
  host_ms(100);
  const uint8_t a = 1;
  peer_send(3, frame(CMD_TYPE(CMD_REQUEST), PEER, 0x2B, 1, &a, 1));
  host_ms(150);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  host_ms(10);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  assert_gone(0, PEER, 0, 3, 1);
}

void test_a_session_with_no_dead_man_never_ends_by_silence_and_never_pings(void) {
  open_session(3, PEER);
  host_ms(3000);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);
}

void test_a_dead_man_set_later_ends_it(void) {
  open_session(3, PEER);
  host_ms(500);
  TEST_ASSERT_NULL(sys_session_deadman_set(PEER, 150, true));  // its silence starts now
  host_ms(150);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  host_ms(10);
  assert_gone(0, PEER, 1, 3, 1);
}

void test_a_peer_that_left_ends_nothing_by_silence(void) {
  open_with_modules(3, PEER, 150, SYS_SESSION_SAFETY);
  TEST_ASSERT_NULL(sys_session_leave(PEER));
  tprov_logged = 0;
  host_ms(1000);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(0, ctrls_on(3, SYS_SESSION_PING));
}

/* ---- the hello of a session not open ----------------------------------------------------------------------------- */

void test_a_session_not_open_says_hello_again_and_again(void) {
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(sys_session_attach(3, 150, 0, NULL, 0));
  host_ms(CONFIG_SYS_SESSION_HELLO_MS - 10u);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  host_ms(20);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3, 0, 0);
  host_ms(CONFIG_SYS_SESSION_HELLO_MS);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_hello_out(1, 3, 0, 0);
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);  // its dead-man runs only when open
}

void test_a_half_open_session_repeats_the_hello_that_names_its_peer(void) {
  mk_line(3, FRAMED_UP);
  TEST_ASSERT_NULL(sys_session_attach(3, 150, SYS_SESSION_SAFETY, NULL, 0));
  say_hello(3, PEER, (sys_session_hello_t){.boot_id = 7});  // the peer has not this board's hello
  tprov_logged = 0;
  host_ms(CONFIG_SYS_SESSION_HELLO_MS + 10u);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);  // a lost answer is said again
  assert_hello_out(0, 3, 7, 0);
  host_ms(CONFIG_SYS_SESSION_HELLO_MS);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_hello_out(1, 3, 7, 0);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);  // no dead-man, no GONE: it was never open
}

void test_a_session_ended_by_silence_names_no_peer(void) {
  open_with_modules(3, PEER, 150, 0);
  host_ms(160);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  tprov_logged = 0;
  host_ms(CONFIG_SYS_SESSION_HELLO_MS + 10u);
  assert_hello_out(0, 3, 0, 0);  // so a peer still open hears that this side ended
}

void test_the_time_to_the_next_hello_counts_from_the_last_hello(void) {
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, NULL, 0));
  host_ms(CONFIG_SYS_SESSION_HELLO_MS + 10u);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  host_ms(CONFIG_SYS_SESSION_HELLO_MS - 20u);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  host_ms(20);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
}

/* ---- the provider's events --------------------------------------------------------------------------------------- */

void test_a_provider_down_whose_event_was_lost_ends_the_session(void) {
  open_with_modules(3, PEER, 0, SYS_SESSION_SAFETY);  // no dead-man: nothing else would end it
  tprov_seen[3].self->base.state &= (uint8_t)~SYS_DATA_PROVIDER_STATE_UP;
  host_ms(20);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_gone(0, PEER, 1, 3, 0);
}

void test_its_provider_down_ends_the_session_and_up_says_hello(void) {
  open_with_modules(3, PEER, 0, SYS_SESSION_SAFETY);
  sys_data_provider_set_up(&tprov_seen[3].self->base, false);
  host_idle();
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_gone(0, PEER, 1, 3, 0);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  sys_data_provider_set_up(&tprov_seen[3].self->base, true);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3, 0, 0);
  hello_from(3, PEER, 1, 2);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
}

void test_its_provider_removed_and_made_again_keeps_the_session_attached(void) {
  open_session(3, PEER);
  TEST_ASSERT_NULL(sys_data_provider_remove(3));
  host_idle();
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).open);
  assert_gone(0, PEER, 0, 3, 0);
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, 0)));  // still attached
  TEST_ASSERT_NULL(mk_a(3, FRAMED_UP));
  host_idle();
  TEST_ASSERT_TRUE(linked(port_of(3), SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_TRUE(linked(SYS_SESSION_PORT(3, 0), port_of(3)));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3, 0, 0);
  hello_from(3, PEER, 5, 6);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
}

void test_its_provider_made_again_not_up_says_no_hello(void) {
  open_session(3, PEER);
  TEST_ASSERT_NULL(sys_data_provider_remove(3));
  TEST_ASSERT_NULL(mk_a(3, SYS_DATA_PROVIDER_STATE_FRAMED));
  host_idle();
  TEST_ASSERT_TRUE(linked(port_of(3), SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_its_provider_made_again_raw_is_not_linked(void) {
  open_session(3, PEER);
  TEST_ASSERT_NULL(sys_data_provider_remove(3));
  TEST_ASSERT_NULL(mk_a(3, SYS_DATA_PROVIDER_STATE_UP));
  host_idle();
  TEST_ASSERT_FALSE(linked(port_of(3), SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());  // ERR_SESSION_NOT_FRAMED, delivered with the event
  host_reports_clear();
}

void test_the_events_of_another_provider_change_nothing(void) {
  open_session(3, PEER);
  mk_line(4, FRAMED_UP);
  sys_data_provider_set_up(&tprov_seen[4].self->base, false);
  TEST_ASSERT_NULL(sys_data_provider_remove(4));
  TEST_ASSERT_NULL(mk_a(0x7F, FRAMED_UP));  // the highest provider a session can have
  TEST_ASSERT_NULL(mk_a(0x83, FRAMED_UP));  // one above it
  host_idle();
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_a_provider_above_the_session_range_does_not_reach_a_session(void) {
  // 0x83 & 0x7F is 3: its events must not be taken for provider 3's
  open_session(3, PEER);
  mk_line(0x83, FRAMED_UP);
  sys_data_provider_set_up(&tprov_seen[0x83].self->base, false);
  host_idle();
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);
}

void test_the_highest_provider_id_works(void) {
  open_session(0x7F, PEER);
  sys_data_provider_set_up(&tprov_seen[0x7F].self->base, false);
  host_idle();
  TEST_ASSERT_EQUAL_UINT8(0, info_of(0x7F).open);
  assert_gone(0, PEER, 0, 0x7F, 0);
}

/* ---- a new board id ---------------------------------------------------------------------------------------------- */

static uint32_t s_rename_done;
static uint8_t s_rename_status;

static err_h rename_done(void* ctx, const cmd_req_t* cmd, router_status_e status, const uint8_t* data, uint32_t len) {
  (void)ctx, (void)cmd, (void)data, (void)len;
  s_rename_done++;
  s_rename_status = status;
  return NULL;
}

void test_a_new_board_id_is_taken_a_tick_after_it_is_saved(void) {
  open_session(3, CMD_SRC_BOARD_LAST);
  open_session(4, CLIENT);
  mk_line(5, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(sys_session_attach(5, 0, 0, NULL, 0));
  link_ok(SYS_SESSION_PORT(3, MODULE_ID_ROUTER), ROUTER_PORT);
  s_rename_done = 0;
  s_rename_status = 0;
  const uint8_t call[] = {0x2B, CMD_DIR_READ, 0x05};
  TEST_ASSERT_NULL(sys_session_request(CMD_SRC_BOARD_LAST, (cmd_in_t){call, sizeof call}, 0, 5000, rename_done, NULL));
  tprov_logged = 0;
  TEST_ASSERT_NULL(board_id_save(0x11, "renamed"));
  TEST_ASSERT_EQUAL_HEX8(ME, board_id());
  host_ms(30);
  TEST_ASSERT_EQUAL_HEX8(0x11, board_id());
  TEST_ASSERT_EQUAL_UINT32(1, s_rename_done);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_rename_status);
  TEST_ASSERT_EQUAL_UINT32(3, s_sess_events.count);
  assert_gone(0, CMD_SRC_BOARD_LAST, 0, 3, 0);  // a board peer hears the new id as a new session, no safety
  assert_sev(1, SESSION_EV_REACHED, CMD_SRC_BOARD_LAST);
  assert_sev(2, SESSION_EV_IDENTITY, 0x11);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);  // the hello of each open session, with the new id
  assert_hello_out(0, 3, 0xB0070000u + CMD_SRC_BOARD_LAST, 1);  // open: the peer takes the id, the session goes on
  assert_hello_out(1, 4, 0xB0070000u + CLIENT, 1);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(4).open);
  host_ms(100);
  TEST_ASSERT_EQUAL_UINT32(3, s_sess_events.count);  // taken once
}

/* ---- other timers cannot stretch the dead-man -------------------------------------------------------------------- */

static board_timer_t s_slow;

/** @brief An ordinary timer whose callback takes 90 of every 100 ms (a driver on a slow bus). */
static void slow_cb(void* ctx) {
  (void)ctx;
  vTaskDelay(pdMS_TO_TICKS(90));  // first-ok: the slow callback, in the simulated time
}

void test_a_slow_timer_callback_does_not_stretch_the_dead_man(void) {
  board_timer_init(&s_slow, slow_cb, NULL);
  board_timer_start(&s_slow, 100);
  open_with_modules(3, PEER, 150, SYS_SESSION_SAFETY);
  host_ms(160);
  const uint8_t open = info_of(3).open;
  board_timer_stop(&s_slow);
  host_ms(100);
  TEST_ASSERT_EQUAL_UINT8(0, open);
}
