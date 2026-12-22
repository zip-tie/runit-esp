/**
 * @file test_central.c
 * @brief The outgoing link to another board (sys_ble.md, Central): connect, discovery and subscription, reconnect,
 *        frames both ways, and what is queued when the link goes. The peer is fake_nimble.h's.
 */
#include <string.h>

#include "fake_ble_stack.h"
#include "fake_nimble.h"
#include "host/ble_hs.h"
#include "sys_ble.h"
#include "sys_ble_internal.h"

#include "host_test.h"

#define SVC     0xFFE0
#define SESSION 0xFFE1
#define TELEM   0xFFE4
#define CONN    9

static const uint8_t k_addr[6] = {1, 2, 3, 4, 5, 6};

static struct {
  int up;
  int down;
  int rx;
  uint8_t data[64];
  uint32_t len;
} s_heard;

static void on_rx(void* ctx, const uint8_t* data, uint32_t len) {
  (void)ctx;
  if (data == NULL) {
    s_heard.up += len != 0 ? 1 : 0;
    s_heard.down += len == 0 ? 1 : 0;
    return;
  }
  s_heard.rx++;
  s_heard.len = len;
  memcpy(s_heard.data, data, len < sizeof s_heard.data ? len : sizeof s_heard.data);
}

static void start_once(void) {
  static bool started;
  if (!started) {
    started = true;
    TEST_ASSERT_NULL(sys_ble_start(SVC));
    sys_ble_central_on_sync(0, SVC);
  }
}

static err_h open_link(void) {
  return sys_ble_central_open(1, k_addr, SVC, SESSION, TELEM, SYS_BLE_TX_BYTES(4), on_rx, &s_heard);
}

void setUp(void) {
  start_once();
  fake_ble_reset();
  fake_peer_reset(SVC, SESSION, TELEM);
  memset(&s_heard, 0, sizeof s_heard);
}

void tearDown(void) {
  sys_ble_central_close(&s_heard);
  if (g_peer.gap != NULL) {
    fake_peer_disconnected();
  }
  host_idle();
}

/** @brief The link is open, connected and ready. */
static void link_up(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  fake_peer_connected(CONN);
  host_idle();
  TEST_ASSERT_EQUAL_INT(1, s_heard.up);
}

static err_h send(uint8_t first, uint32_t len, uint8_t flags, uint32_t wait_ms) {
  uint8_t bytes[600] = {first};
  return sys_ble_central_send((cmd_in_t){bytes, len}, flags, wait_ms);
}

static void assert_tag(uint32_t want, err_h e) {
  TEST_ASSERT_NOT_NULL_MESSAGE(e, "expected error");
  TEST_ASSERT_EQUAL_HEX32(want, err_tag(e));
  err_free(e);
}

/* ---- the link --------------------------------------------------------------------------------------------------- */

void test_open_connects_and_subscribes_the_session_then_the_telemetry(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  TEST_ASSERT_EQUAL_INT(1, g_peer.connect_calls);
  TEST_ASSERT_EQUAL_UINT8(1, g_peer.target.type);
  TEST_ASSERT_EQUAL_MEMORY(k_addr, g_peer.target.val, 6);

  fake_peer_connected(CONN);

  TEST_ASSERT_EQUAL_INT(2, g_peer.subscribe_calls);
  TEST_ASSERT_EQUAL_UINT16(PEER_SESSION_CCCD, g_peer.subscribed[0]);
  TEST_ASSERT_EQUAL_UINT16(PEER_TELEM_CCCD, g_peer.subscribed[1]);
  TEST_ASSERT_EQUAL_INT(1, s_heard.up);
}

void test_peer_without_the_service_is_let_go(void) {
  g_peer.svc = 0x1234;
  TEST_ASSERT_NULL(open_link());
  host_idle();

  fake_peer_connected(CONN);

  TEST_ASSERT_EQUAL_INT(1, g_peer.terminate_calls);
  TEST_ASSERT_EQUAL_INT(0, s_heard.up);
}

void test_failed_connect_is_tried_again_after_a_second(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  fake_peer_connect_failed();

  host_ms(990);
  TEST_ASSERT_EQUAL_INT(1, g_peer.connect_calls);
  host_ms(20);

  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls);
}

void test_lost_link_is_told_and_made_again(void) {
  link_up();

  fake_peer_disconnected();
  host_ms(1010);

  TEST_ASSERT_EQUAL_INT(1, s_heard.down);
  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls);
}

void test_second_open_is_refused_and_keeps_nothing(void) {
  TEST_ASSERT_NULL(open_link());

  TEST_ASSERT_NO_LEAK(assert_tag(ERR_BLE_HOOK, open_link()));
}

void test_open_without_memory_leaves_the_link_free(void) {
  host_heap_fail_after(0);
  assert_tag(ERR_BLE_UUID, open_link()); /* ERR_NO_MEM in the characteristic's context */
  host_heap_fail_after(-1);

  TEST_ASSERT_NULL(open_link());
}

void test_close_gives_the_queue_back_with_frames_in_it(void) {
  TEST_ASSERT_NO_LEAK({
    link_up();
    TEST_ASSERT_NULL(send('a', 100, 0, 0));
    sys_ble_central_close(&s_heard);
  });
  TEST_ASSERT_EQUAL_INT(1, g_peer.terminate_calls);
}

/* ---- out -------------------------------------------------------------------------------------------------------- */

void test_frame_goes_as_writes_with_the_fragment_header(void) {
  uint8_t bytes[30];
  for (uint32_t i = 0; i < sizeof bytes; i++) {
    bytes[i] = (uint8_t)i;
  }
  link_up(); /* MTU 23: 19 bytes in a packet */

  TEST_ASSERT_NULL(sys_ble_central_send((cmd_in_t){bytes, sizeof bytes}, 0, 0));
  host_idle();

  TEST_ASSERT_EQUAL_INT(2, g_peer.write_calls);
  TEST_ASSERT_EQUAL_UINT16(PEER_SESSION_VAL, g_peer.write_handle);
  TEST_ASSERT_EQUAL_UINT32(20, g_peer.lens[0]);
  TEST_ASSERT_EQUAL_HEX8(0x40, g_peer.pkts[0][0]); /* first, packet 0 */
  TEST_ASSERT_EQUAL_MEMORY(bytes, g_peer.pkts[0] + 1, 19);
  TEST_ASSERT_EQUAL_UINT32(12, g_peer.lens[1]);
  TEST_ASSERT_EQUAL_HEX8(0x81, g_peer.pkts[1][0]); /* last, packet 1 */
  TEST_ASSERT_EQUAL_MEMORY(bytes + 19, g_peer.pkts[1] + 1, 11);
}

void test_urgent_frame_goes_first(void) {
  link_up();
  TEST_ASSERT_NULL(send('a', 4, 0, 0));
  TEST_ASSERT_NULL(send('X', 4, CMD_SEND_URGENT, 0));

  host_idle();

  TEST_ASSERT_EQUAL_INT(2, g_peer.write_calls);
  TEST_ASSERT_EQUAL_UINT8('X', g_peer.pkts[0][1]);
  TEST_ASSERT_EQUAL_UINT8('a', g_peer.pkts[1][1]);
}

void test_send_names_the_peers_characteristic_when_full(void) {
  link_up();
  for (int i = 0; i < 4; i++) {
    TEST_ASSERT_NULL(send('f', 512, 0, 0));
  }

  err_h e = send('a', 512, CMD_SEND_NOWAIT, 100);

  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_BLE_TX_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_HEX16(SESSION, ERR_DATA(e, ERR_BLE_TX_FULL)->uuid);
  err_free(e);
}

void test_send_before_the_link_is_ready_drops_the_frame(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();

  TEST_ASSERT_NULL(send('a', 4, 0, 0));

  fake_peer_connected(CONN);
  host_idle();
  TEST_ASSERT_EQUAL_INT(0, g_peer.write_calls);
}

void test_lost_link_drops_what_is_queued(void) {
  link_up();
  TEST_ASSERT_NULL(send('a', 4, 0, 0));

  fake_peer_disconnected();

  host_ms(1010);
  fake_peer_connected(CONN);
  host_idle();
  TEST_ASSERT_EQUAL_INT(0, g_peer.write_calls);
}

void test_packet_goes_again_when_nimble_has_no_buffer(void) {
  link_up();
  g_peer.write_nomem = 2;
  TEST_ASSERT_NULL(send('a', 4, 0, 0));

  host_ms(15); /* again every 10 ms */
  TEST_ASSERT_EQUAL_INT(0, g_peer.write_calls);
  host_ms(10);

  TEST_ASSERT_EQUAL_INT(1, g_peer.write_calls);
}

void test_packet_without_a_buffer_is_given_up_when_the_link_goes(void) {
  link_up();
  g_peer.write_nomem = 1000;
  TEST_ASSERT_NULL(send('a', 4, 0, 0));
  host_ms(5);

  fake_peer_disconnected();
  host_ms(20);
  const int refused = g_peer.write_nomem;
  host_ms(100);

  TEST_ASSERT_EQUAL_INT(refused, g_peer.write_nomem);
}

/* ---- in --------------------------------------------------------------------------------------------------------- */

void test_session_notifications_are_joined_and_telemetry_passes_as_it_is(void) {
  link_up();
  const uint8_t p0[] = {SYS_BLE_FRAG_FIRST, 'A', 'B'};
  const uint8_t p1[] = {SYS_BLE_FRAG_LAST | 1u, 'C'};
  const uint8_t raw[] = {'T', 'U'};

  fake_peer_notifies(CONN, PEER_SESSION_VAL, p0, sizeof p0);
  TEST_ASSERT_EQUAL_INT(0, s_heard.rx);
  fake_peer_notifies(CONN, PEER_SESSION_VAL, p1, sizeof p1);
  TEST_ASSERT_EQUAL_INT(1, s_heard.rx);
  TEST_ASSERT_EQUAL_UINT32(3, s_heard.len);
  TEST_ASSERT_EQUAL_MEMORY("ABC", s_heard.data, 3);

  fake_peer_notifies(CONN, PEER_TELEM_VAL, raw, sizeof raw);
  TEST_ASSERT_EQUAL_INT(2, s_heard.rx);
  TEST_ASSERT_EQUAL_UINT32(2, s_heard.len);
  TEST_ASSERT_EQUAL_MEMORY("TU", s_heard.data, 2);
}
