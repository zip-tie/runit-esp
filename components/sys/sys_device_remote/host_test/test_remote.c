/**
 * @file test_remote.c
 * @brief Host tests of sys_device_remote (sys_device_remote.c, router/sys_device_remote_router.c) with real
 *        sys_device, sys_session, sys_watch and router_queue: subscriptions and router ops, outgoing device events,
 *        sweeps and error frames, incoming remote events/errors/unsubscribe, and remote calls (wireless, wired,
 *        direct, down mapping).
 */
#include "host_err.h"
#include "../../sys_session/host_test/sesstest.h"

#include "err_record.h"
#include "kconfig/sys_device_remote.h"
#include "router.h"
#include "sys_device.h"
#include "sys_device_driver.h"
#include "sys_device_events.h"
#include "sys_device_remote.h"
#include "sys_device_remote_errors.h"
#include "sys_device_remote_router.h"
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

static void mk_remote(uint8_t id, uint8_t board, uint8_t remote_id, uint8_t flags) {
  uint8_t f[5];
  const uint16_t t = TDEV_TYPE_ID;
  memcpy(f, &t, 2);
  f[2] = board;
  f[3] = remote_id;
  f[4] = flags;
  TEST_ASSERT_NULL(sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, f, sizeof f));
}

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
  s_reported = 0;
  sess_teardown();
}

void test_subscribe_validation_handoff_limit_and_router(void) {
  open_remote_peer(3, PEER, 0);
  open_remote_peer(4, PEER2, 0);

  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_device_remote_subscribe(1, CMD_SRC_SELF));
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_device_remote_subscribe(1, CMD_SRC_NONE));
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_device_remote_subscribe(1, CMD_SRC_ALL));
  TEST_ASSERT_ERR_ROOT(ERR_SESSION_NO_ROUTE, sys_device_remote_subscribe(1, CLIENT));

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
  TEST_ASSERT_ERR_ROOT(ERR_REMOTE_SUBS_FULL, sys_device_remote_subscribe(99, PEER));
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

static uint32_t s_repub_calls;
static uint16_t s_repub_src;

static err_h on_repub(const sys_event_t* ev, void* ctx) {
  (void)ctx;
  s_repub_calls++;
  s_repub_src = ev->key.source;
  return NULL;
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
  uint16_t h = 0;
  s_repub_calls = 0;
  s_repub_src = 0;
  const sys_event_key_t flt = {.tag = SYS_DEVICE_EV_SUSPENDED, .source = 10, .channel = SYS_EVENT_ANY_CHANNEL};
  TEST_ASSERT_NULL(sys_event_subscribe(flt, on_repub, NULL, SYS_EVENT_RUN_INLINE, &h));

  uint8_t ev_body[2 + sizeof(sys_event_t)] = {5, SYS_DEVICE_REMOTE_EVENT};
  const sys_event_t ev = {.key = {.tag = SYS_DEVICE_EV_SUSPENDED, .source = 5, .channel = 0}, .len = 0};
  memcpy(ev_body + 2, &ev, sizeof ev);
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_REMOTE, 1, ev_body, sizeof ev_body));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_repub_calls);
  TEST_ASSERT_EQUAL_UINT16(10, s_repub_src);

  /* Incoming ERROR frame is reported wrapped in ERR_DEV_ID{10}. */
  uint8_t err_body[2 + ERR_RECORD_MAX] = {5, SYS_DEVICE_REMOTE_ERROR};
  err_h src = ERR_NEW(ERR_BAD_ARG);
  const uint32_t rlen = err_record(src, err_body + 2, ERR_RECORD_MAX);
  err_free(src);
  s_reported = 0;
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_REMOTE, 2, err_body, 2u + rlen));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_reported);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_ID, s_report_tags[0]);
  s_reported = 0;

  /* Incoming frame for unknown remote id 77 sends REMOTE_OP_UNSUBSCRIBE. */
  ev_body[0] = 77;
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_REMOTE, 3, ev_body, sizeof ev_body));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);
  TEST_ASSERT_EQUAL_HEX8(REMOTE_OP_UNSUBSCRIBE, out_at(0)->data[CMD_HEAD + 1]);
  TEST_ASSERT_EQUAL_UINT8(77, out_at(0)->data[CMD_HEAD + 2]);

  TEST_ASSERT_NULL(sys_event_unsubscribe(h));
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
  s_reported = 0;
  TEST_ASSERT_NULL(sys_device_write(11, SYS_DEVICE_OP(0x1E, 0x01), &arg, 1));
  TEST_ASSERT_EQUAL_UINT32(1, s_reported);
  TEST_ASSERT_EQUAL_HEX32(ERR_REMOTE_NOT_WIRED, s_report_tags[0]);
  s_reported = 0;
  TEST_ASSERT_NULL(sys_device_write(11, SYS_DEVICE_OP(0x1E, 0x01), &arg, 1));
  TEST_ASSERT_EQUAL_UINT32(0, s_reported);  // reported once until wired again
}
