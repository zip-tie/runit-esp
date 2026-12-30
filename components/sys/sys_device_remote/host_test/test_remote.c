/**
 * @file test_remote.c
 * @brief Host tests of sys_device_remote (sys_device_remote.c, router/sys_device_remote_router.c) with real
 *        sys_device, sys_session, sys_watch and router_queue: subscriptions and router ops, outgoing device events,
 *        sweeps and error frames, incoming remote events/errors/unsubscribe, remote calls (wireless, wired,
 *        direct, down mapping), and no relay: what another board asks of a remote device of this board is refused.
 */
#include "host_err.h"
#include "../../sys_session/host_test/sesstest.h"

#include "err_record.h"
#include "kconfig/sys_device_remote.h"
#include "kconfig/sys_watch.h"
#include "router.h"
#include "sys_device.h"
#include "sys_device_driver.h"
#include "sys_device_events.h"
#include "sys_device_remote.h"
#include "sys_device_remote_errors.h"
#include "sys_device_remote_router.h"
#include "sys_device_router.h"
#include "sys_watch_router.h"

#define MOD_REMOTE DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_REMOTE)
#define TDEV_TYPE_ID   0x7F01u
#define TPLAIN_TYPE_ID 0x7F02u
#define FAIL_RESUME    0x04u

extern uint8_t tspy_fail[SYS_DEVICE_COUNT];
extern void tspy_reset(void);

typedef struct __attribute__((packed)) {
  uint8_t res, use, need, call;
} tdev_cfg_t;

typedef struct __attribute__((packed)) {
  uint8_t no_level;
} tplain_cfg_t;

static void mk_tdev(uint8_t id) {
  const tdev_cfg_t cfg = {0, SYS_DEVICE_ID_NONE, SYS_DEVICE_ID_NONE, SYS_DEVICE_ID_NONE};
  uint8_t f[SYS_DEVICE_CREATE_HDR + sizeof cfg];
  const uint16_t t = TDEV_TYPE_ID;
  memcpy(f, &t, 2);
  f[2] = 0;
  memcpy(f + 3, &cfg, sizeof cfg);
  TEST_ASSERT_NULL(sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE, f, sizeof f));
}

static void mk_tplain(uint8_t id) {
  const tplain_cfg_t cfg = {0};
  uint8_t f[SYS_DEVICE_CREATE_HDR + sizeof cfg];
  const uint16_t t = TPLAIN_TYPE_ID;
  memcpy(f, &t, 2);
  f[2] = 0;
  memcpy(f + 3, &cfg, sizeof cfg);
  TEST_ASSERT_NULL(sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE, f, sizeof f));
}

static void mk_remote(uint8_t id, uint8_t board, uint8_t remote_id, sys_device_remote_flag_e flags) {
  uint8_t f[5];
  const uint16_t t = TDEV_TYPE_ID;
  memcpy(f, &t, 2);
  f[2] = board;
  f[3] = remote_id;
  f[4] = flags;
  TEST_ASSERT_NULL(sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, f, sizeof f));
}

/** @brief A board has the sub-ports that open_remote_peer lists; the test links them. */
static const sys_session_sub_t k_peer_rows[] = {{MODULE_ID_ROUTER, 0}, {MODULE_ID_REMOTE, 0}, {MODULE_ID_WATCH, 0}};

static void open_remote_peer(uint8_t prov, uint8_t peer, uint8_t extra_state) {
  mk_line(prov, (uint8_t)(FRAMED_UP | extra_state));
  const uint8_t mods[] = {MODULE_ID_ROUTER, MODULE_ID_REMOTE, MODULE_ID_WATCH};
  TEST_ASSERT_NULL(sys_session_attach(prov, 0, 0, mods, sizeof mods));
  hello_from(prov, peer, 0xB0070000u + peer, 0xB111D000u + peer);
  link_ok(SYS_SESSION_PORT(prov, MODULE_ID_ROUTER), ROUTER_PORT);
  link_ok(SYS_SESSION_PORT(prov, MODULE_ID_REMOTE), MOD_REMOTE);
  link_ok(MOD_REMOTE, SYS_SESSION_PORT(prov, MODULE_ID_REMOTE));
  host_idle();
  tprov_logged = 0;
}

void setUp(void) {
  sess_setup();
  TEST_ASSERT_NULL(sys_session_set_boards(k_peer_rows, ARRAY_LEN(k_peer_rows)));
  tspy_reset();
}

void tearDown(void) {
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  const uint8_t n = sessions(all);
  for (uint8_t i = 0; i < n; i++) {
    TEST_ASSERT_NULL(sys_session_detach(all[i].provider));
  }
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, CMD_SRC_ALL, 0));
  err_free(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE));
  host_idle();
  tspy_reset();
  host_reports_clear();
  sess_teardown();
}

void test_subscribe_validation_handoff_limit_and_router(void) {
  open_remote_peer(3, PEER, 0);
  open_remote_peer(4, PEER2, 0);

  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_device_remote_subscribe(1, CMD_SRC_SELF));
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_device_remote_subscribe(1, CMD_SRC_NONE));
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_device_remote_subscribe(1, CMD_SRC_ALL));
  TEST_ASSERT_ERR_ROOT(ERR_SESSION_NO_ROUTE, sys_device_remote_subscribe(1, CLIENT));
  TEST_ASSERT_ERR_ROOT(ERR_DEV_BAD_ID, sys_device_remote_subscribe(SYS_DEVICE_COUNT, PEER));
  TEST_ASSERT_ERR_ROOT(ERR_DEV_BAD_ID, sys_device_remote_subscribe(SYS_DEVICE_ID_NONE, PEER));

  /* Router without origin fails for SUBSCRIBE and UNSUBSCRIBE. */
  const uint8_t sub_req[] = {MODULE_ID_REMOTE, CMD_DIR_WRITE, REMOTE_OP_SUBSCRIBE, 1};
  const uint8_t unsub_req[] = {MODULE_ID_REMOTE, CMD_DIR_WRITE, REMOTE_OP_UNSUBSCRIBE, 1};
  uint8_t ans[32];
  cmd_out_t out = {.data = ans, .cap = sizeof ans};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, router_route((cmd_in_t){sub_req, sizeof sub_req}, &out));
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, router_route((cmd_in_t){unsub_req, sizeof unsub_req}, &out));

  /* Subscribe PEER and PEER2 to dev 1; idempotent re-subscribe; unsubscribe PEER hands listener to PEER2. */
  TEST_ASSERT_NULL(sys_device_remote_subscribe(1, PEER));
  TEST_ASSERT_NULL(sys_device_remote_subscribe(1, PEER));  // idempotent
  TEST_ASSERT_NULL(sys_device_remote_subscribe(1, PEER2));
  sys_device_remote_unsubscribe(1, PEER);
  sys_device_remote_unsubscribe(1, PEER2);

  /* Fill table -> ERR_REMOTE_SUBS_FULL. */
  for (uint8_t i = 0; i < CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS; i++) {
    TEST_ASSERT_NULL(sys_device_remote_subscribe((uint8_t)(i + 1u), PEER));
  }
  TEST_ASSERT_ERR_ROOT(ERR_REMOTE_SUBS_FULL, sys_device_remote_subscribe(SYS_DEVICE_COUNT - 1u, PEER));
}

void test_sweeps_and_errors_go_to_subscribed_peer(void) {
  open_remote_peer(3, PEER, 0);
  mk_tdev(1);
  mk_tplain(2);  // no OP_RESET
  mk_tdev(3);    // unsubscribed
  host_idle();

  TEST_ASSERT_NULL(sys_device_remote_subscribe(1, PEER));
  TEST_ASSERT_NULL(sys_device_remote_subscribe(2, PEER));
  TEST_ASSERT_NULL(sys_device_remote_subscribe(9, PEER));  // non-existent device
  tprov_logged = 0;

  /* SUSPEND sweep reaches dev 1 and 2, not 3 or 9. */
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(2, tprov_logged);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_REMOTE, out_at(0)->data[2]);
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_REMOTE_EVENT, out_at(0)->data[CMD_HEAD + 1]);

  /* RESUME sweep skips dev 1 when its resume fails. */
  tprov_logged = 0;
  tspy_fail[1] = FAIL_RESUME;
  err_free(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESUME));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_UINT8(2, out_at(0)->data[CMD_HEAD]);
  tspy_fail[1] = 0;
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESUME));
  host_idle();

  /* RESET sweep reaches dev 1 (has OP_RESET), not dev 2 (tplain). */
  tprov_logged = 0;
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESET));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_UINT8(1, out_at(0)->data[CMD_HEAD]);

  /* sys_device_remote_on_error sends urgent ERROR frame for subscribed device only, and ignores cmd != NULL. */
  tprov_logged = 0;
  err_h e1 = ERR_WRAP(ERR_NEW(ERR_BAD_ARG), ERR_DEV_ID, .id = 1);
  err_h e3 = ERR_WRAP(ERR_NEW(ERR_BAD_ARG), ERR_DEV_ID, .id = 3);
  const cmd_req_t dummy_cmd = {0};
  sys_device_remote_on_error(e1, &dummy_cmd);  // cmd != NULL -> ignored
  sys_device_remote_on_error(e3, NULL);        // unsubscribed -> ignored
  sys_device_remote_on_error(e1, NULL);        // subscribed -> sent urgent
  err_free(e1);
  err_free(e3);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_UINT8(1, out_at(0)->data[CMD_HEAD]);
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_REMOTE_ERROR, out_at(0)->data[CMD_HEAD + 1]);
  TEST_ASSERT_TRUE((out_at(0)->flags & CMD_SEND_URGENT) != 0);
}

void test_incoming_remote_event_error_and_unknown_unsubscribe(void) {
  open_remote_peer(3, PEER, 0);
  mk_remote(10, PEER, 5, SYS_DEVICE_REMOTE_WIRELESS);
  host_idle();

  /* Creating remote device sent REMOTE_OP_SUBSCRIBE to PEER. */
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_REMOTE, out_at(0)->data[2]);
  TEST_ASSERT_EQUAL_HEX8(REMOTE_OP_SUBSCRIBE, out_at(0)->data[CMD_HEAD + 1]);
  TEST_ASSERT_EQUAL_UINT8(5, out_at(0)->data[CMD_HEAD + 2]);
  tprov_logged = 0;

  /* Incoming EVENT for remote dev 5 on PEER is republished with source == local (10). */
  static host_events_t s_repub;
  host_events_listen(&s_repub, (sys_event_key_t){.tag = SYS_DEVICE_EV_SUSPENDED, .source = 10,
                                                 .channel = SYS_EVENT_ANY_CHANNEL});

  uint8_t ev_body[2 + sizeof(sys_event_t)] = {5, SYS_DEVICE_REMOTE_EVENT};
  const sys_event_t ev = {.key = {.tag = SYS_DEVICE_EV_SUSPENDED, .source = 5, .channel = 0}, .len = 0};
  memcpy(ev_body + 2, &ev, sizeof ev);
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_REMOTE, 1, ev_body, sizeof ev_body));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_repub.count);

  /* Incoming ERROR frame is reported wrapped in ERR_DEV_ID{10}. */
  uint8_t err_body[2 + ERR_RECORD_MAX] = {5, SYS_DEVICE_REMOTE_ERROR};
  err_h src = ERR_NEW(ERR_BAD_ARG);
  const uint32_t rlen = err_record(src, err_body + 2, ERR_RECORD_MAX);
  err_free(src);
  host_reports_clear();
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_REMOTE, 2, err_body, 2u + rlen));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_ID, err_tag(host_report(0)));
  host_reports_clear();

  /* Incoming frame for unknown remote id 77 sends REMOTE_OP_UNSUBSCRIBE. */
  ev_body[0] = 77;
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_REMOTE, 3, ev_body, sizeof ev_body));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_HEX8(REMOTE_OP_UNSUBSCRIBE, out_at(0)->data[CMD_HEAD + 1]);
  TEST_ASSERT_EQUAL_UINT8(77, out_at(0)->data[CMD_HEAD + 2]);

  host_events_stop(&s_repub);
}

void test_remote_calls_wireless_wired_and_down_mapping(void) {
  open_remote_peer(3, PEER, 0);
  mk_remote(10, PEER, 5, SYS_DEVICE_REMOTE_WIRELESS);
  mk_remote(11, PEER, 6, SYS_DEVICE_REMOTE_WIRED);
  mk_remote(12, PEER2, 1, SYS_DEVICE_REMOTE_WIRELESS);  // PEER2 has no session -> down
  host_idle();
  tprov_logged = 0;

  /* Call on offline board maps ERR_SESSION_NO_ROUTE -> ERR_DEV_REMOTE_DOWN. */
  const uint8_t arg = 1;
  TEST_ASSERT_ERR_ROOT(ERR_DEV_REMOTE_DOWN, sys_device_write(12, SYS_DEVICE_OP(0x1E, 0x01), &arg, 1));

  /* Wireless read goes through sys_watch_read -> ERR_WATCH_NO_VALUE + WATCH_OP_ADD. */
  uint8_t out[8];
  TEST_ASSERT_ERR_ROOT(ERR_WATCH_NO_VALUE, sys_device_read(10, SYS_DEVICE_OP(0x1E, 0x00), &arg, 1, out, sizeof out));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_WATCH, out_at(0)->data[2]);

  /* WIRED remote device on non-wired session reports ERR_REMOTE_NOT_WIRED once and falls back to wireless. */
  host_reports_clear();
  TEST_ASSERT_NULL(sys_device_write(11, SYS_DEVICE_OP(0x1E, 0x01), &arg, 1));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_REMOTE_NOT_WIRED, err_tag(host_report(0)));
  host_reports_clear();
  TEST_ASSERT_NULL(sys_device_write(11, SYS_DEVICE_OP(0x1E, 0x01), &arg, 1));
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());  // reported once until wired again
}

/* ---- no relay ---------------------------------------------------------------------------------------------------- */

#define TC_LEVEL  SYS_DEVICE_OP(0x1E, 0x00)
#define TC_CALL   SYS_DEVICE_OP(0x1E, 0x05)
#define TC_DIRECT SYS_DEVICE_OP(0x1E, 0x06)
/** @brief A module that runs a device command inside its own, as a stored action does. */
#define REPLAY_KEY 0x7Bu
/** @brief The remote device of these tests, on PEER2 (the third board), and its ID there. */
#define ALIAS  10u
#define BEHIND 5u

/** @brief A level's write: channel 0, value 9. */
static const uint8_t k_level[] = {0, 9, 0};
/** @brief A level's read: channel 0. */
static const uint8_t k_channel[] = {0};

/** @brief [dir][id][op][args], the body of a device command, into `out`; its bytes. */
static uint32_t device_body(uint8_t* out, cmd_dir_e dir, uint8_t id, uint16_t op, const void* args, uint32_t len) {
  const sys_device_router_hdr_t h = {.dir = dir, .id = id, .op = op};
  memcpy(out, &h, sizeof h);
  if (len > 0) {
    memcpy(out + sizeof h, args, len);
  }
  return sizeof h + len;
}

static err_h replay_router(CMD_F_PARAMS) {
  (void)ctx, (void)in;
  uint8_t f[1 + sizeof(sys_device_router_hdr_t) + sizeof k_level] = {MODULE_ID_SYS_DEVICE};
  const uint32_t n = device_body(f + 1, CMD_DIR_WRITE, ALIAS, TC_LEVEL, k_level, sizeof k_level);
  return router_route((cmd_in_t){f, 1 + n}, out);
}
ROUTER_MODULE_REGISTER(REPLAY_KEY, replay_router)

/** @brief `src` on `prov`'s line sends the command [key][body]: the error of its answer, NULL for an OK one. */
static err_h ask(uint8_t prov, uint8_t src, uint8_t key, const void* body, uint32_t len) {
  static uint16_t seq;
  seq++;
  tprov_logged = 0;
  peer_send(prov, frame(CMD_TYPE(CMD_REQUEST), src, key, seq, body, len));
  host_idle();
  for (uint32_t i = 0; i < tprov_logged && i < TPROV_LOG_MAX; i++) {
    const tprov_pkt_t* k = &tprov_log[i];
    cmd_hdr_t h;
    memcpy(&h, k->data, CMD_HEAD);
    if (k->id != prov || CMD_KIND_OF(h.type) != CMD_ANSWER || h.key != key || h.seq != seq) {
      continue;
    }
    if ((h.type & CMD_TYPE_STATUS) == 0u) {
      return NULL;
    }
    TEST_ASSERT_LESS_OR_EQUAL_UINT32_MESSAGE(sizeof k->data, k->len, "the log cut the answer");
    err_h chain = NULL;
    TEST_ASSERT_NULL(err_record_parse(k->data + CMD_HEAD, k->len - CMD_HEAD, &chain));
    TEST_ASSERT_NOT_NULL_MESSAGE(chain, "an ERROR answer without its error");
    return chain;
  }
  TEST_FAIL_MESSAGE("no answer");
  return NULL;
}

/** @brief `src` on `prov`'s line sends a device command. */
static err_h ask_device(uint8_t prov, uint8_t src, cmd_dir_e dir, uint8_t id, uint16_t op, const void* args,
                        uint32_t len) {
  uint8_t body[32];
  return ask(prov, src, MODULE_ID_SYS_DEVICE, body, device_body(body, dir, id, op, args, len));
}

/** @brief `src` on `prov`'s line adds watch 1 of a device read. */
static err_h ask_watch(uint8_t prov, uint8_t src, uint8_t id, uint16_t op, const void* args, uint32_t len) {
  const sys_watch_head_t head = {.id = 1, .trigger = SYS_WATCH_PERIODIC, .period = 1};
  uint8_t body[48] = {CMD_DIR_WRITE, WATCH_OP_ADD};
  memcpy(body + 2, &head, sizeof head);
  uint8_t* read = body + 2 + sizeof head;
  read[0] = MODULE_ID_SYS_DEVICE;
  const uint32_t n = device_body(read + 1, CMD_DIR_READ, id, op, args, len);
  return ask(prov, src, MODULE_ID_WATCH, body, 2 + sizeof head + 1 + n);
}

/** @brief Asserts `e` refuses the way over this board to ALIAS's own, and frees it. */
static void assert_relay(err_h e) {
  const err_h n = err_find(e, ERR_REMOTE_RELAY);
  TEST_ASSERT_NOT_NULL_MESSAGE(n, "not refused");
  TEST_ASSERT_EQUAL_UINT8(ALIAS, ERR_DATA(n, ERR_REMOTE_RELAY)->id);
  TEST_ASSERT_EQUAL_UINT8(PEER2, ERR_DATA(n, ERR_REMOTE_RELAY)->board);
  err_free(e);
}

/** @brief PEER on provider 3, PEER2 on 4 with this board's remote device ALIAS on it, a client on 5. */
static void open_three(void) {
  open_remote_peer(3, PEER, 0);
  open_remote_peer(4, PEER2, 0);
  open_remote_peer(5, CLIENT, 0);
  mk_remote(ALIAS, PEER2, BEHIND, SYS_DEVICE_REMOTE_WIRELESS);
  host_idle();
}

void test_a_board_s_command_to_a_remote_device_is_refused(void) {
  open_three();

  assert_relay(ask_device(3, PEER, CMD_DIR_WRITE, ALIAS, TC_LEVEL, k_level, sizeof k_level));
  TEST_ASSERT_EQUAL_UINT32(0, outs_on(4));
  assert_relay(ask_device(3, PEER, CMD_DIR_READ, ALIAS, TC_LEVEL, k_channel, sizeof k_channel));
  TEST_ASSERT_EQUAL_UINT32(0, outs_on(4));
  assert_relay(ask_device(3, PEER, CMD_DIR_READ, ALIAS, TC_DIRECT, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(0, outs_on(4));
  assert_relay(ask_device(3, PEER, CMD_DIR_WRITE, ALIAS, CONTRACT_SYS_DEVICE_OP_RESET, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(0, outs_on(4));
}

void test_a_board_s_command_the_registry_answers_is_not_refused(void) {
  open_three();

  TEST_ASSERT_NULL(ask_device(3, PEER, CMD_DIR_READ, ALIAS, CONTRACT_SYS_DEVICE_OP_INFO, NULL, 0));
  TEST_ASSERT_NULL(ask_device(3, PEER, CMD_DIR_READ, ALIAS, CONTRACT_SYS_DEVICE_OP_OPS, NULL, 0));
  TEST_ASSERT_NULL(ask_device(3, PEER, CMD_DIR_WRITE, ALIAS, CONTRACT_SYS_DEVICE_OP_SUSPEND, NULL, 0));
  TEST_ASSERT_NULL(ask_device(3, PEER, CMD_DIR_WRITE, ALIAS, CONTRACT_SYS_DEVICE_OP_RESUME, NULL, 0));
  TEST_ASSERT_NULL(ask_device(3, PEER, CMD_DIR_WRITE, ALIAS, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0));
}

void test_a_client_s_command_to_a_remote_device_goes_to_its_board(void) {
  open_three();

  TEST_ASSERT_NULL(ask_device(5, CLIENT, CMD_DIR_WRITE, ALIAS, TC_LEVEL, k_level, sizeof k_level));

  TEST_ASSERT_EQUAL_UINT32(1, outs_on(4));
}

void test_a_board_s_command_may_set_off_this_board_s_use_of_a_remote_device(void) {
  open_three();
  mk_tdev(1);
  host_idle();

  /* A device of this board that calls its remote device. */
  const uint8_t call[] = {ALIAS, CMD_DIR_WRITE, TC_LEVEL & 0xFFu, TC_LEVEL >> 8, sizeof k_level, 0, 9, 0};
  TEST_ASSERT_NULL(ask_device(3, PEER, CMD_DIR_WRITE, 1, TC_CALL, call, sizeof call));
  TEST_ASSERT_EQUAL_UINT32(1, outs_on(4));

  /* A command of another module that runs one to the remote device: a stored action. */
  const uint8_t run[] = {CMD_DIR_WRITE};
  TEST_ASSERT_NULL(ask(3, PEER, REPLAY_KEY, run, sizeof run));
  TEST_ASSERT_EQUAL_UINT32(1, outs_on(4));
}

void test_a_board_can_not_watch_a_remote_device(void) {
  open_three();
  mk_tdev(1);
  host_idle();

  assert_relay(ask_watch(3, PEER, ALIAS, TC_LEVEL, k_channel, sizeof k_channel));

  TEST_ASSERT_NULL(ask_watch(3, PEER, 1, TC_LEVEL, k_channel, sizeof k_channel));
  TEST_ASSERT_NULL(ask_watch(3, PEER, ALIAS, CONTRACT_SYS_DEVICE_OP_INFO, NULL, 0));
  TEST_ASSERT_NULL(ask_watch(5, CLIENT, ALIAS, TC_LEVEL, k_channel, sizeof k_channel));
}

void test_a_remote_device_can_not_be_subscribed_to(void) {
  open_three();
  const uint8_t alias[] = {CMD_DIR_WRITE, REMOTE_OP_SUBSCRIBE, ALIAS};
  const uint8_t own[] = {CMD_DIR_WRITE, REMOTE_OP_SUBSCRIBE, 1};

  assert_relay(ask(3, PEER, MODULE_ID_REMOTE, alias, sizeof alias));
  TEST_ASSERT_NULL(ask(3, PEER, MODULE_ID_REMOTE, own, sizeof own));
}

/** @brief Queues the subscribed device's errors until the module's queue has lost some, before its task runs. */
static void overfill(uint8_t id, uint32_t frames) {
  err_h e = ERR_WRAP(ERR_NEW(ERR_BAD_ARG), ERR_DEV_ID, .id = id);
  for (uint32_t i = 0; i < frames; i++) {
    sys_device_remote_on_error(e, NULL);
  }
  err_free(e);
}

void test_frames_the_full_queue_lost_are_reported_once_with_their_count(void) {
  const uint32_t frames = CONFIG_SYS_DEVICE_REMOTE_QUEUE_SIZE / 8u;  // an item takes 8 bytes of header alone
  open_remote_peer(3, PEER, 0);
  mk_tdev(1);
  TEST_ASSERT_NULL(sys_device_remote_subscribe(1, PEER));
  host_idle();
  host_reports_clear();
  tprov_logged = 0;

  overfill(1, frames);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());  // who queues reports nothing
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_REMOTE_QUEUE_FULL, err_tag(host_report(0)));
  TEST_ASSERT_GREATER_THAN_UINT32(0, tprov_logged);
  TEST_ASSERT_EQUAL_UINT32(frames - tprov_logged, HOST_REPORT_DATA(0, ERR_REMOTE_QUEUE_FULL)->dropped);

  host_reports_clear();
  overfill(1, 1);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());  // room again: nothing more to tell
}

void test_frames_from_a_board_the_full_queue_lost_are_reported(void) {
  const uint32_t frames = CONFIG_SYS_DEVICE_REMOTE_QUEUE_SIZE / 8u;
  open_remote_peer(3, PEER, 0);
  mk_remote(ALIAS, PEER, BEHIND, SYS_DEVICE_REMOTE_WIRELESS);
  host_idle();
  host_reports_clear();
  static host_events_t s_repub;
  host_events_listen(&s_repub, (sys_event_key_t){.tag = SYS_DEVICE_EV_SUSPENDED, .source = ALIAS,
                                                 .channel = SYS_EVENT_ANY_CHANNEL});
  uint8_t body[2 + sizeof(sys_event_t)] = {BEHIND, SYS_DEVICE_REMOTE_EVENT};
  const sys_event_t ev = {.key = {.tag = SYS_DEVICE_EV_SUSPENDED, .source = BEHIND}};
  memcpy(body + 2, &ev, sizeof ev);

  for (uint32_t i = 0; i < frames; i++) {
    peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_REMOTE, (uint8_t)(i + 1u), body, sizeof body));
  }
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_REMOTE_QUEUE_FULL, err_tag(host_report(0)));
  TEST_ASSERT_GREATER_THAN_UINT32(0, s_repub.count);
  TEST_ASSERT_EQUAL_UINT32(frames - s_repub.count, HOST_REPORT_DATA(0, ERR_REMOTE_QUEUE_FULL)->dropped);
  host_events_stop(&s_repub);
}

void test_nothing_of_a_remote_device_goes_to_a_subscriber(void) {
  open_remote_peer(3, PEER, 0);
  TEST_ASSERT_NULL(sys_device_remote_subscribe(ALIAS, PEER));  // before the device is there
  mk_remote(ALIAS, PEER2, BEHIND, SYS_DEVICE_REMOTE_WIRELESS);
  host_idle();
  tprov_logged = 0;

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SYS_DEVICE_EV_SUSPENDED, ALIAS, 0));
  err_h e = ERR_WRAP(ERR_NEW(ERR_BAD_ARG), ERR_DEV_ID, .id = ALIAS);
  sys_device_remote_on_error(e, NULL);
  err_free(e);
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(0, outs_on(3));
}
