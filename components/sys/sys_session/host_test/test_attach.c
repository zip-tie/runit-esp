/**
 * @file test_attach.c
 * @brief ATTACH and DETACH (sys_session.c): the args refused, a framed provider needed, the line and the sub-ports
 *        registered and the line linked with the provider both ways, the hello on an up provider, the same attach
 *        again a no-op and another refused, a full table, a port the data matrix refuses undoing it all; a board's
 *        session with the role's rows and links (sys_session_set_boards); DETACH ending the session and taking the
 *        ports out.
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

static err_h attach(uint8_t prov, uint32_t ms, uint8_t flags) {
  return sys_session_attach(prov, ms, flags, k_mods, sizeof k_mods);
}

void test_attach_refuses_bad_args(void) {
  mk_line(3, FRAMED_UP);
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(0x80, 0, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 1, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, SYS_SESSION_DEADMAN_MIN_MS - 1, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, SYS_SESSION_DEADMAN_MAX_MS + 1, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 0, 1u << 3));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, attach(3, 0, 1u << 7));
  const sys_session_sub_t row = {STREAM, SYS_SESSION_IN};
  TEST_ASSERT_NULL(sys_session_set_boards(&row, 1, &row, 1));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, SYS_SESSION_SLAVE | SYS_SESSION_MASTER, NULL, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, SYS_SESSION_SLAVE, k_mods, 1));  // a board's: no modules
  const uint8_t many[CONFIG_SYS_SESSION_PORTS + 1] = {0};
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, 0, many, sizeof many));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, 0, NULL, 1));
  TEST_ASSERT_NULL(sys_session_set_boards(NULL, 0, NULL, 0));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, SYS_SESSION_SLAVE, NULL, 0));  // the role has no rows
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, SYS_SESSION_MASTER, NULL, 0));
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
  TEST_ASSERT_NULL(sys_session_attach(5, 0, 0, NULL, 0));  // no sub-port at all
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
  TEST_ASSERT_EQUAL_UINT8(0, i.role);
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
  const sys_session_sub_t row = {STREAM, SYS_SESSION_IN};
  TEST_ASSERT_NULL(sys_session_set_boards(&row, 1, &row, 1));
  reg_mod(0, STREAM);
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 300, SYS_SESSION_SAFETY | SYS_SESSION_SLAVE, NULL, 0));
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

/* ---- a board's session ------------------------------------------------------------------------------------------- */

static const sys_session_sub_t k_slave[] = {
    {STREAM, SYS_SESSION_IN},
    {MOD2, SYS_SESSION_OUT},
    {MOD3, SYS_SESSION_IN | SYS_SESSION_OUT},
};
static const sys_session_sub_t k_master[] = {
    {MOD4, SYS_SESSION_IN},
};

static void boards(void) {
  TEST_ASSERT_NULL(sys_session_set_boards(k_slave, 3, k_master, 1));
  reg_mod(0, STREAM);
  reg_mod(1, MOD2);
  reg_mod(2, MOD3);
  reg_mod(3, MOD4);
}

#define MODP(m) DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, (m))

void test_a_slave_s_session_has_the_slave_rows_and_links(void) {
  boards();
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(sys_session_attach(3, 0, SYS_SESSION_SLAVE, NULL, 0));
  TEST_ASSERT_EQUAL_UINT8(SYS_SESSION_SLAVE, info_of(3).role);
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, STREAM)));
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, MOD2)));
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, MOD3)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, MOD4)));
  TEST_ASSERT_TRUE(linked(SYS_SESSION_PORT(3, STREAM), MODP(STREAM)));
  TEST_ASSERT_FALSE(linked(MODP(STREAM), SYS_SESSION_PORT(3, STREAM)));
  TEST_ASSERT_FALSE(linked(SYS_SESSION_PORT(3, MOD2), MODP(MOD2)));
  TEST_ASSERT_TRUE(linked(MODP(MOD2), SYS_SESSION_PORT(3, MOD2)));
  TEST_ASSERT_TRUE(linked(SYS_SESSION_PORT(3, MOD3), MODP(MOD3)));
  TEST_ASSERT_TRUE(linked(MODP(MOD3), SYS_SESSION_PORT(3, MOD3)));
  TEST_ASSERT_NULL(sys_session_attach(3, 0, SYS_SESSION_SLAVE, NULL, 0));  // the same again
}

void test_a_master_s_session_has_the_master_rows(void) {
  boards();
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  TEST_ASSERT_NULL(sys_session_attach(3, 0, SYS_SESSION_MASTER, NULL, 0));
  TEST_ASSERT_EQUAL_UINT8(SYS_SESSION_MASTER, info_of(3).role);
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, MOD4)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, STREAM)));
  TEST_ASSERT_TRUE(linked(SYS_SESSION_PORT(3, MOD4), MODP(MOD4)));
  TEST_ASSERT_FALSE(linked(MODP(MOD4), SYS_SESSION_PORT(3, MOD4)));
}

void test_a_board_s_session_whose_links_fail_is_undone(void) {
  TEST_ASSERT_NULL(sys_session_set_boards(k_slave, 3, k_master, 1));
  reg_mod(0, STREAM);  // MOD2 and MOD3 have no port: their links fail
  mk_line(3, FRAMED_UP);
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, SYS_SESSION_SLAVE, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, 0)));
  TEST_ASSERT_FALSE(registered(SYS_SESSION_PORT(3, STREAM)));
  TEST_ASSERT_FALSE(linked(SYS_SESSION_PORT(3, STREAM), MODP(STREAM)));
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  TEST_ASSERT_EQUAL_UINT8(0, sessions(all));
}

void test_set_boards_refuses_too_many_rows(void) {
  static const sys_session_sub_t many[CONFIG_SYS_SESSION_PORTS + 1];
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_set_boards(many, CONFIG_SYS_SESSION_PORTS + 1, k_master, 1));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_set_boards(k_master, 1, many, CONFIG_SYS_SESSION_PORTS + 1));
  TEST_ASSERT_NULL(sys_session_set_boards(many, CONFIG_SYS_SESSION_PORTS, many, CONFIG_SYS_SESSION_PORTS));
}

void test_attach_accepts_the_most_sub_ports(void) {
  mk_line(3, SYS_DATA_PROVIDER_STATE_FRAMED);
  uint8_t mods[CONFIG_SYS_SESSION_PORTS];
  for (uint32_t i = 0; i < CONFIG_SYS_SESSION_PORTS; i++) {
    mods[i] = (uint8_t)(STREAM + i);
  }
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, mods, sizeof mods));
  TEST_ASSERT_TRUE(registered(SYS_SESSION_PORT(3, mods[CONFIG_SYS_SESSION_PORTS - 1])));
}

void test_a_board_s_session_whose_ports_fail_does_not_link(void) {
  boards();
  mk_line(3, FRAMED_UP);
  data_matrix_port_t squatter = {.id = SYS_SESSION_PORT(3, STREAM), .in = mod_in};
  TEST_ASSERT_NULL(data_matrix_register(&squatter));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, sys_session_attach(3, 0, SYS_SESSION_SLAVE, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);
  TEST_ASSERT_FALSE(linked(SYS_SESSION_PORT(3, STREAM), MODP(STREAM)));
  TEST_ASSERT_NULL(data_matrix_unregister(&squatter));
}
