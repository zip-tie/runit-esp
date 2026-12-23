/**
 * @file test_vm_sub_session.c
 * @brief Host tests of whom the telemetry reaches (vm_sub.c) over real sessions: the subscriber's session and the raw
 *        outputs, no other session; whose list an empty SUBSCRIBE clears; a session that closes and opens again;
 *        another board's telemetry, passed on to the clients.
 */
#include "../../../sys/sys_session/host_test/sesstest.h"

#include "sys_actions.h"
#include "vm_host.h"

#define MOD_VM DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_VM)
/** @brief The lines of the tests: a board's, a client's. */
#define L_BOARD  3u
#define L_CLIENT 4u

static void blk_nop(vm_block_h b) {
  vm_block_set_eno(b, true);
}
VM_BLOCK_TYPE_DEFINE(T_NOP, 60, .run = blk_nop);

err_h sys_actions_request(uint32_t id, bool urgent) {
  (void)id, (void)urgent;
  return NULL;
}

/** @brief The object every test subscribes to. */
static uint16_t s_obj;

/** @brief A board has the sub-ports that open_vm_session lists; the test links them. */
static const sys_session_sub_t k_peer_rows[] = {{MODULE_ID_ROUTER, 0}, {MODULE_ID_VM, 0}};

/** @brief A session of `peer` on `prov` that takes commands and VM telemetry, with VM linked out to it. */
static void open_vm_session(uint8_t prov, uint8_t peer) {
  mk_line(prov, FRAMED_UP);
  const uint8_t mods[] = {MODULE_ID_ROUTER, MODULE_ID_VM};
  TEST_ASSERT_NULL(sys_session_attach(prov, 0, 0, mods, sizeof mods));
  link_ok(SYS_SESSION_PORT(prov, MODULE_ID_ROUTER), ROUTER_PORT);
  link_ok(MOD_VM, SYS_SESSION_PORT(prov, MODULE_ID_VM));
  hello_from(prov, peer, 0xB0070000u + peer, 0xB111D000u + peer);
}

/** @brief `peer` sends SUBSCRIBE of s_obj, or of nothing, on its line. */
static void subscribe_from(uint8_t prov, uint8_t peer, bool any) {
  const uint8_t body[] = {CMD_DIR_WRITE, VM_OP_SUBSCRIBE, any ? 1 : 0, (uint8_t)s_obj, (uint8_t)(s_obj >> 8)};
  peer_send(prov, frame(CMD_TYPE(CMD_REQUEST), peer, MODULE_ID_VM, 1, body, any ? sizeof body : 3u));
  host_idle();
}

/** @brief How many VM frames went onto `prov`'s line. */
static uint32_t vm_frames_on(uint8_t prov) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < tprov_logged; i++) {
    const tprov_pkt_t* k = out_at(i);
    n += k->id == prov && k->data[0] == CMD_TYPE(CMD_PUSH) && k->data[2] == MODULE_ID_VM;
  }
  return n;
}

/** @brief Writes `v` to s_obj, runs a pass, and forgets the frames of before. */
static void change_and_pass(float v) {
  tprov_logged = 0;
  vmh_tele.count = 0;
  TEST_ASSERT_NULL(vmh_write_f(s_obj, v));
  vmh_pass();
}

void setUp(void) {
  sess_setup();
  TEST_ASSERT_NULL(sys_session_set_boards(k_peer_rows, ARRAY_LEN(k_peer_rows)));
  vmh_clean();
  open_vm_session(L_BOARD, PEER);
  open_vm_session(L_CLIENT, CLIENT);
  vmh_prog_t p;
  vmh_init(&p);
  s_obj = vmh_f(&p, 1.0f);
  (void)vmh_block(&p, &(vmh_blk_t){.type = 60});
  vmh_start_scan(&p);
}

void tearDown(void) {
  err_free(vmh_op(VM_OP_RESET, NULL, 0));
  host_ms(VMH_NOTICE_MS);
  sess_teardown();
}

void test_the_telemetry_goes_to_its_subscriber_and_the_raw_outputs_only(void) {
  subscribe_from(L_BOARD, PEER, true);
  change_and_pass(2.0f);
  TEST_ASSERT_EQUAL_UINT32(1, vm_frames_on(L_BOARD));
  TEST_ASSERT_EQUAL_UINT32(0, vm_frames_on(L_CLIENT));  // linked, and not the one that asked
  TEST_ASSERT_EQUAL_UINT32(1, vmh_tele.count);          // the test's port is no session: a raw output

  subscribe_from(L_CLIENT, CLIENT, true);  // one list: it is the client's now
  change_and_pass(3.0f);
  TEST_ASSERT_EQUAL_UINT32(0, vm_frames_on(L_BOARD));
  TEST_ASSERT_EQUAL_UINT32(1, vm_frames_on(L_CLIENT));
}

void test_an_empty_list_clears_only_its_sender_s(void) {
  subscribe_from(L_BOARD, PEER, true);
  subscribe_from(L_CLIENT, CLIENT, false);
  change_and_pass(2.0f);
  TEST_ASSERT_EQUAL_UINT32(1, vm_frames_on(L_BOARD));
  subscribe_from(L_BOARD, PEER, false);
  change_and_pass(3.0f);
  TEST_ASSERT_EQUAL_UINT32(0, vm_frames_on(L_BOARD));
  TEST_ASSERT_EQUAL_UINT32(0, vmh_tele.count);
}

void test_a_subscriber_back_after_its_session_ended_gets_every_change_since(void) {
  subscribe_from(L_BOARD, PEER, true);
  change_and_pass(2.0f);
  ctrl_from(L_BOARD, PEER, SYS_SESSION_NO_SESSION);
  change_and_pass(3.0f);
  TEST_ASSERT_EQUAL_UINT32(0, vm_frames_on(L_BOARD));
  TEST_ASSERT_EQUAL_UINT32(0, vm_frames_on(L_CLIENT));
  TEST_ASSERT_EQUAL_UINT32(0, vmh_tele.count);  // nothing sampled: the change is kept for the subscriber

  hello_from(L_BOARD, PEER, 0xB0070000u + PEER, 0xB111D000u + PEER);
  tprov_logged = 0;
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(1, vm_frames_on(L_BOARD));
  uint16_t start, len;
  const uint8_t* bytes;
  TEST_ASSERT_TRUE(vmh_tele_value(s_obj, &start, &bytes, &len));
  float v;
  memcpy(&v, bytes, sizeof v);
  TEST_ASSERT_EQUAL_FLOAT(3.0f, v);
  tprov_logged = 0;
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(0, vm_frames_on(L_BOARD));  // once
}

void test_another_board_s_telemetry_is_passed_on_to_a_client_and_to_no_board(void) {
  open_vm_session(5, PEER2);
  link_ok(SYS_SESSION_PORT(L_BOARD, MODULE_ID_VM), MOD_VM);
  tprov_logged = 0;
  const uint8_t body[] = {VM_OP_DATA, 0};
  peer_send(L_BOARD, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_VM, 9, body, sizeof body));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_UINT32(1, vm_frames_on(L_CLIENT));
  TEST_ASSERT_EQUAL_HEX8(PEER, out_at(0)->data[1]);
}
