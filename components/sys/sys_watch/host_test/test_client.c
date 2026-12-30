/**
 * @file test_client.c
 * @brief Host tests of sys_watch cached remote reads (sys_watch_client.c): argument checks, ADD/retry/OK gating,
 *        entry storage, the entries passed on and the ones not, error records wrapped as ERR_REMOTE, oversize and cap
 *        checks, staleness, sys_watch_stale(), SESSION_EV_GONE reset, idle cleanup with WATCH REMOVE, and table limit.
 */
#include "host_err.h"
#include "../../sys_session/host_test/sesstest.h"

#include "err_record.h"
#include "kconfig/sys_watch.h"
#include "sys_watch.h"
#include "sys_watch_internal.h"
#include "sys_watch_router.h"

#define MOD_WATCH DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_WATCH)
#define PERIOD_MS ((uint32_t)CONFIG_SYS_WATCH_READ_PERIOD_MS)

static mod_t* s_relay;

static const uint8_t k_rd[] = {0x2B, CMD_DIR_READ, 0x01, 0x02};
static const uint8_t k_rd2[] = {0x2B, CMD_DIR_READ, 0x01, 0x03};
static const uint8_t k_wr[] = {0x2B, CMD_DIR_WRITE, 0x01, 0x02};

/** @brief Sends an OK reply from `peer` on provider `prov` for the last logged outgoing request. */
static void reply_last_ok(uint8_t prov, uint8_t peer) {
  const tprov_pkt_t* k = out_at(tprov_logged - 1u);
  uint16_t seq = 0;
  memcpy(&seq, k->data + 3, sizeof seq);
  peer_send(prov, frame(CMD_TYPE(CMD_ANSWER), peer, k->data[2], seq, NULL, 0));
  host_idle();
}

/** @brief Sends a WATCH PUSH entry from `src` on provider `prov`. */
static void push_entry(uint8_t prov, uint8_t src, uint8_t owner, uint8_t id, router_status_e status, const void* data,
                       uint32_t len) {
  uint8_t body[SYS_WATCH_ENTRY_HEAD + CMD_DATA_MAX];
  body[0] = owner;
  body[1] = id;
  body[2] = status;
  if (len > 0) {
    memcpy(body + SYS_WATCH_ENTRY_HEAD, data, len);
  }
  peer_send(prov, frame(CMD_TYPE(CMD_PUSH), src, MODULE_ID_WATCH, 1, body, SYS_WATCH_ENTRY_HEAD + len));
}

/** @brief A board has the sub-ports that open_board lists; the test links them. */
static const sys_session_sub_t k_peer_rows[] = {{MODULE_ID_ROUTER, 0}, {MODULE_ID_WATCH, 0}};

static void open_board(uint8_t prov, uint8_t peer) {
  mk_line(prov, FRAMED_UP);
  const uint8_t mods[] = {MODULE_ID_ROUTER, MODULE_ID_WATCH};
  TEST_ASSERT_NULL(sys_session_attach(prov, 0, 0, mods, sizeof mods));
  hello_from(prov, peer, 0xB0070000u + peer, 0xB111D000u + peer);
  link_ok(SYS_SESSION_PORT(prov, MODULE_ID_ROUTER), ROUTER_PORT);
  link_ok(SYS_SESSION_PORT(prov, MODULE_ID_WATCH), MOD_WATCH);
  link_ok(MOD_WATCH, SYS_SESSION_PORT(prov, MODULE_ID_WATCH));
  tprov_logged = 0;
  host_events_clear(&s_sess_events);
}

void setUp(void) {
  sess_setup();
  TEST_ASSERT_NULL(sys_session_set_boards(k_peer_rows, ARRAY_LEN(k_peer_rows)));
  open_board(3, PEER);
  s_relay = reg_mod(0, 0x6C);
  link_ok(MOD_WATCH, s_relay->port.id);
}

void tearDown(void) {
  /* Expire all client slots cleanly before next test. */
  host_ms(CONFIG_SYS_WATCH_IDLE_MS + 200u);
  host_reports_clear();
  sess_teardown();
}

void test_read_arg_validation(void) {
  uint8_t buf[16];
  uint32_t len = 0;
  const cmd_in_t rd = {k_rd, sizeof k_rd};
  static const uint8_t big[SYS_WATCH_READ_MAX + 1] = {0x2B, CMD_DIR_READ};

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_watch_read(CMD_SRC_NONE, rd, buf, sizeof buf, &len));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_watch_read(CLIENT, rd, buf, sizeof buf, &len));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_watch_read(ME, rd, buf, sizeof buf, &len));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_watch_read(PEER, (cmd_in_t){k_rd, 1}, buf, sizeof buf, &len));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_watch_read(PEER, (cmd_in_t){big, sizeof big}, buf, sizeof buf, &len));
  err_h nr = sys_watch_read(PEER, (cmd_in_t){k_wr, sizeof k_wr}, buf, sizeof buf, &len);
  TEST_ASSERT_EQUAL_HEX32(ERR_WATCH_NOT_READ, err_tag(nr));
  TEST_ASSERT_EQUAL_UINT8(0, ERR_DATA(nr, ERR_WATCH_NOT_READ)->id);
  err_free(nr);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);

  /* Boundary valid args: FIRST/LAST board IDs, read.len == 2 and SYS_WATCH_READ_MAX. */
  const uint8_t rd2[2] = {0x2B, CMD_DIR_READ};
  uint8_t rdmax[SYS_WATCH_READ_MAX] = {0x2B, CMD_DIR_READ};
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE,
                     sys_watch_read(CMD_SRC_BOARD_FIRST, (cmd_in_t){rd2, sizeof rd2}, buf, sizeof buf, &len));
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE,
                     sys_watch_read(CMD_SRC_BOARD_LAST, (cmd_in_t){rdmax, sizeof rdmax}, buf, sizeof buf, &len));
}

void test_read_adds_watch_gates_on_ok_and_serves_cached_value(void) {
  uint8_t buf[16];
  uint32_t len = 0;
  const cmd_in_t rd = {k_rd, sizeof k_rd};

  /* First read sends WATCH_OP_ADD and returns ERR_WATCH_NO_VALUE. */
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  const tprov_pkt_t* k = out_at(0);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_WATCH, k->data[2]);
  TEST_ASSERT_EQUAL_HEX8(CMD_DIR_WRITE, k->data[CMD_HEAD]);
  TEST_ASSERT_EQUAL_HEX8(WATCH_OP_ADD, k->data[CMD_HEAD + 1]);
  sys_watch_head_t head;
  memcpy(&head, k->data + CMD_HEAD + 2, sizeof head);
  TEST_ASSERT_EQUAL_UINT8(1, head.id);
  TEST_ASSERT_EQUAL_UINT8(SYS_WATCH_ON_CHANGE, head.trigger);
  TEST_ASSERT_EQUAL_UINT16(PERIOD_MS / SYS_WATCH_TICK_MS, head.period);
  TEST_ASSERT_EQUAL_UINT16(2u * (PERIOD_MS / SYS_WATCH_TICK_MS), head.max_silence);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_REQUEST), k->data[0]);
  TEST_ASSERT_EQUAL_UINT16(CMD_HEAD + 2u + sizeof head + sizeof k_rd, k->len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(k_rd, k->data + CMD_HEAD + 2u + sizeof head, sizeof k_rd);

  /* Immediate second read does not resend ADD; after PERIOD_MS it retries. */
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  host_ms(PERIOD_MS);
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);

  /* Entry arriving before ADD OK is ignored. */
  const uint8_t early[] = {0xAA, 0xBB};
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, early, sizeof early);
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd, buf, sizeof buf, &len));

  /* Confirm ADD OK -> zero-byte entry accepted, then value entry served with exact cap. */
  reply_last_ok(3, PEER);
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, NULL, 0);
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT32(0, len);

  const uint8_t val[] = {0x12, 0x34, 0x56};
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, val, sizeof val);
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, buf, sizeof val, &len));
  TEST_ASSERT_EQUAL_UINT32(sizeof val, len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(val, buf, sizeof val);

  /* Foreign owner, wrong board, id 0, or short frame do not overwrite cached value. */
  const uint8_t junk[] = {0xFF};
  push_entry(3, PEER, CLIENT, 1, ROUTER_STATUS_OK, junk, sizeof junk);
  push_entry(3, PEER2, ME, 1, ROUTER_STATUS_OK, junk, sizeof junk);
  push_entry(3, PEER, ME, 0, ROUTER_STATUS_OK, junk, sizeof junk);
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_WATCH, 1, junk, 1));
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT32(sizeof val, len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(val, buf, sizeof val);

  /* Small output cap sets *len and returns ERR_CMD_BAD_LEN. */
  len = 0;
  TEST_ASSERT_ERR_IS(ERR_CMD_BAD_LEN, sys_watch_read(PEER, rd, buf, 2, &len));
  TEST_ASSERT_EQUAL_UINT32(sizeof val, len);
}

void test_only_the_entries_of_a_client_s_watch_are_passed_on(void) {
  const uint8_t val[] = {0x12, 0x34};
  /* This board's cached reads, another owner's entries, an id no watch has: nobody else's business. */
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, val, sizeof val);
  push_entry(3, PEER, ME, CONFIG_SYS_WATCH_CLIENT_MAX, ROUTER_STATUS_OK, val, sizeof val);
  push_entry(3, PEER, CLIENT, CONFIG_SYS_WATCH_CLIENT_MAX + 1, ROUTER_STATUS_OK, val, sizeof val);
  push_entry(3, PEER, ME, 0, ROUTER_STATUS_OK, val, sizeof val);
  TEST_ASSERT_EQUAL_UINT32(0, s_relay->calls);

  /* A watch a client added through this board: on as it came, not back to the board it came from. */
  tprov_logged = 0;
  push_entry(3, PEER, ME, CONFIG_SYS_WATCH_CLIENT_MAX + 1, ROUTER_STATUS_OK, val, sizeof val);
  TEST_ASSERT_EQUAL_UINT32(1, s_relay->calls);
  TEST_ASSERT_EQUAL_HEX8(PEER, s_relay->data[1]);
  TEST_ASSERT_EQUAL_HEX8(ME, s_relay->data[CMD_HEAD]);
  TEST_ASSERT_EQUAL_UINT8(CONFIG_SYS_WATCH_CLIENT_MAX + 1, s_relay->data[CMD_HEAD + 1]);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(val, s_relay->data + CMD_HEAD + SYS_WATCH_ENTRY_HEAD, sizeof val);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_remote_error_and_oversize_entries(void) {
  uint8_t buf[16];
  uint32_t len = 0;
  const cmd_in_t rd = {k_rd, sizeof k_rd};

  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  reply_last_ok(3, PEER);

  /* Error record pushed -> wrapped in ERR_REMOTE. */
  uint8_t rec[ERR_RECORD_MAX];
  err_h src_err = ERR_NEW(ERR_BAD_ARG);
  const uint32_t rlen = err_record(src_err, rec, sizeof rec);
  err_free(src_err);
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_ERROR, rec, rlen);

  err_h got = sys_watch_read(PEER, rd, buf, sizeof buf, &len);
  TEST_ASSERT_NOT_NULL(got);
  TEST_ASSERT_EQUAL_HEX32(ERR_REMOTE, err_tag(got));
  TEST_ASSERT_EQUAL_UINT16(0, ERR_DATA(got, ERR_REMOTE)->seq);
  TEST_ASSERT_EQUAL_HEX32(ERR_BAD_ARG, err_root_tag(got));
  err_free(got);

  /* Entry of exact SYS_WATCH_COPY_MAX bytes succeeds; longer -> ERR_CMD_OUT_FULL. */
  uint8_t exact[SYS_WATCH_COPY_MAX];
  uint8_t bigbuf[SYS_WATCH_COPY_MAX];
  memset(exact, 0x44, sizeof exact);
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, exact, sizeof exact);
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, bigbuf, sizeof bigbuf, &len));
  TEST_ASSERT_EQUAL_UINT32(SYS_WATCH_COPY_MAX, len);

  uint8_t huge[SYS_WATCH_COPY_MAX + 4];
  memset(huge, 0x33, sizeof huge);
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, huge, sizeof huge);
  TEST_ASSERT_ERR_IS(ERR_CMD_OUT_FULL, sys_watch_read(PEER, rd, buf, sizeof buf, &len));
}

void test_staleness_write_invalidation_session_gone_and_idle_remove(void) {
  uint8_t buf[16];
  uint32_t len = 0;
  const cmd_in_t rd = {k_rd, sizeof k_rd};
  const cmd_in_t rd2 = {k_rd2, sizeof k_rd2};
  const uint8_t v = 0x77;

  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  reply_last_ok(3, PEER);
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, &v, 1);
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, buf, sizeof buf, &len));

  /* At exact 3 * PERIOD_MS entry is still fresh; past it -> ERR_WATCH_STALE and re-ADDs. */
  host_ms(3u * PERIOD_MS);
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  tprov_logged = 0;
  host_ms(10u);
  TEST_ASSERT_ERR_IS(ERR_WATCH_STALE, sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  reply_last_ok(3, PEER);

  /* Past 3 * PERIOD_MS with no entry since ADD OK -> ERR_WATCH_NO_VALUE and re-ADDs. */
  tprov_logged = 0;
  host_ms(3u * PERIOD_MS + 10u);
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  reply_last_ok(3, PEER);
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, &v, 1);

  /* Second slot on same board, different target byte. */
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd2, buf, sizeof buf, &len));
  reply_last_ok(3, PEER);
  push_entry(3, PEER, ME, 2, ROUTER_STATUS_OK, &v, 1);

  /* sys_watch_stale matches target_len=2 for k_rd, not k_rd2. */
  tprov_logged = 0;
  sys_watch_stale(PEER, (cmd_in_t){k_wr, 1}, 2);  // too short -> ignored
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  sys_watch_stale(PEER, (cmd_in_t){k_wr, sizeof k_wr}, 2);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(k_rd, out_at(0)->data + CMD_HEAD + 2u + sizeof(sys_watch_head_t), sizeof k_rd);
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd2, buf, sizeof buf, &len));

  /* SESSION_EV_GONE for another peer leaves PEER's slot active; PEER's moves it back to ADDING. */
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, PEER2, 0));
  host_idle();
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd2, buf, sizeof buf, &len));
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, PEER, 0));
  host_idle();
  tprov_logged = 0;
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd2, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  reply_last_ok(3, PEER);

  /* Idle cleanup after CONFIG_SYS_WATCH_IDLE_MS sends WATCH_OP_REMOVE for active slot. */
  tprov_logged = 0;
  host_ms(CONFIG_SYS_WATCH_IDLE_MS + 150u);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_HEX8(WATCH_OP_REMOVE, out_at(0)->data[CMD_HEAD + 1]);
  TEST_ASSERT_EQUAL_UINT8(2, out_at(0)->data[CMD_HEAD + 2]);
}

/** @brief A cached read of k_rd that is active and holds an entry. */
static void hold(router_status_e status, const void* data, uint32_t n) {
  uint8_t buf[8];
  uint32_t len = 0;
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, (cmd_in_t){k_rd, sizeof k_rd}, buf, sizeof buf, &len));
  reply_last_ok(3, PEER);
  push_entry(3, PEER, ME, 1, status, data, n);
}

static void write_answered(void) {
  sys_watch_stale(PEER, (cmd_in_t){k_wr, sizeof k_wr}, 2);
}

void test_after_a_write_the_value_held_is_read_until_the_new_one_comes(void) {
  uint8_t buf[8] = {0};
  uint32_t len = 0;
  const cmd_in_t rd = {k_rd, sizeof k_rd};
  const uint8_t before = 1, late = 2, after = 3;
  hold(ROUTER_STATUS_OK, &before, 1);

  write_answered();
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT8(before, buf[0]);
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, &late, 1);  // the watch from before the write: not taken
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT8(before, buf[0]);
  reply_last_ok(3, PEER);
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT8(before, buf[0]);

  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, &after, 1);
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT8(after, buf[0]);
}

void test_a_value_from_before_a_write_is_not_read_when_it_is_too_old(void) {
  uint8_t buf[8];
  uint32_t len = 0;
  const cmd_in_t rd = {k_rd, sizeof k_rd};
  const uint8_t before = 1, after = 3;
  hold(ROUTER_STATUS_OK, &before, 1);

  write_answered();  // its ADD is never answered
  host_ms(3u * PERIOD_MS + 10u);
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd, buf, sizeof buf, &len));

  reply_last_ok(3, PEER);  // the ADD of that read
  push_entry(3, PEER, ME, 1, ROUTER_STATUS_OK, &after, 1);
  TEST_ASSERT_NULL(sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  TEST_ASSERT_EQUAL_UINT8(after, buf[0]);
}

void test_an_error_from_before_a_write_is_not_read_after_it(void) {
  uint8_t buf[8];
  uint8_t rec[ERR_RECORD_MAX];
  uint32_t len = 0;
  err_h was = ERR_NEW(ERR_BAD_ARG);
  const uint32_t n = err_record(was, rec, sizeof rec);
  err_free(was);
  hold(ROUTER_STATUS_ERROR, rec, n);

  write_answered();

  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE,
                     sys_watch_read(PEER, (cmd_in_t){k_rd, sizeof k_rd}, buf, sizeof buf, &len));
}

void test_a_value_of_a_board_that_went_is_not_read(void) {
  uint8_t buf[8];
  uint32_t len = 0;
  const uint8_t before = 1;
  hold(ROUTER_STATUS_OK, &before, 1);
  write_answered();

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, PEER, 0));
  host_idle();

  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE,
                     sys_watch_read(PEER, (cmd_in_t){k_rd, sizeof k_rd}, buf, sizeof buf, &len));
}

void test_an_idle_read_whose_add_was_not_answered_is_removed_on_its_board_too(void) {
  uint8_t buf[8];
  uint32_t len = 0;
  const cmd_in_t rd = {k_rd, sizeof k_rd};
  TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, rd, buf, sizeof buf, &len));
  tprov_logged = 0;

  host_ms(CONFIG_SYS_WATCH_IDLE_MS + 150u);

  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_HEX8(WATCH_OP_REMOVE, out_at(0)->data[CMD_HEAD + 1]);
  TEST_ASSERT_EQUAL_UINT8(1, out_at(0)->data[CMD_HEAD + 2]);
}

void test_client_table_limit(void) {
  uint8_t buf[8];
  uint32_t len = 0;
  uint8_t req[] = {0x2B, CMD_DIR_READ, 0x00};
  for (uint8_t i = 0; i < CONFIG_SYS_WATCH_CLIENT_MAX; i++) {
    req[2] = i;
    TEST_ASSERT_ERR_IS(ERR_WATCH_NO_VALUE, sys_watch_read(PEER, (cmd_in_t){req, sizeof req}, buf, sizeof buf, &len));
  }
  req[2] = CONFIG_SYS_WATCH_CLIENT_MAX;
  err_h e = sys_watch_read(PEER, (cmd_in_t){req, sizeof req}, buf, sizeof buf, &len);
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(CONFIG_SYS_WATCH_CLIENT_MAX, ERR_DATA(e, ERR_FULL)->max);
  err_free(e);
}
