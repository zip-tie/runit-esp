/**
 * @file test_ble.c
 * @brief Host tests of sys_ble (sys_ble.c, router/sys_ble_router.c): staged GATT table and locking, fragment
 *        reassembly, hooks and peer writes, TX framing/fragmentation and ENOMEM retry, mute-client timeout,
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

static void assert_tag(uint32_t want, err_h e) {
  TEST_ASSERT_NOT_NULL_MESSAGE(e, "expected error");
  TEST_ASSERT_EQUAL_HEX32(want, err_tag(e));
  err_free(e);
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
  sys_ble_on_disconnect();
  host_idle();
  fake_ble_reset();
}

void tearDown(void) {
  sys_ble_on_disconnect();
  host_idle();
}

void test_gatt_registry_locking_apply_and_router_list(void) {
  /* Locked service refuses changes and removal; duplicate UUIDs are refused. */
  assert_tag(ERR_BLE_UUID_TAKEN, sys_ble_service_create(0x1800, true));
  assert_tag(ERR_BLE_SVC_LOCKED, sys_ble_service_remove(0x1800));
  assert_tag(ERR_BLE_SVC_LOCKED, sys_ble_char_create(0x1800, 0x2A01, SYS_BLE_CHR_WRITE, 0, NULL));
  assert_tag(ERR_BLE_SVC_LOCKED, sys_ble_char_remove(0x2A00));
  assert_tag(ERR_BLE_NOT_FOUND, sys_ble_service_remove(0x1999));

  /* Dynamic service + characteristic validation, apply, router LIST, and removal. */
  TEST_ASSERT_NULL(sys_ble_service_create(0x1900, true));
  assert_tag(ERR_BAD_ARG, sys_ble_char_create(0x1900, 0x2B00, SYS_BLE_CHR_WRITE, 128, NULL));  // tx without notify
  assert_tag(ERR_BLE_NOT_FOUND, sys_ble_char_create(0x1999, 0x2B00, SYS_BLE_CHR_WRITE, 0, NULL));
  TEST_ASSERT_NULL(sys_ble_char_create(0x1900, 0x2B00, SYS_BLE_CHR_WRITE | SYS_BLE_CHR_NOTIFY, 128, "data"));
  assert_tag(ERR_BLE_UUID_TAKEN, sys_ble_char_create(0x1900, 0x2B00, SYS_BLE_CHR_WRITE, 0, NULL));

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

void test_frag_rx_reassembles_single_multi_and_recovers_from_errors(void) {
  ble_frag_t rx = {0};

  /* Single-packet frame (FIRST | LAST | 0). */
  const uint8_t one[] = {SYS_BLE_FRAG_FIRST | SYS_BLE_FRAG_LAST, 'H', 'i'};
  TEST_ASSERT_EQUAL_UINT32(2, sys_ble_frag_rx(&rx, 0x2A00, one, sizeof one));
  TEST_ASSERT_EQUAL_MEMORY("Hi", rx.buf, 2);

  /* Multi-packet frame across 3 packets. */
  const uint8_t p0[] = {SYS_BLE_FRAG_FIRST | 0u, 'A', 'B'};
  const uint8_t p1[] = {1u, 'C', 'D'};
  const uint8_t p2[] = {SYS_BLE_FRAG_LAST | 2u, 'E'};
  TEST_ASSERT_EQUAL_UINT32(0, sys_ble_frag_rx(&rx, 0x2A00, p0, sizeof p0));
  TEST_ASSERT_EQUAL_UINT32(0, sys_ble_frag_rx(&rx, 0x2A00, p1, sizeof p1));
  TEST_ASSERT_EQUAL_UINT32(5, sys_ble_frag_rx(&rx, 0x2A00, p2, sizeof p2));
  TEST_ASSERT_EQUAL_MEMORY("ABCDE", rx.buf, 5);

  /* Continuation without FIRST is ignored; bad counter aborts; next FIRST recovers. */
  TEST_ASSERT_EQUAL_UINT32(0, sys_ble_frag_rx(&rx, 0x2A00, p1, sizeof p1));
  TEST_ASSERT_EQUAL_UINT32(0, sys_ble_frag_rx(&rx, 0x2A00, p0, sizeof p0));
  const uint8_t bad_seq[] = {SYS_BLE_FRAG_LAST | 5u, 'Z'};
  TEST_ASSERT_EQUAL_UINT32(0, sys_ble_frag_rx(&rx, 0x2A00, bad_seq, sizeof bad_seq));
  TEST_ASSERT_EQUAL_UINT32(2, sys_ble_frag_rx(&rx, 0x2A00, one, sizeof one));
  TEST_ASSERT_EQUAL_MEMORY("Hi", rx.buf, 2);
}

void test_hooks_rx_tx_fragmentation_mute_timeout_and_router(void) {
  hook_spy_t spy = {0};
  int other_ctx = 0;
  bool framed = false;

  TEST_ASSERT_NULL(sys_ble_hook(0x2A00, on_rx, &spy, &framed));
  TEST_ASSERT_TRUE(framed);
  TEST_ASSERT_EQUAL_INT(0, spy.up_calls);
  assert_tag(ERR_BLE_HOOK, sys_ble_hook(0x2A00, on_rx, &other_ctx, NULL));
  assert_tag(ERR_BLE_NOT_FOUND, sys_ble_hook(0x2FFF, on_rx, &spy, NULL));

  /* Connect -> hook hears UP; status reflects connected + MTU. */
  sys_ble_on_connect(1, 23);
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

  /* Peer writes a framed packet -> delivered to hook and clears mute window. */
  ble_char_t* ch = find_live_char(0x2A00);
  TEST_ASSERT_NOT_NULL(ch);
  const uint8_t pkt[] = {SYS_BLE_FRAG_FIRST | SYS_BLE_FRAG_LAST, 0xDE, 0xAD};
  TEST_ASSERT_EQUAL_INT(0, sys_ble_on_write(ch, pkt, sizeof pkt));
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
  TEST_ASSERT_NULL(sys_ble_send(0x2A00, (cmd_in_t){payload, sizeof payload}, 0, 100));
  host_ms(20u);
  TEST_ASSERT_EQUAL_INT(2, g_fble.notify_calls);
  TEST_ASSERT_EQUAL_HEX8(SYS_BLE_FRAG_FIRST | 0u, g_fble.notify_pkts[0][0]);
  TEST_ASSERT_EQUAL_HEX8(SYS_BLE_FRAG_LAST | 1u, g_fble.notify_pkts[1][0]);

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

  /* Silent client that never writes gets terminated after CONFIG_SYS_BLE_FIRST_WRITE_MS. */
  sys_ble_on_disconnect();
  TEST_ASSERT_EQUAL_INT(1, spy.down_calls);
  sys_ble_on_connect(2, 23);
  host_ms(CONFIG_SYS_BLE_FIRST_WRITE_MS + 50u);
  TEST_ASSERT_EQUAL_INT(1, g_fble.terminate_calls);

  TEST_ASSERT_NULL(sys_ble_hook(0x2A00, NULL, &spy, NULL));
}
