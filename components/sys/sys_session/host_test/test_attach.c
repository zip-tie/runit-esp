/**
 * @file test_attach.c
 * @brief ATTACH and DETACH (sys_session.c): the args refused, a framed provider needed, the line and the sub-ports
 *        registered and the line linked with the provider both ways, the hello on an up provider, the same attach
 *        again a no-op and another refused, a full table, a port the data matrix refuses undoing it all; the sub-ports
 *        and links of the boards on every session (sys_session_set_boards), and which of its sub-ports a board and a
 *        client have; DETACH ending the session and taking the ports out.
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

static err_h attach(uint8_t prov, uint32_t ms, sys_session_flag_e flags) {
  return sys_session_attach(prov, ms, flags, k_mods, sizeof k_mods);
}

void test_attach_refuses_bad_args(void) {
  mk_line(3, FRAMED_UP);
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(0x80, 0, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 1, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, SYS_SESSION_DEADMAN_MIN_MS - 1, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, SYS_SESSION_DEADMAN_MAX_MS + 1, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 0, 1u << 1));  // SAFETY is the only flag
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 0, 1u << 7));
  const uint8_t many[CONFIG_SYS_SESSION_PORTS + 1] = {0};
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, 0, many, sizeof many));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, 0, NULL, 1));
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  TEST_ASSERT_EQUAL_UINT8(0, sessions(all));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
}

void test_attach_takes_the_dead_man_s_bounds_and_none(void) {
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  mk_line(4, SYS_DATA_PROVIDER_STATE_FRAMED);
  mk_line(5, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(attach(3, SYS_SESSION_DEADMAN_MIN_MS, 0));
  TEST_ASSERT_NULL(attach(4, SYS_SESSION_DEADMAN_MAX_MS, SYS_SESSION_SAFETY));
  TEST_ASSERT_NULL(sys_session_attach(5, 0, 0, NULL, 0));  // none for a client
  TEST_ASSERT_EQUAL_UINT16(SYS_SESSION_DEADMAN_MIN_MS, info_of(3).deadman_ms);
  TEST_ASSERT_EQUAL_UINT8(0, info_of(3).safety);
  TEST_ASSERT_EQUAL_UINT16(SYS_SESSION_DEADMAN_MAX_MS, info_of(4).deadman_ms);
  TEST_ASSERT_EQUAL_UINT8(1, info_of(4).safety);
  TEST_ASSERT_EQUAL_UINT16(0, info_of(5).deadman_ms);
}

void test_attach_needs_a_framed_provider(void) {
  TEST_ASSERT_ERR_ONLY(ERR_SESSION_NOT_FRAMED, attach(3, 0, 0));  // none
  mk_line(4, SYS_DATA_PROVIDER_STATE_UP | SYS_DATA_PROVIDER_STATE_WIRED);
  TEST_ASSERT_ERR_ONLY(ERR_SESSION_NOT_FRAMED, attach(4, 0, 0));  // a raw one
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  TEST_ASSERT_EQUAL_UINT8(0, sessions(all));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(4, 0)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(4, MODULE_ID_ROUTER)));
  mk_line(5, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(attach(5, 0, 0));  // the slots it took are free again
}

void test_attach_registers_its_ports_and_links_the_line_both_ways(void) {
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(attach(3, 0, 0));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);  // not up: no hello
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, MODULE_ID_ROUTER)));
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, STREAM)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, MOD2)));
  TEST_ASSERT_TRUE(linked(port_of(3), SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_TRUE(linked(SYS_SESSION_PORT(3, 0), port_of(3)));
  const sys_session_info_t i = info_of(3);
  TEST_ASSERT_EQUAL_UINT8(0, i.open);
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_NONE, i.peer_id);
  TEST_ASSERT_EQUAL_HEX32(0, i.build_id);
}

void test_attach_on_an_up_provider_says_hello(void) {
  mk_line(3, FRAMED_UP);
  TEST_ASSERT_NULL(attach(3, 0, 0));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  assert_hello_out(0, 3, 0, 0);
}

void test_the_same_attach_again_does_nothing_and_another_is_refused(void) {
  mk_line(3, FRAMED_UP);
  TEST_ASSERT_NULL(attach(3, 300, SYS_SESSION_SAFETY));
  TEST_ASSERT_NULL(attach(3, 300, SYS_SESSION_SAFETY));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);  // one hello
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 301, SYS_SESSION_SAFETY));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 300, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 300, SYS_SESSION_SAFETY, k_mods, 1));
  const uint8_t swapped[] = {STREAM, MODULE_ID_ROUTER};
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 300, SYS_SESSION_SAFETY, swapped, sizeof swapped));
  const uint8_t other[] = {MODULE_ID_ROUTER, MOD2};
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 300, SYS_SESSION_SAFETY, other, sizeof other));
  const uint8_t other0[] = {MOD2, STREAM};
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 300, SYS_SESSION_SAFETY, other0, sizeof other0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 300, SYS_SESSION_SAFETY, NULL, 0));
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  TEST_ASSERT_EQUAL_UINT8(1, sessions(all));
  TEST_ASSERT_EQUAL_UINT16(300, all[0].deadman_ms);
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, STREAM)));
}

void test_attach_refuses_past_the_table(void) {
  for (uint8_t i = 0; i < CONFIG_SYS_SESSION_MAX; i++) {
    mk_line((uint8_t)(10 + i), SYS_DATA_PROVIDER_STATE_FRAMED);
    TEST_ASSERT_NULL(sys_session_attach((uint8_t)(10 + i), 0, 0, NULL, 0));
  }
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  err_h e = attach(3, 0, 0);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(CONFIG_SYS_SESSION_MAX, ERR_DATA(e, ERR_FULL)->max);
  err_free(e);
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_NULL(sys_session_detach(10 + CONFIG_SYS_SESSION_MAX - 1));
  TEST_ASSERT_NULL(attach(3, 0, 0));
}

void test_a_port_the_data_matrix_refuses_undoes_the_attach(void) {
  mk_line(3, FRAMED_UP);
  data_matrix_port_t squatter = {.id = SYS_SESSION_PORT(3, STREAM), .in = mod_in};
  TEST_ASSERT_NULL(data_matrix_register(&squatter));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 0, 0));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);  // no hello
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, MODULE_ID_ROUTER)));
  TEST_ASSERT_FALSE(linked(port_of(3), SYS_SESSION_PORT(3, 0)));
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  TEST_ASSERT_EQUAL_UINT8(0, sessions(all));
  TEST_ASSERT_NULL(data_matrix_unregister(&squatter));
  TEST_ASSERT_NULL(attach(3, 0, 0));
}

void test_a_line_that_cannot_be_linked_undoes_the_attach(void) {
  TEST_ASSERT_NULL(mk_a(3, SYS_DATA_PROVIDER_STATE_FRAMED));
  host_idle();
  data_matrix_port_t* p = &tprov_seen[3].self->base.port;
  TEST_ASSERT_NULL(data_matrix_unregister(p));  // the provider is listed, its port is gone: no link to it
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 0, 0));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, STREAM)));
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  TEST_ASSERT_EQUAL_UINT8(0, sessions(all));
  TEST_ASSERT_NULL(data_matrix_register(p));
}

void test_detach_ends_the_session_and_takes_its_ports_out(void) {
  open_with_modules(3, PEER, 0, SYS_SESSION_SAFETY);
  TEST_ASSERT_NULL(sys_session_detach(3));
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
  assert_gone(0, PEER, 1, 3, 0);
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, MODULE_ID_ROUTER)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, STREAM)));
  TEST_ASSERT_FALSE(linked(port_of(3), SYS_SESSION_PORT(3, 0)));
  data_matrix_port_id_t port = 0;
  TEST_ASSERT_ERR_ONLY(ERR_SESSION_NO_ROUTE, sys_session_port(PEER, MODULE_ID_ROUTER, &port));
  TEST_ASSERT_NULL(sys_session_detach(3));  // none: nothing
  TEST_ASSERT_NULL(sys_session_detach(9));
  TEST_ASSERT_EQUAL_UINT32(1, s_sess_events.count);
}

void test_detach_of_a_session_not_open_publishes_nothing(void) {
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(attach(3, 0, 0));
  TEST_ASSERT_NULL(sys_session_detach(3));
  TEST_ASSERT_EQUAL_UINT32(0, s_sess_events.count);
  TEST_ASSERT_NULL(attach(3, 0, 0));  // attached again from scratch
}

/* ---- the sub-ports of a board, and of a client ------------------------------------------------------------------- */

static const sys_session_sub_t k_rows[] = {
    {STREAM, SYS_SESSION_IN},
    {MOD2, SYS_SESSION_OUT},
    {MOD3, SYS_SESSION_IN | SYS_SESSION_OUT},
};

/** @brief The boards' rows are k_rows, and their modules have ports. */
static void boards(void) {
  TEST_ASSERT_NULL(sys_session_set_boards(k_rows, 3));
  reg_mod(0, STREAM);
  reg_mod(1, MOD2);
  reg_mod(2, MOD3);
}

#define MODP(m) DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, (m))

/** @brief Provider `prov`'s session has the sub-ports of k_rows, linked as they say. */
static void assert_rows_linked(uint8_t prov) {
  TEST_ASSERT_TRUE(linked(SYS_SESSION_PORT(prov, STREAM), MODP(STREAM)));
  TEST_ASSERT_FALSE(linked(MODP(STREAM), SYS_SESSION_PORT(prov, STREAM)));
  TEST_ASSERT_FALSE(linked(SYS_SESSION_PORT(prov, MOD2), MODP(MOD2)));
  TEST_ASSERT_TRUE(linked(MODP(MOD2), SYS_SESSION_PORT(prov, MOD2)));
  TEST_ASSERT_TRUE(linked(SYS_SESSION_PORT(prov, MOD3), MODP(MOD3)));
  TEST_ASSERT_TRUE(linked(MODP(MOD3), SYS_SESSION_PORT(prov, MOD3)));
}

void test_every_session_has_the_boards_sub_ports_and_links(void) {
  boards();
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  mk_line(4, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, NULL, 0));
  const uint8_t client[] = {MODULE_ID_ROUTER, MOD3, MOD4};  // MOD3 is a board's too: one sub-port
  TEST_ASSERT_NULL(sys_session_attach(4, 0, 0, client, sizeof client));
  assert_rows_linked(3);
  assert_rows_linked(4);
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(4, MODULE_ID_ROUTER)));
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(4, MOD4)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, MOD4)));
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, NULL, 0));  // the same again: the client's list is what counts
  TEST_ASSERT_NULL(sys_session_attach(4, 0, 0, client, sizeof client));
  const uint8_t whole[] = {MODULE_ID_ROUTER, MOD3, MOD4, STREAM, MOD2};  // the same ports, more of them a client's
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(4, 0, 0, whole, sizeof whole));
}

/** @brief Whether the open session of `peer` has a sub-port of `module`. */
static bool has(uint8_t peer, uint8_t module) {
  data_matrix_port_id_t port = 0;
  return sys_session_find(peer, module, &port);
}

/** @brief The peer `src` on 3 sends a PUSH of `module`, then `module` sends one into its sub-port: 1 + 2 for what
 *         passed, in and out. `probe` is the module's port. */
static uint32_t passes(uint8_t src, uint8_t module, const mod_t* probe) {
  const uint32_t before = probe->calls;
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), src, module, 0, "x", 1));
  tprov_logged = 0;
  const uint32_t n = frame(CMD_TYPE(CMD_PUSH), CMD_SRC_NONE, module, 0, "y", 1);
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_probe, SYS_SESSION_PORT(3, module), 0, (cmd_in_t){s_f, n}, (cmd_in_t){0}));
  return (probe->calls - before) + 2u * tprov_logged;
}

void test_a_sub_port_counts_only_for_the_peer_that_has_it(void) {
  boards();
  mk_line(3, FRAMED_UP);
  const uint8_t client[] = {MODULE_ID_ROUTER, MOD4};
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, client, sizeof client));
  link_ok(SYS_SESSION_PORT(3, MOD4), reg_mod(3, MOD4)->port.id);

  hello_from(3, PEER, 0xB0A2D, 1);
  TEST_ASSERT_TRUE(has(PEER, STREAM));
  TEST_ASSERT_FALSE(has(PEER, MOD4));
  TEST_ASSERT_EQUAL_UINT32(3, passes(PEER, STREAM, &s_mods[0]));
  TEST_ASSERT_EQUAL_UINT32(0, passes(PEER, MOD4, &s_mods[3]));

  ctrl_from(3, PEER, SYS_SESSION_NO_SESSION);  // the board leaves, an app comes on the same line
  hello_from(3, CLIENT, 0xC11E27, 0);
  TEST_ASSERT_TRUE(has(CLIENT, MOD4));
  TEST_ASSERT_FALSE(has(CLIENT, STREAM));
  TEST_ASSERT_EQUAL_UINT32(3, passes(CLIENT, MOD4, &s_mods[3]));
  TEST_ASSERT_EQUAL_UINT32(0, passes(CLIENT, STREAM, &s_mods[0]));

  ctrl_from(3, CLIENT, SYS_SESSION_NO_SESSION);
  hello_from(3, CMD_SRC_NONE, 0xB0A2D, 1);  // a board with no id given is a board
  TEST_ASSERT_EQUAL_UINT32(3, passes(CMD_SRC_NONE, STREAM, &s_mods[0]));
  TEST_ASSERT_EQUAL_UINT32(0, passes(CMD_SRC_NONE, MOD4, &s_mods[3]));
}

void test_a_stream_linked_both_ways_goes_both_ways_between_boards(void) {
  boards();
  mk_line(3, FRAMED_UP);
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, NULL, 0));
  hello_from(3, PEER, 0xB0A2D, 1);
  tprov_logged = 0;

  const uint32_t in = frame(CMD_TYPE(CMD_PUSH), PEER, MOD3, 0, "in", 2);
  peer_send(3, in);
  TEST_ASSERT_EQUAL_UINT32(1, s_mods[2].calls);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(s_f, s_mods[2].data, in);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);

  data_matrix_send(&s_mods[2].port, 0,
                   (cmd_in_t){s_f, frame(CMD_TYPE(CMD_PUSH), CMD_SRC_NONE, MOD3, 0, "out", 3)}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_UINT8(3, out_at(0)->id);
  TEST_ASSERT_EQUAL_HEX8(ME, out_at(0)->data[1]);
  TEST_ASSERT_EQUAL_HEX8_ARRAY("out", out_at(0)->data + CMD_HEAD, 3);
}

void test_an_attach_whose_board_links_fail_is_undone(void) {
  TEST_ASSERT_NULL(sys_session_set_boards(k_rows, 3));
  reg_mod(0, STREAM);  // MOD2 and MOD3 have no port: their links fail
  mk_line(3, FRAMED_UP);
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 0, 0));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, STREAM)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, MOD3)));
  TEST_ASSERT_FALSE(linked(SYS_SESSION_PORT(3, STREAM), MODP(STREAM)));
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  TEST_ASSERT_EQUAL_UINT8(0, sessions(all));
}

void test_an_attach_whose_board_sub_port_fails_does_not_link(void) {
  boards();
  mk_line(3, FRAMED_UP);
  data_matrix_port_t squatter = {.id = SYS_SESSION_PORT(3, MOD3), .in = mod_in};
  TEST_ASSERT_NULL(data_matrix_register(&squatter));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, 0, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_FALSE(linked(SYS_SESSION_PORT(3, STREAM), MODP(STREAM)));
  TEST_ASSERT_NULL(data_matrix_unregister(&squatter));
}

void test_set_boards_refuses_too_many_rows(void) {
  static const sys_session_sub_t many[CONFIG_SYS_SESSION_PORTS + 1];
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_set_boards(many, CONFIG_SYS_SESSION_PORTS + 1));
  TEST_ASSERT_NULL(sys_session_set_boards(many, CONFIG_SYS_SESSION_PORTS));
}

void test_attach_takes_the_most_sub_ports_with_the_boards_among_them(void) {
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  uint8_t mods[CONFIG_SYS_SESSION_PORTS];
  for (uint32_t i = 0; i < CONFIG_SYS_SESSION_PORTS; i++) {
    mods[i] = (uint8_t)(STREAM + i);
  }
  // ROUTER is a board's and not among them: one too many.
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, 0, mods, sizeof mods));
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  TEST_ASSERT_EQUAL_UINT8(0, sessions(all));
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, mods, sizeof mods - 1));
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, mods[CONFIG_SYS_SESSION_PORTS - 2])));
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, MODULE_ID_ROUTER)));
  TEST_ASSERT_NULL(sys_session_detach(3));
  mods[CONFIG_SYS_SESSION_PORTS - 1] = MODULE_ID_ROUTER;
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, mods, sizeof mods));
}
