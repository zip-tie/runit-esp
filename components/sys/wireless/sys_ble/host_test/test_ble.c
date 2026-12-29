/**
 * @file test_ble.c
 * @brief Host tests of sys_ble (sys_ble.c, router/sys_ble_router.c): staged GATT table and locking, frames
 *        dropped on the way in, hooks and peer writes, TX framing/fragmentation and ENOMEM retry, who is the client,
 *        and MODULE_ID_BLE router ops.
 */
#include <string.h>

#include "fake_ble_stack.h"
#include "fake_nimble.h"
#include "host/ble_hs.h"
#include "kconfig/sys_ble.h"
#include "router.h"
#include "sys_ble.h"
#include "sys_ble_internal.h"
#include "sys_ble_router.h"

#include "host_err.h"
#include "host_reports.h"
#include "host_test.h"

static bool s_started;

static void ensure_started(void) {
  if (!s_started) {
    TEST_ASSERT_NULL(sys_ble_service_create(0x1800, true));
    TEST_ASSERT_NULL(sys_ble_char_create(0x1800, 0x2A00,
                                         SYS_BLE_CHR_WRITE | SYS_BLE_CHR_NOTIFY | SYS_BLE_CHR_FRAMED,
                                         SYS_BLE_TX_BYTES(2), "cmd"));
    TEST_ASSERT_NULL(sys_ble_service_lock(0x1800));
    TEST_ASSERT_NULL(sys_ble_start(0x1800));
    host_idle();
    s_started = true;
  }
}

typedef struct {
  int up_calls;
  int down_calls;
  int rx_calls;
  uint32_t last_len;
  uint8_t last_data[64];
} hook_spy_t;

static void on_rx(void* ctx, const uint8_t* data, uint32_t len) {
  hook_spy_t* s = ctx;
  if (data == NULL) {
    if (len != 0) {
      s->up_calls++;
    } else {
      s->down_calls++;
    }
    return;
  }
  s->rx_calls++;
  s->last_len = len;
  if (len <= sizeof s->last_data) {
    memcpy(s->last_data, data, len);
  }
}

static ble_char_t* find_live_char(uint16_t uuid) {
  for (ble_svc_t* s = g_ble.services; s != NULL; s = s->next) {
    for (ble_char_t* c = s->chars; c != NULL; c = c->next) {
      if (!s->removing && !c->removing && c->uuid == uuid) {
        return c;
      }
    }
  }
  return NULL;
}

void setUp(void) {
  ensure_started();
  sys_ble_on_disconnect(g_ble.conn);
  host_idle();
  fake_ble_reset();
}

void tearDown(void) {
  sys_ble_on_disconnect(g_ble.conn);
  host_idle();
}

void test_gatt_registry_locking_apply_and_router_list(void) {
  /* Locked service refuses changes and removal; duplicate UUIDs are refused. */
  TEST_ASSERT_ERR_IS(ERR_BLE_UUID_TAKEN, sys_ble_service_create(0x1800, true));
  TEST_ASSERT_ERR_IS(ERR_BLE_SVC_LOCKED, sys_ble_service_remove(0x1800));
  TEST_ASSERT_ERR_IS(ERR_BLE_SVC_LOCKED, sys_ble_char_create(0x1800, 0x2A01, SYS_BLE_CHR_WRITE, 0, NULL));
  TEST_ASSERT_ERR_IS(ERR_BLE_SVC_LOCKED, sys_ble_char_remove(0x2A00));
  TEST_ASSERT_ERR_IS(ERR_BLE_NOT_FOUND, sys_ble_service_remove(0x1999));

  /* Dynamic service + characteristic validation, apply, router LIST, and removal. */
  TEST_ASSERT_NULL(sys_ble_service_create(0x1900, true));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG,
                     sys_ble_char_create(0x1900, 0x2B00, SYS_BLE_CHR_WRITE, 128, NULL));  // tx without notify
  TEST_ASSERT_ERR_IS(ERR_BLE_NOT_FOUND, sys_ble_char_create(0x1999, 0x2B00, SYS_BLE_CHR_WRITE, 0, NULL));
  TEST_ASSERT_NULL(sys_ble_char_create(0x1900, 0x2B00, SYS_BLE_CHR_WRITE | SYS_BLE_CHR_NOTIFY, 128, "data"));
  TEST_ASSERT_ERR_IS(ERR_BLE_UUID_TAKEN, sys_ble_char_create(0x1900, 0x2B00, SYS_BLE_CHR_WRITE, 0, NULL));

  sys_ble_apply();
  host_idle();
  TEST_ASSERT_EQUAL_INT(1, g_fble.add_calls);

  uint8_t buf[256];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  const uint8_t list_req[] = {MODULE_ID_BLE, CMD_DIR_READ, BLE_OP_LIST};
  TEST_ASSERT_NULL(router_route((cmd_in_t){list_req, sizeof list_req}, &out));
  TEST_ASSERT_GREATER_THAN_UINT32(0, out.len);

  TEST_ASSERT_NULL(sys_ble_char_remove(0x2B00));
  TEST_ASSERT_NULL(sys_ble_service_remove(0x1900));
  sys_ble_apply();
  host_idle();
  TEST_ASSERT_EQUAL_INT(1, g_fble.delete_calls);
}

void test_frame_dropped_on_the_way_in_is_reported_with_its_characteristic(void) {
  static ble_rx_t rx;
  sys_ble_rx_init(&rx);
  host_reports_start();

  const uint8_t first[] = {LINK_PACKET_FIRST, 'A', 'B'};
  const uint8_t third[] = {LINK_PACKET_LAST | 2u, 'E'};
  TEST_ASSERT_EQUAL_UINT32(0, sys_ble_rx_packet(&rx, 0x2A00, first, sizeof first));
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
  TEST_ASSERT_EQUAL_UINT32(0, sys_ble_rx_packet(&rx, 0x2A00, third, sizeof third));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX16(0x2A00, HOST_REPORT_DATA(0, ERR_BLE_FRAG)->uuid);
  TEST_ASSERT_EQUAL_HEX8(third[0], HOST_REPORT_DATA(0, ERR_BLE_FRAG)->hdr);
  TEST_ASSERT_EQUAL_UINT8(1, HOST_REPORT_DATA(0, ERR_BLE_FRAG)->want);

  uint8_t full[1 + CMD_FRAME_MAX] = {LINK_PACKET_FIRST};
  const uint8_t more[] = {LINK_PACKET_LAST | 1u, 'Z'};
  TEST_ASSERT_EQUAL_UINT32(0, sys_ble_rx_packet(&rx, 0x2A01, full, sizeof full));
  TEST_ASSERT_EQUAL_UINT32(0, sys_ble_rx_packet(&rx, 0x2A01, more, sizeof more));
  TEST_ASSERT_EQUAL_UINT32(2, host_reports_count());
  TEST_ASSERT_EQUAL_HEX16(0x2A01, HOST_REPORT_DATA(1, ERR_BLE_TOO_LONG)->uuid);
  TEST_ASSERT_EQUAL_UINT16(CMD_FRAME_MAX + 1u, HOST_REPORT_DATA(1, ERR_BLE_TOO_LONG)->len);
  TEST_ASSERT_EQUAL_UINT16(CMD_FRAME_MAX, HOST_REPORT_DATA(1, ERR_BLE_TOO_LONG)->max);

  full[0] = LINK_PACKET_FIRST | LINK_PACKET_LAST;
  TEST_ASSERT_EQUAL_UINT32(CMD_FRAME_MAX, sys_ble_rx_packet(&rx, 0x2A00, full, sizeof full));
  TEST_ASSERT_EQUAL_UINT32(2, host_reports_count());
  host_reports_stop();
}

void test_disconnect_drops_a_half_joined_frame(void) {
  hook_spy_t spy = {0};
  TEST_ASSERT_NULL(sys_ble_hook(0x2A00, on_rx, &spy, NULL));
  const uint8_t first[] = {LINK_PACKET_FIRST, 'A'};
  const uint8_t last[] = {LINK_PACKET_LAST | 1u, 'B'};
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 23));
  TEST_ASSERT_EQUAL_INT(0, sys_ble_on_write(0x2A00, first, sizeof first));

  sys_ble_on_disconnect(g_ble.conn);
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 23));
  TEST_ASSERT_EQUAL_INT(0, sys_ble_on_write(0x2A00, last, sizeof last));
  TEST_ASSERT_EQUAL_INT(0, spy.rx_calls);

  TEST_ASSERT_EQUAL_INT(0, sys_ble_on_write(0x2A00, first, sizeof first));
  TEST_ASSERT_EQUAL_INT(0, sys_ble_on_write(0x2A00, last, sizeof last));
  TEST_ASSERT_EQUAL_INT(1, spy.rx_calls);
  TEST_ASSERT_EQUAL_MEMORY("AB", spy.last_data, 2);
  TEST_ASSERT_NULL(sys_ble_hook(0x2A00, NULL, &spy, NULL));
}

void test_hooks_rx_tx_fragmentation_and_router(void) {
  hook_spy_t spy = {0};
  int other_ctx = 0;
  bool framed = false;

  TEST_ASSERT_NULL(sys_ble_hook(0x2A00, on_rx, &spy, &framed));
  TEST_ASSERT_TRUE(framed);
  TEST_ASSERT_EQUAL_INT(0, spy.up_calls);
  TEST_ASSERT_ERR_IS(ERR_BLE_HOOK, sys_ble_hook(0x2A00, on_rx, &other_ctx, NULL));
  TEST_ASSERT_ERR_IS(ERR_BLE_NOT_FOUND, sys_ble_hook(0x2FFF, on_rx, &spy, NULL));

  /* Connect -> hook hears UP; status reflects connected + MTU. */
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 23));
  TEST_ASSERT_EQUAL_INT(1, spy.up_calls);
  sys_ble_on_mtu(27);

  uint8_t buf[64];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  const uint8_t st_req[] = {MODULE_ID_BLE, CMD_DIR_READ, BLE_OP_STATUS};
  TEST_ASSERT_NULL(router_route((cmd_in_t){st_req, sizeof st_req}, &out));
  sys_ble_status_t st;
  memcpy(&st, buf, sizeof st);
  TEST_ASSERT_EQUAL_UINT8(1, st.connected);
  TEST_ASSERT_EQUAL_UINT16(27, st.mtu);

  /* Peer writes a framed packet -> delivered to hook. */
  ble_char_t* ch = find_live_char(0x2A00);
  TEST_ASSERT_NOT_NULL(ch);
  const uint8_t pkt[] = {LINK_PACKET_FIRST | LINK_PACKET_LAST, 0xDE, 0xAD};
  TEST_ASSERT_EQUAL_INT(0, sys_ble_on_write(0x2A00, pkt, sizeof pkt));
  TEST_ASSERT_EQUAL_INT(1, spy.rx_calls);
  TEST_ASSERT_EQUAL_UINT32(2, spy.last_len);
  TEST_ASSERT_EQUAL_HEX8(0xDE, spy.last_data[0]);

  /* Subscribe and send a 30-byte frame over MTU=27 (23 payload bytes/pkt -> 2 packets); exercise ENOMEM retry. */
  sys_ble_on_subscribe(ch->val_handle, true);
  uint8_t payload[30];
  for (int i = 0; i < 30; i++) {
    payload[i] = (uint8_t)(i + 1);
  }
  g_fble.notify_nomem_once = 1;
  TEST_ASSERT_NULL(sys_ble_send(0x2A00, (cmd_in_t){payload, sizeof payload}, (cmd_in_t){0}, 0, 100));
  host_ms(20u);
  TEST_ASSERT_EQUAL_INT(2, g_fble.notify_calls);
  TEST_ASSERT_EQUAL_HEX8(LINK_PACKET_FIRST | 0u, g_fble.notify_pkts[0][0]);
  TEST_ASSERT_EQUAL_HEX8(LINK_PACKET_LAST | 1u, g_fble.notify_pkts[1][0]);

  /* Router SCAN starts NimBLE's scan; SCAN_RESULTS: it runs, no board found yet. */
  sys_ble_central_on_sync(0, 0x1800);
  const uint8_t scan_req[] = {MODULE_ID_BLE, CMD_DIR_WRITE, BLE_OP_SCAN, 0xE8, 0x03};  // 1000 ms
  TEST_ASSERT_NULL(router_route((cmd_in_t){scan_req, sizeof scan_req}, &out));
  TEST_ASSERT_EQUAL_INT(1, g_peer.scan_calls);
  TEST_ASSERT_EQUAL_INT32(1000, g_peer.scan_ms);
  const uint8_t scan_rd[] = {MODULE_ID_BLE, CMD_DIR_READ, BLE_OP_SCAN_RESULTS};
  out.len = 0;
  TEST_ASSERT_NULL(router_route((cmd_in_t){scan_rd, sizeof scan_rd}, &out));
  TEST_ASSERT_EQUAL_UINT32(2, out.len);
  TEST_ASSERT_EQUAL_UINT8(1, buf[0]);
  TEST_ASSERT_EQUAL_UINT8(0, buf[1]);

  sys_ble_on_disconnect(1);
  TEST_ASSERT_EQUAL_INT(1, spy.down_calls);

  TEST_ASSERT_NULL(sys_ble_hook(0x2A00, NULL, &spy, NULL));
}

/* ---- who is the client -------------------------------------------------------------------------------------------- */

void test_a_central_that_only_looks_around_stays_and_the_board_stays_visible(void) {
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 23));
  sys_ble_on_subscribe(8, true);  // NimBLE's own Service Changed: a PC's Bluetooth takes it for no app
  host_ms(60000u);
  TEST_ASSERT_TRUE(sys_ble_is_conn(1));
  TEST_ASSERT_EQUAL_INT(0, g_fble.terminate_calls);
  TEST_ASSERT_EQUAL_INT(0, g_fble.hide_calls);
}

void test_a_new_central_takes_the_place_of_one_that_only_looks_around(void) {
  hook_spy_t spy = {0};
  TEST_ASSERT_NULL(sys_ble_hook(0x2A00, on_rx, &spy, NULL));
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 23));
  TEST_ASSERT_TRUE(sys_ble_on_connect(2, 100));
  TEST_ASSERT_EQUAL_INT(1, g_fble.terminate_calls);
  TEST_ASSERT_EQUAL_UINT16(1, g_fble.terminated);
  TEST_ASSERT_EQUAL_INT(2, spy.up_calls);
  TEST_ASSERT_EQUAL_INT(1, spy.down_calls);

  sys_ble_on_disconnect(1);  // NimBLE tells of the first one's end only now
  TEST_ASSERT_TRUE(sys_ble_is_conn(2));
  TEST_ASSERT_EQUAL_INT(1, spy.down_calls);
  TEST_ASSERT_NULL(sys_ble_hook(0x2A00, NULL, &spy, NULL));
}

/** @brief Connection 1 is the client: the board hid once, and a second central is refused. */
static void check_client(void) {
  TEST_ASSERT_EQUAL_INT(1, g_fble.hide_calls);
  TEST_ASSERT_FALSE(sys_ble_on_connect(2, 23));
  TEST_ASSERT_TRUE(sys_ble_is_conn(1));
  sys_ble_on_disconnect(2);
  TEST_ASSERT_TRUE(sys_ble_is_conn(1));
  TEST_ASSERT_EQUAL_INT(0, g_fble.terminate_calls);
}

void test_a_central_that_writes_is_the_client(void) {
  hook_spy_t spy = {0};
  TEST_ASSERT_NULL(sys_ble_hook(0x2A00, on_rx, &spy, NULL));
  const uint8_t pkt[] = {LINK_PACKET_FIRST | LINK_PACKET_LAST, 'A'};
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 23));
  TEST_ASSERT_EQUAL_INT(0, sys_ble_on_write(0x2A00, pkt, sizeof pkt));
  TEST_ASSERT_EQUAL_INT(0, sys_ble_on_write(0x2A00, pkt, sizeof pkt));
  check_client();
  TEST_ASSERT_NULL(sys_ble_hook(0x2A00, NULL, &spy, NULL));
}

void test_a_central_that_subscribes_is_the_client(void) {
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 23));
  find_live_char(0x2A00)->val_handle = 40;
  sys_ble_on_subscribe(40, true);
  check_client();
}
