/**
 * @file test_event_stream.c
 * @brief Host tests of sys_event_stream (sys_event_stream.c and router/sys_event_stream_router.c): outgoing notify and
 *        followed events, RUN_FIRST priority, follow/unfollow/table limits and session-end cleanup, incoming event
 *        relay without local publish, and router FOLLOW/UNFOLLOW ops.
 */
#include <string.h>

#include "cmd.h"
#include "data_matrix.h"
#include "err_record.h"
#include "kconfig/sys_event_stream.h"
#include "module_id.h"
#include "router.h"
#include "router_queue.h"
#include "sys_event.h"
#include "sys_event_stream.h"
#include "sys_event_stream_router.h"
#include "sys_session_events.h"

#include "host_freertos.h"
#include "host_err.h"
#include "host_events.h"
#include "host_packet.h"
#include "host_test.h"

/* A test module with non-notify (EDGE, DATA) and notify (FAULT) events. */
MODULE_ID_DECLARE(MODULE_ID_EVSTEST, 0x3A)
#define EVSTEST_EVENTS(X, P)                          \
  X(P, EDGE,  0x01, 0,                { int32_t v; }) \
  X(P, FAULT, 0x02, SYS_EVENT_NOTIFY, { uint16_t c; }) \
  X(P, DATA,  0x03, 0,                { uint8_t b[4]; })
SYS_EVENTS_DECLARE(EVSTEST, MODULE_ID_EVSTEST, SYS)

#define APP   0x80u
#define APP2  0x81u
#define MOD_EV DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_SYS_EVENT)

typedef struct {
  data_matrix_port_t port;
  uint32_t calls;
  data_matrix_port_id_t from;
  cmd_send_flag_e flags;
  uint32_t len;
  uint8_t data[CMD_FRAME_MAX];
} sink_t;

static void sink_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                    cmd_in_t body) {
  uint8_t data[HOST_PACKET_MAX];
  const uint32_t len = host_packet_join(data, head, body);
  sink_t* s = DATA_MATRIX_OWNER(self, sink_t, port);
  s->calls++;
  s->from = from;
  s->flags = flags;
  s->len = len;
  memcpy(s->data, data, len < sizeof s->data ? len : sizeof s->data);
}

static sink_t s_a;
static sink_t s_b;
static sink_t s_req;

static sys_event_key_t key(uint32_t tag, uint16_t source, uint16_t channel) {
  return (sys_event_key_t){.tag = tag, .source = source, .channel = channel};
}

static void pub_edge(uint16_t source, uint16_t channel, int32_t v) {
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(EVSTEST_EV_EDGE, source, channel, .v = v));
  host_idle();
}

static void link_all(void) {
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){MOD_EV, s_a.port.id}));
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){MOD_EV, s_b.port.id}));
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){s_a.port.id, MOD_EV}));
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){s_b.port.id, MOD_EV}));
}

static void unlink_all(void) {
  err_free(data_matrix_disconnect(&(data_matrix_link_t){MOD_EV, s_a.port.id}));
  err_free(data_matrix_disconnect(&(data_matrix_link_t){MOD_EV, s_b.port.id}));
  err_free(data_matrix_disconnect(&(data_matrix_link_t){s_a.port.id, MOD_EV}));
  err_free(data_matrix_disconnect(&(data_matrix_link_t){s_b.port.id, MOD_EV}));
}

void setUp(void) {
  s_a = (sink_t){.port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, 7), .in = sink_in}};
  s_b = (sink_t){.port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, 8), .in = sink_in}};
  s_req = (sink_t){.port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, 9), .in = sink_in}};
  TEST_ASSERT_NULL(data_matrix_register(&s_a.port));
  TEST_ASSERT_NULL(data_matrix_register(&s_b.port));
  TEST_ASSERT_NULL(data_matrix_register(&s_req.port));
  link_all();
}

void tearDown(void) {
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, APP, 0));
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, APP2, 0));
  host_idle();
  unlink_all();
  err_free(data_matrix_unregister(&s_req.port));
  err_free(data_matrix_unregister(&s_b.port));
  err_free(data_matrix_unregister(&s_a.port));
}

/* ---- outgoing events --------------------------------------------------------------------------------------------- */

void test_notify_event_goes_out_urgent_and_unfollowed_does_not(void) {
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(EVSTEST_EV_FAULT, 11, 22, .c = 0x1234));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);
  TEST_ASSERT_EQUAL_UINT32(1, s_b.calls);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT | CMD_SEND_URGENT, s_a.flags);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_PUSH) | ROUTER_FLAG_URGENT, s_a.data[0]);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_SYS_EVENT, s_a.data[2]);
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + sizeof(sys_event_t) + sizeof(uint16_t), s_a.len);
  sys_event_t ev;
  memcpy(&ev, s_a.data + CMD_HEAD, sizeof ev);
  TEST_ASSERT_EQUAL_HEX32(EVSTEST_EV_FAULT, ev.key.tag);
  TEST_ASSERT_EQUAL_UINT16(11, ev.key.source);
  TEST_ASSERT_EQUAL_UINT16(22, ev.key.channel);
  TEST_ASSERT_EQUAL_UINT16(sizeof(uint16_t), ev.len);
  uint16_t c = 0;
  memcpy(&c, s_a.data + CMD_HEAD + sizeof ev, sizeof c);
  TEST_ASSERT_EQUAL_HEX16(0x1234, c);

  pub_edge(2, 5, 7);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);
}

void test_notify_event_that_is_also_followed_is_sent_once(void) {
  const sys_event_key_t k = key(EVSTEST_EV_FAULT, SYS_EVENT_ANY_SOURCE, SYS_EVENT_ANY_CHANNEL);
  TEST_ASSERT_NULL(sys_event_stream_follow(APP, &k));

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(EVSTEST_EV_FAULT, 3, 4, .c = 9));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);
}

static uint32_t s_seen_before_listener;

static err_h probe_listener(const sys_event_t* ev, void* ctx) {
  (void)ev, (void)ctx;
  s_seen_before_listener = s_a.calls;
  return NULL;
}

void test_stream_listener_runs_before_other_inline_listeners(void) {
  uint16_t h = 0;
  s_seen_before_listener = 0;
  const sys_event_key_t k = key(EVSTEST_EV_FAULT, SYS_EVENT_ANY_SOURCE, SYS_EVENT_ANY_CHANNEL);
  TEST_ASSERT_NULL(sys_event_subscribe(k, probe_listener, NULL, SYS_EVENT_RUN_INLINE, &h));

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(EVSTEST_EV_FAULT, 1, 0, .c = 1));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_seen_before_listener);
  TEST_ASSERT_NULL(sys_event_unsubscribe(h));
}

/* ---- follow, unfollow, limits, session gone ---------------------------------------------------------------------- */

void test_follow_refuses_owner_zero(void) {
  const sys_event_key_t k = key(EVSTEST_EV_EDGE, 1, 1);
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_event_stream_follow(0, &k));
  pub_edge(1, 1, 42);
  TEST_ASSERT_EQUAL_UINT32(0, s_a.calls);
}

void test_follow_sends_matching_events_and_unfollow_stops_them(void) {
  const sys_event_key_t pin5 = key(EVT_TAG(MODULE_ID_EVSTEST, SYS_EVENT_ANY_CODE), 2, 5);
  TEST_ASSERT_NULL(sys_event_stream_follow(APP, &pin5));

  pub_edge(2, 5, 123);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + sizeof(sys_event_t) + sizeof(int32_t), s_a.len);
  int32_t v = 0;
  memcpy(&v, s_a.data + CMD_HEAD + sizeof(sys_event_t), sizeof v);
  TEST_ASSERT_EQUAL_INT32(123, v);

  pub_edge(2, 6, 124);  // different channel
  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);

  sys_event_stream_unfollow(APP, &pin5);
  pub_edge(2, 5, 125);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);
}

void test_same_key_requires_exact_tag_source_and_channel(void) {
  const sys_event_key_t base = key(EVSTEST_EV_EDGE, 2, 5);
  const sys_event_key_t diff_tag = key(EVSTEST_EV_DATA, 2, 5);
  const sys_event_key_t diff_src = key(EVSTEST_EV_EDGE, 3, 5);
  const sys_event_key_t diff_ch = key(EVSTEST_EV_EDGE, 2, 6);
  const sys_event_key_t any = key(SYS_EVENT_ANY_TAG, SYS_EVENT_ANY_SOURCE, SYS_EVENT_ANY_CHANNEL);

  TEST_ASSERT_NULL(sys_event_stream_follow(APP, &base));
  TEST_ASSERT_NULL(sys_event_stream_follow(APP, &diff_tag));
  TEST_ASSERT_NULL(sys_event_stream_follow(APP, &diff_src));
  TEST_ASSERT_NULL(sys_event_stream_follow(APP, &diff_ch));

  /* Unfollowing with a different field or wildcard leaves base active. */
  sys_event_stream_unfollow(APP, &any);
  sys_event_stream_unfollow(APP, &diff_tag);
  sys_event_stream_unfollow(APP, &diff_src);
  sys_event_stream_unfollow(APP, &diff_ch);
  sys_event_stream_unfollow(APP2, &base);  // different owner

  pub_edge(2, 5, 1);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);
  pub_edge(3, 5, 2);
  pub_edge(2, 6, 3);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);
}

void test_table_limit_idempotent_refollow_and_slot_reuse(void) {
  for (uint16_t i = 0; i < CONFIG_SYS_EVENT_STREAM_FOLLOW_MAX; i++) {
    const sys_event_key_t k = key(EVSTEST_EV_EDGE, 1, i);
    TEST_ASSERT_NULL(sys_event_stream_follow(APP, &k));
  }

  /* Refollowing an already followed key succeeds even when full. */
  const sys_event_key_t first = key(EVSTEST_EV_EDGE, 1, 0);
  TEST_ASSERT_NULL(sys_event_stream_follow(APP, &first));

  /* A new key or another owner on the same key is refused with ERR_FULL. */
  const sys_event_key_t extra = key(EVSTEST_EV_EDGE, 1, CONFIG_SYS_EVENT_STREAM_FOLLOW_MAX);
  err_h e = sys_event_stream_follow(APP, &extra);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(CONFIG_SYS_EVENT_STREAM_FOLLOW_MAX, ERR_DATA(e, ERR_FULL)->max);
  err_free(e);
  TEST_ASSERT_ERR_ROOT(ERR_FULL, sys_event_stream_follow(APP2, &first));

  /* Unfollowing frees a slot; another owner can now follow the same key. */
  sys_event_stream_unfollow(APP, &first);
  TEST_ASSERT_NULL(sys_event_stream_follow(APP2, &first));
  pub_edge(1, 0, 99);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);
}

void test_session_gone_drops_only_that_owner_s_keys(void) {
  const sys_event_key_t k1 = key(EVSTEST_EV_EDGE, 4, 1);
  const sys_event_key_t k2 = key(EVSTEST_EV_EDGE, 4, 2);
  TEST_ASSERT_NULL(sys_event_stream_follow(APP, &k1));
  TEST_ASSERT_NULL(sys_event_stream_follow(APP, &k2));
  TEST_ASSERT_NULL(sys_event_stream_follow(APP2, &k2));

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, APP, 0));
  host_idle();

  pub_edge(4, 1, 1);  // only APP followed k1 -> dropped
  TEST_ASSERT_EQUAL_UINT32(0, s_a.calls);
  pub_edge(4, 2, 2);  // APP2 still follows k2
  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_GONE, APP2, 0));
  host_idle();
  pub_edge(4, 2, 3);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);
}

/* ---- incoming relay ---------------------------------------------------------------------------------------------- */

static host_events_t s_local;

void test_incoming_event_relays_to_other_ports_without_local_publish(void) {
  host_events_listen(&s_local, SYS_EVENT_FILTER(SYS_EVENT_ANY_TAG));

  uint8_t pkt[CMD_HEAD + sizeof(sys_event_t) + 3];
  memset(pkt, 0, sizeof pkt);
  pkt[0] = CMD_TYPE(CMD_PUSH) | ROUTER_FLAG_URGENT;
  pkt[1] = 0x22;
  pkt[2] = MODULE_ID_SYS_EVENT;
  const sys_event_t ev = {.key = key(EVSTEST_EV_EDGE, 9, 4), .len = 3};
  memcpy(pkt + CMD_HEAD, &ev, sizeof ev);
  pkt[CMD_HEAD + sizeof ev + 0] = 0xAA;
  pkt[CMD_HEAD + sizeof ev + 1] = 0xBB;
  pkt[CMD_HEAD + sizeof ev + 2] = 0xCC;

  data_matrix_send(&s_a.port, CMD_SEND_URGENT, (cmd_in_t){pkt, sizeof pkt}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_UINT32(0, s_a.calls);  // not echoed back to sender
  TEST_ASSERT_EQUAL_UINT32(1, s_b.calls);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_URGENT, s_b.flags);
  TEST_ASSERT_EQUAL_UINT32(sizeof pkt, s_b.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(pkt, s_b.data, sizeof pkt);
  TEST_ASSERT_EQUAL_UINT32(0, s_local.count);  // never published locally

  /* Zero-length payload event also relays cleanly. */
  const sys_event_t empty = {.key = key(EVSTEST_EV_FAULT, 9, 4), .len = 0};
  memcpy(pkt + CMD_HEAD, &empty, sizeof empty);
  data_matrix_send(&s_a.port, 0, (cmd_in_t){pkt, CMD_HEAD + sizeof empty}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_UINT32(2, s_b.calls);
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + sizeof empty, s_b.len);

  host_events_stop(&s_local);
}

void test_incoming_malformed_lengths_are_dropped(void) {
  uint8_t pkt[CMD_HEAD + sizeof(sys_event_t) + 4];
  memset(pkt, 0, sizeof pkt);
  const sys_event_t ev = {.key = key(EVSTEST_EV_EDGE, 1, 1), .len = 2};
  memcpy(pkt + CMD_HEAD, &ev, sizeof ev);

  /* Shorter than header + event struct. */
  data_matrix_send(&s_a.port, 0, (cmd_in_t){pkt, CMD_HEAD + sizeof ev - 1u}, (cmd_in_t){0});
  /* Too short for declared payload length (len=2, gave 1). */
  data_matrix_send(&s_a.port, 0, (cmd_in_t){pkt, CMD_HEAD + sizeof ev + 1u}, (cmd_in_t){0});
  /* Too long for declared payload length (len=2, gave 3). */
  data_matrix_send(&s_a.port, 0, (cmd_in_t){pkt, CMD_HEAD + sizeof ev + 3u}, (cmd_in_t){0});

  TEST_ASSERT_EQUAL_UINT32(0, s_b.calls);
}

/* ---- router ops -------------------------------------------------------------------------------------------------- */

static void send_router_req(uint8_t src, cmd_dir_e dir, uint8_t op, const sys_event_key_t* k, uint16_t seq) {
  uint8_t f[CMD_HEAD + 2u + sizeof *k];
  const cmd_hdr_t h = {.type = CMD_TYPE(CMD_REQUEST), .src = src, .key = MODULE_ID_SYS_EVENT, .seq = seq};
  memcpy(f, &h, CMD_HEAD);
  f[CMD_HEAD] = dir;
  f[CMD_HEAD + 1] = op;
  memcpy(f + CMD_HEAD + 2, k, sizeof *k);
  s_req.calls = 0;
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_req.port, ROUTER_PORT, 0, (cmd_in_t){f, sizeof f}, (cmd_in_t){0}));
  host_idle();
}

void test_router_refuses_without_origin(void) {
  const sys_event_key_t k = key(EVSTEST_EV_EDGE, 1, 1);
  uint8_t f[3 + sizeof k] = {MODULE_ID_SYS_EVENT, CMD_DIR_WRITE, EVENT_STREAM_OP_FOLLOW};
  memcpy(f + 3, &k, sizeof k);
  uint8_t ans[64];
  cmd_out_t out = {.data = ans, .cap = sizeof ans};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, router_route((cmd_in_t){f, sizeof f}, &out));

  f[2] = EVENT_STREAM_OP_UNFOLLOW;
  out.len = 0;
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, router_route((cmd_in_t){f, sizeof f}, &out));
}

void test_router_refuses_a_follow_of_the_board_itself(void) {
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){ROUTER_PORT, s_req.port.id}));
  const sys_event_key_t k = key(EVSTEST_EV_EDGE, 7, 3);

  send_router_req(CMD_SRC_SELF, CMD_DIR_WRITE, EVENT_STREAM_OP_FOLLOW, &k, 1);
  pub_edge(7, 3, 55);

  TEST_ASSERT_EQUAL_UINT32(1, s_req.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_req.data[CMD_HEAD]);
  TEST_ASSERT_EQUAL_UINT32(0, s_a.calls); /* no session of the board would ever end and drop it */
  TEST_ASSERT_NULL(data_matrix_disconnect(&(data_matrix_link_t){ROUTER_PORT, s_req.port.id}));
}

void test_router_follow_and_unfollow_through_queue(void) {
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){ROUTER_PORT, s_req.port.id}));
  const sys_event_key_t k = key(EVSTEST_EV_EDGE, 7, 3);

  send_router_req(APP, CMD_DIR_WRITE, EVENT_STREAM_OP_FOLLOW, &k, 1);
  TEST_ASSERT_EQUAL_UINT32(1, s_req.calls);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_ANSWER), s_req.data[0]);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, s_req.data[CMD_HEAD]);

  pub_edge(7, 3, 55);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.calls);

  /* Another peer unfollowing does not remove APP's filter. */
  send_router_req(APP2, CMD_DIR_WRITE, EVENT_STREAM_OP_UNFOLLOW, &k, 2);
  TEST_ASSERT_EQUAL_UINT32(1, s_req.calls);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_ANSWER), s_req.data[0]);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, s_req.data[CMD_HEAD]);
  pub_edge(7, 3, 56);
  TEST_ASSERT_EQUAL_UINT32(2, s_a.calls);

  /* APP unfollowing stops it. */
  send_router_req(APP, CMD_DIR_WRITE, EVENT_STREAM_OP_UNFOLLOW, &k, 3);
  TEST_ASSERT_EQUAL_UINT32(1, s_req.calls);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_ANSWER), s_req.data[0]);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, s_req.data[CMD_HEAD]);
  pub_edge(7, 3, 57);
  TEST_ASSERT_EQUAL_UINT32(2, s_a.calls);

  /* Read direction is refused. */
  send_router_req(APP, CMD_DIR_READ, EVENT_STREAM_OP_FOLLOW, &k, 4);
  TEST_ASSERT_EQUAL_UINT32(1, s_req.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_req.data[CMD_HEAD]);

  TEST_ASSERT_NULL(data_matrix_disconnect(&(data_matrix_link_t){ROUTER_PORT, s_req.port.id}));
}
