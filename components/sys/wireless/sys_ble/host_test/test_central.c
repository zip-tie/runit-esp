/**
 * @file test_central.c
 * @brief The outgoing link to another board (sys_ble.md, Central): connect, discovery and subscription, reconnect,
 *        frames both ways, what is queued when the link goes, a link opened before the last one has ended, and the scan
 *        beside it. The peer is fake_nimble.h's.
 */
#include <string.h>

#include "fake_ble_stack.h"
#include "fake_nimble.h"
#include "host/ble_hs.h"
#include "kconfig/sys_ble.h"
#include "sys_ble.h"
#include "sys_ble_internal.h"

#include "host_err.h"
#include "host_reports.h"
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
  return sys_ble_central_open(1, k_addr, SVC, SESSION, SYS_BLE_TX_BYTES(4), on_rx, &s_heard);
}

void setUp(void) {
  start_once();
  fake_ble_reset();
  fake_peer_reset(SVC, SESSION, TELEM);
  memset(&s_heard, 0, sizeof s_heard);
}

void tearDown(void) {
  sys_ble_central_close(&s_heard);
  if (g_peer.attempt) {
    fake_peer_connect_failed();
  }
  if (g_peer.scan) {
    fake_scan_complete();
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

/** @brief For g_peer.on_connect: what another task does while the BLE task starts an attempt. */
static void close_link(void) {
  sys_ble_central_close(&s_heard);
}

static void scan_now(void) {
  TEST_ASSERT_NULL(sys_ble_scan_start(1000));
}

static err_h send(uint8_t first, uint32_t len, cmd_send_flag_e flags, uint32_t wait_ms) {
  uint8_t bytes[600] = {first};
  return sys_ble_central_send((cmd_in_t){bytes, len}, (cmd_in_t){0}, flags, wait_ms);
}

/* ---- the link --------------------------------------------------------------------------------------------------- */

void test_open_connects_and_subscribes_the_session_only(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  TEST_ASSERT_EQUAL_INT(1, g_peer.connect_calls);
  TEST_ASSERT_EQUAL_UINT8(1, g_peer.target.type);
  TEST_ASSERT_EQUAL_MEMORY(k_addr, g_peer.target.val, 6);

  fake_peer_connected(CONN);

  TEST_ASSERT_EQUAL_INT(1, g_peer.subscribe_calls);  // the peer's telemetry is for an app
  TEST_ASSERT_EQUAL_UINT16(PEER_SESSION_CCCD, g_peer.subscribed[0]);
  TEST_ASSERT_EQUAL_INT(1, s_heard.up);
}

void test_link_keeps_the_shortest_interval_whatever_the_peer_asks_for(void) {
  link_up();
  TEST_ASSERT_EQUAL_UINT16(6, g_peer.params.itvl_min);
  TEST_ASSERT_EQUAL_UINT16(6, g_peer.params.itvl_max);

  const struct ble_gap_upd_params wish = {.itvl_min = 12, .itvl_max = 12, .supervision_timeout = 200};
  struct ble_gap_upd_params given = wish;
  struct ble_gap_event e = {.type = BLE_GAP_EVENT_CONN_UPDATE_REQ,
                            .conn_update_req = {.peer_params = &wish, .self_params = &given}};
  TEST_ASSERT_EQUAL_INT(BLE_ERR_CONN_PARMS, g_peer.gap(&e, g_peer.gap_arg));
  e = (struct ble_gap_event){.type = BLE_GAP_EVENT_L2CAP_UPDATE_REQ, .conn_update_req = {.peer_params = &wish}};
  TEST_ASSERT_EQUAL_INT(BLE_ERR_CONN_PARMS, g_peer.gap(&e, g_peer.gap_arg));
}

void test_link_takes_the_shortest_interval_there_is_room_for(void) {
  g_peer.itvl_free = 8;

  link_up();

  TEST_ASSERT_EQUAL_INT(2, g_peer.no_room_calls);
  TEST_ASSERT_EQUAL_UINT16(8, g_peer.params.itvl_min);
  TEST_ASSERT_EQUAL_UINT16(8, g_peer.params.itvl_max);

  g_peer.itvl_free = 0;  // the app left: the next connection is as fast as can be again
  fake_peer_disconnected();
  host_ms(CONFIG_SYS_BLE_RECONNECT_MS + 10u);

  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls);
  TEST_ASSERT_EQUAL_UINT16(6, g_peer.params.itvl_max);
}

void test_link_with_no_room_at_any_interval_is_tried_again_later(void) {
  g_peer.itvl_free = 25;
  TEST_ASSERT_NULL(open_link());
  host_idle();
  TEST_ASSERT_EQUAL_INT(19, g_peer.no_room_calls);  // 7.5 to 30 ms
  TEST_ASSERT_EQUAL_INT(0, g_peer.connect_calls);

  g_peer.itvl_free = 0;
  host_ms(CONFIG_SYS_BLE_RECONNECT_MS + 10u);

  TEST_ASSERT_EQUAL_INT(1, g_peer.connect_calls);
}

void test_peer_without_the_service_is_let_go(void) {
  g_peer.svc = 0x1234;
  TEST_ASSERT_NULL(open_link());
  host_idle();

  fake_peer_connected(CONN);

  TEST_ASSERT_EQUAL_INT(1, g_peer.terminate_calls);
  TEST_ASSERT_EQUAL_INT(0, s_heard.up);
}

void test_failed_connect_is_tried_again_later(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  fake_peer_connect_failed();

  host_ms(CONFIG_SYS_BLE_RECONNECT_MS - 10u);
  TEST_ASSERT_EQUAL_INT(1, g_peer.connect_calls);
  host_ms(20);

  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls);
}

void test_connection_lost_before_it_is_told_of_is_tried_again_later(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  fake_peer_lost_untold();

  host_ms(CONFIG_SYS_BLE_RECONNECT_MS - 10u);
  TEST_ASSERT_EQUAL_INT(1, g_peer.connect_calls);
  host_ms(20);
  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls);
  fake_peer_connected(CONN);

  TEST_ASSERT_EQUAL_INT(1, s_heard.up);
  TEST_ASSERT_EQUAL_INT(0, s_heard.down);
}

void test_lost_link_is_told_and_made_again(void) {
  link_up();

  fake_peer_disconnected();
  host_ms(CONFIG_SYS_BLE_RECONNECT_MS + 10u);

  TEST_ASSERT_EQUAL_INT(1, s_heard.down);
  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls);
}

void test_second_open_is_refused_and_keeps_nothing(void) {
  TEST_ASSERT_NULL(open_link());

  TEST_ASSERT_NO_LEAK(TEST_ASSERT_ERR_IS(ERR_BLE_HOOK, open_link()));
}

void test_open_without_memory_leaves_the_link_free(void) {
  host_heap_fail_after(0);
  TEST_ASSERT_ERR_IS(ERR_BLE_UUID, open_link()); /* ERR_NO_MEM in the characteristic's context */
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

/* ---- a link opened before the last one has ended ------------------------------------------------------------------ */

void test_attempt_of_a_closed_link_does_not_connect_the_next_one(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  sys_ble_central_close(&s_heard);
  TEST_ASSERT_EQUAL_INT(1, g_peer.cancel_calls);
  TEST_ASSERT_NULL(open_link());
  host_idle();
  TEST_ASSERT_EQUAL_INT(1, g_peer.connect_calls); /* NimBLE is still at the first one */

  fake_peer_connected(CONN); /* it was faster than the cancel */
  TEST_ASSERT_EQUAL_INT(1, g_peer.terminate_calls);
  TEST_ASSERT_EQUAL_INT(0, s_heard.up);

  host_idle();
  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls);
  fake_peer_connected(CONN + 1);
  TEST_ASSERT_EQUAL_INT(1, s_heard.up);
}

void test_end_of_a_closed_link_does_not_end_the_next_one(void) {
  link_up();
  void* const first = g_peer.gap_arg;
  sys_ble_central_close(&s_heard);
  TEST_ASSERT_NULL(open_link());
  host_idle();
  fake_peer_connected(CONN + 1);
  TEST_ASSERT_EQUAL_INT(2, s_heard.up);

  fake_peer_disconnected_of(first);

  TEST_ASSERT_EQUAL_INT(0, s_heard.down);
  TEST_ASSERT_NULL(send('a', 4, 0, 0));
  host_idle();
  TEST_ASSERT_EQUAL_INT(1, g_peer.write_calls);
}

void test_untold_connection_of_a_closed_link_lets_the_next_one_connect(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  sys_ble_central_close(&s_heard);
  TEST_ASSERT_NULL(open_link());

  fake_peer_lost_untold();
  host_idle();

  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls);
}

void test_end_of_a_closed_link_does_not_end_the_next_ones_attempt(void) {
  link_up();
  void* const first = g_peer.gap_arg;
  sys_ble_central_close(&s_heard);
  TEST_ASSERT_NULL(open_link());
  host_idle();

  fake_peer_disconnected_of(first);
  host_ms(2 * CONFIG_SYS_BLE_RECONNECT_MS);

  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls); /* the attempt is still on: no other one */
}

void test_link_closed_while_its_attempt_starts_is_not_connected(void) {
  TEST_ASSERT_NULL(open_link());
  g_peer.on_connect = close_link;

  host_idle();

  TEST_ASSERT_EQUAL_INT(1, g_peer.connect_calls);
  TEST_ASSERT_EQUAL_INT(1, g_peer.cancel_calls);
}

/* ---- the scan ---------------------------------------------------------------------------------------------------- */

/** @brief Whether SCAN_RESULTS says that a scan is on. */
static bool scanning(void) {
  uint8_t bytes[64];
  cmd_out_t out = {.data = bytes, .cap = sizeof bytes};
  TEST_ASSERT_NULL(sys_ble_scan_read(&out));
  return bytes[0] != 0;
}

void test_scan_during_a_connect_attempt_starts_when_the_attempt_has_ended(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();

  TEST_ASSERT_NULL(sys_ble_scan_start(1000));

  TEST_ASSERT_EQUAL_INT(1, g_peer.cancel_calls);
  TEST_ASSERT_EQUAL_INT(0, g_peer.scan_calls);
  TEST_ASSERT_TRUE(scanning()); /* the app waits for it */
  fake_peer_cancelled();
  TEST_ASSERT_EQUAL_INT(1, g_peer.scan_calls);
  TEST_ASSERT_EQUAL_INT32(1000, g_peer.scan_ms);
}

void test_link_is_tried_again_when_the_scan_ends_and_not_before(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  TEST_ASSERT_NULL(sys_ble_scan_start(5000));
  fake_peer_cancelled();
  host_ms(3000);
  TEST_ASSERT_EQUAL_INT(1, g_peer.connect_calls);

  fake_scan_complete();
  host_idle();

  TEST_ASSERT_FALSE(scanning());
  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls);
}

void test_scan_starts_too_when_the_attempt_connects_before_the_cancel(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  TEST_ASSERT_NULL(sys_ble_scan_start(1000));

  fake_peer_connected(CONN);

  TEST_ASSERT_EQUAL_INT(1, s_heard.up);
  TEST_ASSERT_EQUAL_INT(1, g_peer.scan_calls);
}

void test_scan_starts_too_when_the_peer_goes_before_its_connection_is_told_of(void) {
  TEST_ASSERT_NULL(open_link());
  host_idle();
  TEST_ASSERT_NULL(sys_ble_scan_start(1000));

  fake_peer_lost_untold();

  TEST_ASSERT_EQUAL_INT(1, g_peer.scan_calls);
}

void test_scan_asked_for_while_an_attempt_starts_ends_the_attempt(void) {
  TEST_ASSERT_NULL(open_link());
  g_peer.on_connect = scan_now;

  host_idle();

  TEST_ASSERT_EQUAL_INT(1, g_peer.cancel_calls);
  fake_peer_cancelled();
  TEST_ASSERT_EQUAL_INT(1, g_peer.scan_calls);
}

void test_refused_scan_is_returned_and_one_that_waited_is_reported(void) {
  host_reports_start();
  g_peer.scan_rc = BLE_HS_ENOMEM;
  TEST_ASSERT_ERR_IS(ERR_BLE_STACK, sys_ble_scan_start(1000));
  TEST_ASSERT_FALSE(scanning());

  TEST_ASSERT_NULL(open_link());
  host_idle();
  TEST_ASSERT_NULL(sys_ble_scan_start(1000));
  fake_peer_cancelled();

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_INT(BLE_HS_ENOMEM, HOST_REPORT_DATA(0, ERR_BLE_STACK)->rc);
  TEST_ASSERT_FALSE(scanning());
  host_idle();
  TEST_ASSERT_EQUAL_INT(2, g_peer.connect_calls);
  host_reports_stop();
}

/* ---- out -------------------------------------------------------------------------------------------------------- */

void test_frame_goes_as_writes_with_the_packet_header(void) {
  uint8_t bytes[30];
  for (uint32_t i = 0; i < sizeof bytes; i++) {
    bytes[i] = (uint8_t)i;
  }
  link_up(); /* MTU 23: 19 bytes in a packet */

  TEST_ASSERT_NULL(sys_ble_central_send((cmd_in_t){bytes, sizeof bytes}, (cmd_in_t){0}, 0, 0));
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

  host_ms(CONFIG_SYS_BLE_RECONNECT_MS + 10u);
  fake_peer_connected(CONN);
  host_idle();
  TEST_ASSERT_EQUAL_INT(0, g_peer.write_calls);
}

void test_packet_goes_again_when_nimble_has_no_buffer(void) {
  link_up();
  g_peer.write_nomem = 2;
  TEST_ASSERT_NULL(send('a', 4, 0, 0));

  host_ms(7); /* again every 5 ms */
  TEST_ASSERT_EQUAL_INT(0, g_peer.write_calls);
  host_ms(5);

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

void test_longest_frame_at_the_largest_mtu_goes_in_packets_a_board_takes(void) {
  g_peer.mtu = 527; /* what two boards agree on: room for 524 bytes; a value has at most 512 */
  link_up();

  TEST_ASSERT_NULL(send('L', 512, 0, 0));
  host_idle();

  TEST_ASSERT_EQUAL_INT(2, g_peer.write_calls);
  TEST_ASSERT_EQUAL_UINT32(512, g_peer.lens[0]);
  TEST_ASSERT_EQUAL_HEX8(0x40, g_peer.pkts[0][0]); /* first, packet 0 */
  TEST_ASSERT_EQUAL_UINT32(2, g_peer.lens[1]);
  TEST_ASSERT_EQUAL_HEX8(0x81, g_peer.pkts[1][0]); /* last, packet 1 */
}

/* ---- in --------------------------------------------------------------------------------------------------------- */

void test_longest_frame_of_another_board_is_joined(void) {
  link_up();
  uint8_t p0[512] = {LINK_PACKET_FIRST, 'L'};
  const uint8_t p1[] = {LINK_PACKET_LAST | 1u, 'E'};

  fake_peer_notifies(CONN, PEER_SESSION_VAL, p0, sizeof p0);
  fake_peer_notifies(CONN, PEER_SESSION_VAL, p1, sizeof p1);

  TEST_ASSERT_EQUAL_INT(1, s_heard.rx);
  TEST_ASSERT_EQUAL_UINT32(512, s_heard.len);
  TEST_ASSERT_EQUAL_UINT8('L', s_heard.data[0]);
}

void test_session_notifications_are_joined_and_telemetry_is_dropped(void) {
  link_up();
  const uint8_t p0[] = {LINK_PACKET_FIRST, 'A', 'B'};
  const uint8_t p1[] = {LINK_PACKET_LAST | 1u, 'C'};
  const uint8_t raw[] = {LINK_PACKET_FIRST | LINK_PACKET_LAST, 'T'};  // it would pass for a whole frame

  fake_peer_notifies(CONN, PEER_SESSION_VAL, p0, sizeof p0);
  TEST_ASSERT_EQUAL_INT(0, s_heard.rx);
  fake_peer_notifies(CONN, PEER_SESSION_VAL, p1, sizeof p1);
  TEST_ASSERT_EQUAL_INT(1, s_heard.rx);
  TEST_ASSERT_EQUAL_UINT32(3, s_heard.len);
  TEST_ASSERT_EQUAL_MEMORY("ABC", s_heard.data, 3);

  fake_peer_notifies(CONN, PEER_TELEM_VAL, raw, sizeof raw);
  TEST_ASSERT_EQUAL_INT(1, s_heard.rx);
}
