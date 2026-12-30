/**
 * @file test_router.c
 * @brief The router of MODULE_ID_SESSION (router/sys_session_router.c): ID read and written (taken a tick later),
 *        PEERS as a count and a row per session, ATTACH with its modules, DETACH, and FORWARD of a request to a board
 *        over its open session, answered raw, and refused to a board; reached through router_route.
 */
#include "host_err.h"
#include "sesstest.h"

#include "err_record.h"
#include "router.h"

void setUp(void) {
  sess_setup();
}

void tearDown(void) {
  sess_teardown();
}

static uint8_t s_ans[256];
static uint32_t s_ans_len;

/** @brief Routes [MODULE_ID_SESSION][dir][code][payload], the answer into s_ans with room for `cap` bytes. */
static err_h route_cap(cmd_dir_e dir, uint8_t code, const void* payload, uint32_t len, uint32_t cap) {
  uint8_t frame_[64] = {MODULE_ID_SESSION, dir, code};
  memcpy(frame_ + 3, payload, len);
  memset(s_ans, 0xA5, sizeof s_ans);
  cmd_out_t out = {.data = s_ans, .cap = cap, .len = 0};
  const err_h e = router_route((cmd_in_t){.data = frame_, .len = 3 + len}, &out);
  s_ans_len = out.len;
  return e;
}

static err_h route(cmd_dir_e dir, uint8_t code, const void* payload, uint32_t len) {
  return route_cap(dir, code, payload, len, sizeof s_ans);
}

void test_id_reads_this_board_s_id_and_name(void) {
  TEST_ASSERT_NULL(route(CMD_DIR_READ, SESSION_OP_ID, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(sizeof(sys_session_id_args_t), s_ans_len);
  sys_session_id_args_t id;
  memcpy(&id, s_ans, sizeof id);
  TEST_ASSERT_EQUAL_HEX8(ME, id.board_id);
  TEST_ASSERT_EQUAL_STRING("tester", id.name);
}

void test_id_write_is_taken_a_tick_later(void) {
  sys_session_id_args_t id = {.board_id = 0x12};
  strcpy(id.name, "other");
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SESSION_OP_ID, &id, sizeof id));
  TEST_ASSERT_EQUAL_HEX8(ME, board_id());
  host_ms(30);
  TEST_ASSERT_EQUAL_HEX8(0x12, board_id());
  char name[BOARD_NAME_SIZE];
  board_name(name);
  TEST_ASSERT_EQUAL_STRING("other", name);
  id.board_id = CLIENT;  // not a board's
  TEST_ASSERT_ERR_HAS(ERR_BAD_ARG, route(CMD_DIR_WRITE, SESSION_OP_ID, &id, sizeof id));
}

void test_peers_answers_a_row_per_session(void) {
  TEST_ASSERT_NULL(route(CMD_DIR_READ, SESSION_OP_PEERS, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(1, s_ans_len);
  TEST_ASSERT_EQUAL_UINT8(0, s_ans[0]);
  open_with_modules(3, PEER, 300, SYS_SESSION_SAFETY);
  mk_line(4, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(sys_session_attach(4, 0, 0, NULL, 0));
  TEST_ASSERT_NULL(route(CMD_DIR_READ, SESSION_OP_PEERS, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(1 + 2 * sizeof(sys_session_info_t), s_ans_len);
  TEST_ASSERT_EQUAL_UINT8(2, s_ans[0]);
  sys_session_info_t rows[2];
  memcpy(rows, s_ans + 1, sizeof rows);
  TEST_ASSERT_EQUAL_UINT8(3, rows[0].provider);
  TEST_ASSERT_EQUAL_UINT8(1, rows[0].open);
  TEST_ASSERT_EQUAL_HEX8(PEER, rows[0].peer_id);
  TEST_ASSERT_EQUAL_UINT8(1, rows[0].safety);
  TEST_ASSERT_EQUAL_HEX32(0xB111D000u + PEER, rows[0].build_id);
  TEST_ASSERT_EQUAL_UINT16(300, rows[0].deadman_ms);
  TEST_ASSERT_NOT_EQUAL(0, rows[0].open_seq);
  const uint8_t listed[SYS_SESSION_INFO_MODULES] = {MODULE_ID_ROUTER, STREAM};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(listed, rows[0].modules, sizeof listed);
  TEST_ASSERT_EQUAL_UINT8(4, rows[1].provider);
  TEST_ASSERT_EQUAL_UINT8(0, rows[1].open);
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_NONE, rows[1].peer_id);
  TEST_ASSERT_EQUAL_UINT16(0, rows[1].open_seq);
  const uint8_t none[SYS_SESSION_INFO_MODULES] = {0};  // what a board has is not listed
  TEST_ASSERT_EQUAL_HEX8_ARRAY(none, rows[1].modules, sizeof none);
  TEST_ASSERT_ERR_HAS(ERR_CMD_OUT_FULL, route_cap(CMD_DIR_READ, SESSION_OP_PEERS, NULL, 0, s_ans_len - 1));
  TEST_ASSERT_ERR_HAS(ERR_CMD_OUT_FULL, route_cap(CMD_DIR_READ, SESSION_OP_PEERS, NULL, 0, 0));
}

void test_attach_and_detach(void) {
  mk_line(3, FRAMED_UP);
  uint8_t p[sizeof(sys_session_attach_args_t) + 2];
  const sys_session_attach_args_t head = {.provider = 3, .flags = SYS_SESSION_SAFETY, .deadman_ms = 300};
  memcpy(p, &head, sizeof head);
  p[sizeof head] = MODULE_ID_ROUTER;
  p[sizeof head + 1] = STREAM;
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SESSION_OP_ATTACH, p, sizeof p));
  TEST_ASSERT_EQUAL_UINT16(300, info_of(3).deadman_ms);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).safety);
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, STREAM)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, MOD2)));
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SESSION_OP_ATTACH, p, sizeof p));  // the same again
  TEST_ASSERT_ERR_HAS(ERR_BAD_ARG, route(CMD_DIR_WRITE, SESSION_OP_ATTACH, p, sizeof head + 1));  // another
  const sys_session_detach_args_t d = {.provider = 3};
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SESSION_OP_DETACH, &d, sizeof d));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, 0)));
}

/** @brief Asks for a FORWARD to PEER2 in a request frame of `src` on 3; the ERROR answer's chain into `chain`. */
static void forward_asked_by(uint8_t src, err_h* chain) {
  const uint8_t body[] = {CMD_DIR_WRITE, SESSION_OP_FORWARD, PEER2, 0x2B, CMD_DIR_READ, 0x02};
  peer_send(3, frame(CMD_TYPE(CMD_REQUEST), src, MODULE_ID_SESSION, 7, body, sizeof body));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  const tprov_pkt_t* k = out_at(0);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_ANSWER) | CMD_TYPE_STATUS, k->data[0]);
  TEST_ASSERT_NULL(err_record_parse(k->data + CMD_HEAD, k->len - CMD_HEAD, chain));
}

void test_forward_of_a_board_is_refused_a_command_goes_one_board_far(void) {
  open_session(3, PEER);
  link_ok(SYS_SESSION_PORT(3, MODULE_ID_ROUTER), ROUTER_PORT);
  err_h chain = NULL;

  forward_asked_by(PEER, &chain);

  const err_h relay = err_find(chain, ERR_SESSION_RELAY);
  TEST_ASSERT_NOT_NULL(relay);
  TEST_ASSERT_EQUAL_HEX8(PEER, ERR_DATA(relay, ERR_SESSION_RELAY)->src);
  TEST_ASSERT_EQUAL_HEX8(PEER2, ERR_DATA(relay, ERR_SESSION_RELAY)->dst);
  err_free(chain);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count()); /* the refused command, in this board's errors too */
  host_reports_clear();
}

/** @brief The peer on 3: answers the first request on its line with [0x99, 0x98, 0x97]. */
static void responder(void* arg) {
  (void)arg;
  while (tprov_logged == 0) {
    vTaskDelay(1);
  }
  vTaskDelay(pdMS_TO_TICKS(50));  // well past 1 ms: proves FORWARD uses the default timeout
  uint16_t seq = 0;
  memcpy(&seq, tprov_log[0].data + 3, sizeof seq);
  const uint8_t ans[] = {0x99, 0x98, 0x97};
  peer_send(3, frame(CMD_TYPE(CMD_ANSWER), PEER, tprov_log[0].data[2], seq, ans, sizeof ans));
  vTaskDelete(NULL);
}

void test_forward_calls_a_board_and_answers_its_answer_raw(void) {
  open_session(3, PEER);
  link_ok(SYS_SESSION_PORT(3, MODULE_ID_ROUTER), ROUTER_PORT);
  TaskHandle_t h = NULL;
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(responder, "peer", 4096, NULL, 5, &h));
  const uint8_t p[] = {PEER, 0x2B, CMD_DIR_READ, 0x02};
  TEST_ASSERT_NULL(route(CMD_DIR_WRITE, SESSION_OP_FORWARD, p, sizeof p));
  TEST_ASSERT_EQUAL_UINT32(3, s_ans_len);
  const uint8_t want[] = {0x99, 0x98, 0x97};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s_ans, sizeof want);
  const tprov_pkt_t* k = out_at(0);  // what went to the board: the inner request
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_REQUEST), k->data[0]);
  TEST_ASSERT_EQUAL_HEX8(0, k->flags & CMD_SEND_URGENT);
  TEST_ASSERT_EQUAL_HEX8(0x2B, k->data[2]);
  TEST_ASSERT_EQUAL_UINT16(CMD_HEAD + 2, k->len);
  TEST_ASSERT_EQUAL_HEX8(CMD_DIR_READ, k->data[CMD_HEAD]);
  TEST_ASSERT_EQUAL_HEX8(0x02, k->data[CMD_HEAD + 1]);
}

void test_forward_refuses_what_is_no_board_s_request(void) {
  open_session(3, PEER);
  const uint8_t none[] = {CMD_SRC_NONE, 0x2B, CMD_DIR_READ};
  TEST_ASSERT_ERR_HAS(ERR_BAD_ARG, route(CMD_DIR_WRITE, SESSION_OP_FORWARD, none, sizeof none));
  const uint8_t client[] = {CLIENT, 0x2B, CMD_DIR_READ};
  TEST_ASSERT_ERR_HAS(ERR_BAD_ARG, route(CMD_DIR_WRITE, SESSION_OP_FORWARD, client, sizeof client));
  const uint8_t last_plus[] = {CMD_SRC_BOARD_LAST + 1, 0x2B, CMD_DIR_READ};
  TEST_ASSERT_ERR_HAS(ERR_BAD_ARG, route(CMD_DIR_WRITE, SESSION_OP_FORWARD, last_plus, sizeof last_plus));
  const uint8_t short_[] = {PEER, 0x2B};
  TEST_ASSERT_ERR_HAS(ERR_BAD_ARG, route(CMD_DIR_WRITE, SESSION_OP_FORWARD, short_, sizeof short_));
  const uint8_t no_session[] = {PEER2, 0x2B, CMD_DIR_READ};
  TEST_ASSERT_ERR_HAS(ERR_SESSION_NO_ROUTE, route(CMD_DIR_WRITE, SESSION_OP_FORWARD, no_session, sizeof no_session));
  const uint8_t first[] = {CMD_SRC_BOARD_FIRST, 0x2B, CMD_DIR_READ};  // a board: no session with it
  TEST_ASSERT_ERR_HAS(ERR_SESSION_NO_ROUTE, route(CMD_DIR_WRITE, SESSION_OP_FORWARD, first, sizeof first));
  const uint8_t last[] = {CMD_SRC_BOARD_LAST, 0x2B, CMD_DIR_READ};
  TEST_ASSERT_ERR_HAS(ERR_SESSION_NO_ROUTE, route(CMD_DIR_WRITE, SESSION_OP_FORWARD, last, sizeof last));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}
