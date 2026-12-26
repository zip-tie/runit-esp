/**
 * @file test_frames.c
 * @brief The frames of an open session (sys_session.c): from the line, a command or an answer of the peer out of the
 *        command sub-port and a PUSH out of its module's, one in another's or in nobody's name dropped, every ping
 *        answered; onto the line, what a sub-port takes with this board's
 *        id when it has none, a PUSH with its class's seq that never waits nor takes spare room, another board's PUSH
 *        to a client only, nothing when the session is not open.
 */
#include "sesstest.h"

#define CMDS 0x71u  // the module probe the command sub-port is linked to
#define MODP(m) DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, (m))

static mod_t* s_cmd;
static mod_t* s_stream;

void setUp(void) {
  sess_setup();
  open_session(3, PEER);
  s_cmd = reg_mod(0, CMDS);
  s_stream = reg_mod(1, STREAM);
  link_ok(SYS_SESSION_PORT(3, MODULE_ID_ROUTER), MODP(CMDS));
  link_ok(SYS_SESSION_PORT(3, STREAM), MODP(STREAM));
}

void tearDown(void) {
  sess_teardown();
}

static const uint8_t k_args[] = {0xA1, 0xA2, 0xA3};

/** @brief Asserts that `m` got exactly s_f's `len` bytes, from `from`, with `flags`. */
static void assert_got(const mod_t* m, data_matrix_port_id_t from, uint8_t flags, uint32_t len) {
  TEST_ASSERT_EQUAL_UINT32(1, m->calls);
  TEST_ASSERT_EQUAL_HEX16(from, m->from);
  TEST_ASSERT_EQUAL_HEX8(flags, m->flags);
  TEST_ASSERT_EQUAL_UINT32(len, m->len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(s_f, m->data, len);
}

void test_a_command_of_the_peer_goes_out_of_the_command_sub_port(void) {
  const uint32_t n = frame(CMD_TYPE(CMD_REQUEST) | ROUTER_FLAG_URGENT, PEER, 0x2B, 0x0102, k_args, sizeof k_args);
  peer_send_flags(3, CMD_SEND_URGENT, n);
  assert_got(s_cmd, SYS_SESSION_PORT(3, MODULE_ID_ROUTER), CMD_SEND_URGENT, n);
  TEST_ASSERT_EQUAL_UINT32(0, s_stream->calls);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_an_answer_of_the_peer_goes_out_of_the_command_sub_port(void) {
  const uint32_t n = frame(CMD_TYPE(CMD_ANSWER), PEER, 0x2B, 7, k_args, sizeof k_args);
  peer_send(3, n);
  assert_got(s_cmd, SYS_SESSION_PORT(3, MODULE_ID_ROUTER), 0, n);
  s_cmd->calls = 0;
  peer_send(3, frame(CMD_TYPE(CMD_ANSWER), PEER, 0x2B, 8, NULL, 0));  // header alone
  assert_got(s_cmd, SYS_SESSION_PORT(3, MODULE_ID_ROUTER), 0, CMD_HEAD);
}

void test_a_frame_in_another_s_name_is_dropped(void) {
  peer_send(3, frame(CMD_TYPE(CMD_REQUEST), PEER2, 0x2B, 1, k_args, sizeof k_args));
  peer_send(3, frame(CMD_TYPE(CMD_ANSWER), CMD_SRC_NONE, 0x2B, 1, k_args, sizeof k_args));
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER2, STREAM, 4, k_args, sizeof k_args));  // a board behind the peer
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), ME, STREAM, 5, k_args, sizeof k_args));     // this board's, come back
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), CMD_SRC_NONE, STREAM, 6, k_args, sizeof k_args));  // nobody's
  TEST_ASSERT_EQUAL_UINT32(0, s_cmd->calls);
  TEST_ASSERT_EQUAL_UINT32(0, s_stream->calls);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_a_push_goes_out_of_its_module_s_sub_port(void) {
  const uint32_t n = frame(CMD_TYPE(CMD_PUSH), PEER, STREAM, 4, k_args, sizeof k_args);
  peer_send(3, n);
  assert_got(s_stream, SYS_SESSION_PORT(3, STREAM), 0, n);
  TEST_ASSERT_EQUAL_UINT32(0, s_cmd->calls);
}

void test_a_push_of_a_board_with_no_id_given_passes_as_it_is(void) {
  open_session(4, CMD_SRC_NONE);
  link_ok(SYS_SESSION_PORT(4, STREAM), MODP(STREAM));
  const uint32_t n = frame(CMD_TYPE(CMD_PUSH), CMD_SRC_NONE, STREAM, 1, k_args, sizeof k_args);
  peer_send(4, n);
  assert_got(s_stream, SYS_SESSION_PORT(4, STREAM), 0, n);
}

void test_a_push_of_a_module_with_no_sub_port_is_dropped(void) {
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MOD2, 1, k_args, sizeof k_args));
  TEST_ASSERT_EQUAL_UINT32(0, s_stream->calls);
  TEST_ASSERT_EQUAL_UINT32(0, s_cmd->calls);
}

void test_another_control_frame_goes_nowhere(void) {
  ctrl_from(3, PEER, 9);
  s_f[CMD_HEAD] = SYS_SESSION_NO_SESSION;  // past len: must not be read
  peer_send(3, frame(CMD_TYPE(CMD_CONTROL), PEER, MODULE_ID_SESSION, 0, NULL, 0));  // no op at all
  TEST_ASSERT_EQUAL_UINT32(0, s_cmd->calls);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
}

void test_every_ping_is_answered_with_a_pong_whatever_the_dead_man(void) {
  ctrl_from(3, PEER, SYS_SESSION_PING);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_ctrl_out(0, 3, SYS_SESSION_PONG);
  TEST_ASSERT_NULL(sys_session_deadman_set(PEER, SYS_SESSION_DEADMAN_MAX_MS, false));
  ctrl_from(3, PEER, SYS_SESSION_PING);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  assert_ctrl_out(1, 3, SYS_SESSION_PONG);
  TEST_ASSERT_EQUAL_UINT32(0, s_cmd->calls);
}

void test_a_pong_is_answered_by_nothing(void) {
  ctrl_from(3, PEER, SYS_SESSION_PONG);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_EQUAL_UINT32(0, s_cmd->calls);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(3).open);
}

/* ---- onto the line ----------------------------------------------------------------------------------------------- */

/** @brief A module sends s_f's `len` bytes with `flags` into session 3's sub-port of `module`. */
static void to_sub(uint8_t module, uint8_t flags, uint32_t len) {
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_probe, SYS_SESSION_PORT(3, module), flags,
                                       (cmd_in_t){s_f, len}, (cmd_in_t){0}));
}

void test_what_a_sub_port_takes_goes_onto_the_line_with_this_board_s_id(void) {
  const uint32_t n = frame(CMD_TYPE(CMD_REQUEST), CMD_SRC_NONE, 0x2B, 0x0304, k_args, sizeof k_args);
  to_sub(MODULE_ID_ROUTER, CMD_SEND_URGENT, n);
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  const tprov_pkt_t* k = out_at(0);
  TEST_ASSERT_EQUAL_UINT8(3, k->id);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_URGENT, k->flags);
  TEST_ASSERT_EQUAL_UINT16(n, k->len);
  s_f[1] = ME;
  TEST_ASSERT_EQUAL_HEX8_ARRAY(s_f, k->data, n);
}

void test_a_frame_in_two_parts_goes_onto_the_line_whole(void) {
  static const uint8_t data[] = {0x51, 0x52, 0x53, 0x54};
  const uint32_t n = frame(CMD_TYPE(CMD_PUSH), CMD_SRC_NONE, STREAM, 0, k_args, sizeof k_args);
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_probe, SYS_SESSION_PORT(3, STREAM), 0, (cmd_in_t){s_f, n},
                                       (cmd_in_t){data, sizeof data}));

  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  const tprov_pkt_t* k = out_at(0);
  TEST_ASSERT_EQUAL_UINT16(n + sizeof data, k->len);
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_NONE, s_f[1]);  // the sender's bytes are not touched
  s_f[1] = ME;
  TEST_ASSERT_EQUAL_HEX8_ARRAY(s_f, k->data, n);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(data, k->data + n, sizeof data);
}

void test_a_first_part_longer_than_a_head_or_a_frame_too_long_is_dropped(void) {
  static const uint8_t data[CMD_FRAME_MAX];
  (void)frame(CMD_TYPE(CMD_PUSH), CMD_SRC_NONE, STREAM, 0, data, DATA_MATRIX_HEAD_MAX);
  const data_matrix_port_id_t to = SYS_SESSION_PORT(3, STREAM);

  data_matrix_send_to(&s_probe, to, 0, (cmd_in_t){s_f, DATA_MATRIX_HEAD_MAX + 1}, (cmd_in_t){data, 1});
  data_matrix_send_to(&s_probe, to, 0, (cmd_in_t){s_f, CMD_HEAD}, (cmd_in_t){data, CMD_DATA_MAX + 1});
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);

  data_matrix_send_to(&s_probe, to, 0, (cmd_in_t){s_f, DATA_MATRIX_HEAD_MAX}, (cmd_in_t){data, 1});
  data_matrix_send_to(&s_probe, to, 0, (cmd_in_t){s_f, CMD_HEAD}, (cmd_in_t){data, CMD_DATA_MAX});
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
}

void test_a_frame_with_a_source_keeps_it(void) {
  const uint32_t n = frame(CMD_TYPE(CMD_ANSWER), PEER2, 0x2B, 1, k_args, sizeof k_args);
  to_sub(MODULE_ID_ROUTER, 0, n);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(s_f, out_at(0)->data, n);
  TEST_ASSERT_EQUAL_HEX8(0, out_at(0)->flags);
}

void test_a_push_gets_the_seq_of_its_class_and_never_waits(void) {
  uint16_t seq[5];
  const uint8_t urgent[5] = {0, 0, ROUTER_FLAG_URGENT, 0, ROUTER_FLAG_URGENT};
  for (uint32_t i = 0; i < 5; i++) {
    const uint32_t n = frame(CMD_TYPE(CMD_PUSH) | urgent[i], CMD_SRC_NONE, STREAM, 0xFFFF, k_args, sizeof k_args);
    to_sub(STREAM, urgent[i], n);
    const tprov_pkt_t* k = out_at(i);
    TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT | CMD_SEND_SPARE | urgent[i], k->flags);
    TEST_ASSERT_EQUAL_HEX8(ME, k->data[1]);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(k_args, k->data + CMD_HEAD, sizeof k_args);
    memcpy(&seq[i], k->data + 3, sizeof seq[i]);
  }
  TEST_ASSERT_EQUAL_UINT16(0, seq[0]);
  TEST_ASSERT_EQUAL_UINT16(1, seq[1]);
  TEST_ASSERT_EQUAL_UINT16(0, seq[2]);  // urgent: its own count
  TEST_ASSERT_EQUAL_UINT16(2, seq[3]);
  TEST_ASSERT_EQUAL_UINT16(1, seq[4]);
}

void test_another_board_s_push_goes_to_a_client_and_never_to_a_board(void) {
  open_session(4, CLIENT);
  open_session(5, CMD_SRC_NONE);  // a board with no id given
  const uint32_t n = frame(CMD_TYPE(CMD_PUSH), PEER2, STREAM, 7, k_args, sizeof k_args);
  for (uint8_t prov = 3; prov <= 5; prov++) {
    TEST_ASSERT_TRUE(data_matrix_send_to(&s_probe, SYS_SESSION_PORT(prov, STREAM), 0,
                                         (cmd_in_t){s_f, n}, (cmd_in_t){0}));
  }
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_UINT8(4, out_at(0)->id);
  TEST_ASSERT_EQUAL_HEX8(PEER2, out_at(0)->data[1]);  // whose it is stays
  TEST_ASSERT_EQUAL_HEX8_ARRAY(k_args, out_at(0)->data + CMD_HEAD, sizeof k_args);

  to_sub(STREAM, 0, frame(CMD_TYPE(CMD_PUSH), ME, STREAM, 7, k_args, sizeof k_args));  // this board's own goes
  uint16_t seq = 0xFFFF;
  memcpy(&seq, out_at(1)->data + 3, sizeof seq);
  TEST_ASSERT_EQUAL_UINT8(3, out_at(1)->id);
  TEST_ASSERT_EQUAL_UINT16(0, seq);  // the one not sent took no seq
}

void test_a_new_attach_starts_the_seqs_again(void) {
  const uint32_t n = frame(CMD_TYPE(CMD_PUSH), CMD_SRC_NONE, STREAM, 0, k_args, sizeof k_args);
  to_sub(STREAM, 0, n);
  to_sub(STREAM, 0, n);
  TEST_ASSERT_NULL(sys_session_detach(3));
  const uint8_t mods[] = {MODULE_ID_ROUTER, STREAM};
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, mods, sizeof mods));
  hello_from(3, PEER, 1, 2);
  tprov_logged = 0;
  to_sub(STREAM, ROUTER_FLAG_URGENT, frame(CMD_TYPE(CMD_PUSH) | ROUTER_FLAG_URGENT, 0, STREAM, 0, k_args, 3));
  to_sub(STREAM, 0, frame(CMD_TYPE(CMD_PUSH), CMD_SRC_NONE, STREAM, 0, k_args, sizeof k_args));
  uint16_t seq = 0xFFFF;
  memcpy(&seq, out_at(0)->data + 3, sizeof seq);
  TEST_ASSERT_EQUAL_UINT16(0, seq);
  memcpy(&seq, out_at(1)->data + 3, sizeof seq);
  TEST_ASSERT_EQUAL_UINT16(0, seq);
}

void test_nothing_goes_onto_the_line_of_a_session_not_open(void) {
  ctrl_from(3, PEER, SYS_SESSION_NO_SESSION);
  tprov_logged = 0;
  to_sub(MODULE_ID_ROUTER, 0, frame(CMD_TYPE(CMD_REQUEST), CMD_SRC_NONE, 0x2B, 1, k_args, sizeof k_args));
  to_sub(STREAM, 0, frame(CMD_TYPE(CMD_PUSH), CMD_SRC_NONE, STREAM, 0, k_args, sizeof k_args));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  hello_from(3, PEER, 0xB0070000u + PEER, 2);
  tprov_logged = 0;
  to_sub(STREAM, 0, frame(CMD_TYPE(CMD_PUSH), CMD_SRC_NONE, STREAM, 0, k_args, sizeof k_args));
  uint16_t seq = 0xFFFF;
  memcpy(&seq, out_at(0)->data + 3, sizeof seq);
  TEST_ASSERT_EQUAL_UINT16(0, seq);  // the dropped PUSH took no seq
}

void test_a_frame_too_short_or_too_long_for_a_sub_port_is_dropped(void) {
  to_sub(MODULE_ID_ROUTER, 0, CMD_HEAD - 1);
  frame(CMD_TYPE(CMD_REQUEST), CMD_SRC_NONE, 0x2B, 1, NULL, 0);
  to_sub(MODULE_ID_ROUTER, 0, CMD_FRAME_MAX + 1);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  to_sub(MODULE_ID_ROUTER, 0, CMD_HEAD);  // a header alone goes
  to_sub(MODULE_ID_ROUTER, 0, CMD_FRAME_MAX);
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  TEST_ASSERT_EQUAL_UINT16(CMD_FRAME_MAX, out_at(1)->len);
}

void test_a_sub_port_leads_to_its_own_session_also_in_a_place_used_before(void) {
  open_session(4, PEER2);
  TEST_ASSERT_NULL(sys_session_detach(3));
  open_session(5, PEER);  // takes the place of the one on 3
  tprov_logged = 0;

  const uint32_t n = frame(CMD_TYPE(CMD_REQUEST), CMD_SRC_NONE, 0x20, 1, "x", 1);
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_probe, SYS_SESSION_PORT(5, MODULE_ID_ROUTER), 0, (cmd_in_t){s_f, n},
                                       (cmd_in_t){0}));
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_probe, SYS_SESSION_PORT(4, MODULE_ID_ROUTER), 0, (cmd_in_t){s_f, n},
                                       (cmd_in_t){0}));

  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  TEST_ASSERT_EQUAL_UINT8(5, out_at(0)->id);
  TEST_ASSERT_EQUAL_UINT8(4, out_at(1)->id);
}
