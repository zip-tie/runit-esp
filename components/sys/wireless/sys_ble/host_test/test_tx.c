/**
 * @file test_tx.c
 * @brief The way out to the client (sys_ble.md, Send): the order of urgent items, what SPARE leaves free, waiting for
 *        room, items without a client, packets with and without the packet header, NimBLE's refusals, a busy
 *        client that holds up neither the table nor the central link, and links whose packets NimBLE has no buffers
 *        for.
 *
 * Every queue here holds four frames of 512 bytes: 2080 bytes, an item of n bytes taking n rounded up to 4, and 8 more.
 * Items wait in it until the client subscribes, so a test sees them all before the first one goes.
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

#define SVC    0x1800
#define FRAMED 0x2A00 /* a session's characteristic */
#define RAW    0x2A01 /* raw bytes, no packet header */
#define NO_OUT 0x2A02 /* written by the client only */

/** @brief An apply with a client connected is done by then. */
#define APPLIED_MS (CONFIG_SYS_BLE_APPLY_DELAY_MS + 50u)

/** @brief Every test makes its characteristics anew: the room in a queue depends on where its last item ended. */
void setUp(void) {
  static bool started;
  if (!started) {
    TEST_ASSERT_NULL(sys_ble_start(SVC));
    started = true;
  }
  fake_ble_reset();
  fake_peer_reset(0, 0, 0);
  const uint8_t both = SYS_BLE_CHR_WRITE | SYS_BLE_CHR_NOTIFY;
  TEST_ASSERT_NULL(sys_ble_service_create(SVC, true));
  TEST_ASSERT_NULL(sys_ble_char_create(SVC, FRAMED, both | SYS_BLE_CHR_FRAMED, SYS_BLE_TX_BYTES(4), NULL));
  TEST_ASSERT_NULL(sys_ble_char_create(SVC, RAW, both, SYS_BLE_TX_BYTES(4), NULL));
  TEST_ASSERT_NULL(sys_ble_char_create(SVC, NO_OUT, SYS_BLE_CHR_WRITE, 0, NULL));
  sys_ble_apply();
  host_idle();
  g_fble.add_calls = 0;
  host_reports_start();
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 100));
  host_idle();
}

void tearDown(void) {
  g_fble.on_notify = NULL;
  host_ms(5); /* a busy BLE task sleeps a tick between its rounds */
  sys_ble_on_disconnect(g_ble.conn);
  host_idle();
  TEST_ASSERT_NULL(sys_ble_service_remove(SVC));
  sys_ble_apply();
  host_idle();
  host_reports_stop();
}

static void subscribe(uint16_t uuid) {
  uint16_t handle = 0;
  for (const ble_svc_t* s = g_ble.services; s != NULL; s = s->next) {
    for (const ble_char_t* c = s->chars; c != NULL; c = c->next) {
      handle = !s->removing && c->uuid == uuid ? c->val_handle : handle;
    }
  }
  TEST_ASSERT_NOT_EQUAL_UINT16(0, handle);
  sys_ble_on_subscribe(handle, true);
  host_idle();
}

/** @brief Queues `len` bytes, the first of them `first`. */
static err_h send(uint16_t uuid, uint8_t first, uint32_t len, cmd_send_flag_e flags, uint32_t wait_ms) {
  uint8_t bytes[600] = {first};
  return sys_ble_send(uuid, (cmd_in_t){bytes, len}, (cmd_in_t){0}, flags, wait_ms);
}

static void fill(uint16_t uuid) {
  for (int i = 0; i < 4; i++) {
    TEST_ASSERT_NULL(send(uuid, 'f', 512, 0, 0));
  }
}

/* ---- the order -------------------------------------------------------------------------------------------------- */

void test_urgent_item_goes_first_on_a_framed_characteristic(void) {
  TEST_ASSERT_NULL(send(FRAMED, 'a', 4, 0, 0));
  TEST_ASSERT_NULL(send(FRAMED, 'b', 4, 0, 0));
  TEST_ASSERT_NULL(send(FRAMED, 'X', 4, CMD_SEND_URGENT, 0));

  subscribe(FRAMED);

  TEST_ASSERT_EQUAL_INT(3, g_fble.notify_calls);
  TEST_ASSERT_EQUAL_UINT8('X', g_fble.notify_pkts[0][1]); /* after the packet header */
  TEST_ASSERT_EQUAL_UINT8('a', g_fble.notify_pkts[1][1]);
  TEST_ASSERT_EQUAL_UINT8('b', g_fble.notify_pkts[2][1]);
}

void test_urgent_item_goes_in_turn_on_a_raw_characteristic(void) {
  TEST_ASSERT_NULL(send(RAW, 'a', 4, 0, 0));
  TEST_ASSERT_NULL(send(RAW, 'X', 4, CMD_SEND_URGENT, 0));

  subscribe(RAW);

  TEST_ASSERT_EQUAL_INT(2, g_fble.notify_calls);
  TEST_ASSERT_EQUAL_UINT8('a', g_fble.notify_pkts[0][0]);
  TEST_ASSERT_EQUAL_UINT8('X', g_fble.notify_pkts[1][0]);
}

void test_urgent_item_has_room_when_the_other_items_have_none(void) {
  fill(FRAMED);

  TEST_ASSERT_NULL(send(FRAMED, 'X', 512, CMD_SEND_URGENT | CMD_SEND_NOWAIT, 0));
}

/* ---- room ------------------------------------------------------------------------------------------------------- */

void test_spare_items_take_half_of_the_bytes_however_many_they_are(void) {
  for (int i = 0; i < 26; i++) { /* 26 * 40 = 1040, half of 2080 */
    TEST_ASSERT_NULL(send(FRAMED, 't', 32, CMD_SEND_SPARE | CMD_SEND_NOWAIT, 0));
  }

  TEST_ASSERT_ERR_IS(ERR_BLE_TX_FULL, send(FRAMED, 't', 32, CMD_SEND_SPARE | CMD_SEND_NOWAIT, 0));

  TEST_ASSERT_NULL(send(FRAMED, 'a', 512, 0, 0)); /* the answers have the other half */
  TEST_ASSERT_NULL(send(FRAMED, 'a', 512, 0, 0));
}

void test_send_fails_at_once_when_full_with_nowait_or_spare(void) {
  fill(FRAMED);
  const TickType_t start = xTaskGetTickCount();

  TEST_ASSERT_ERR_IS(ERR_BLE_TX_FULL, send(FRAMED, 'a', 4, CMD_SEND_NOWAIT, 100));
  TEST_ASSERT_ERR_IS(ERR_BLE_TX_FULL, send(FRAMED, 't', 4, CMD_SEND_SPARE, 100));

  TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount() - start);
}

void test_send_gives_up_after_its_wait(void) {
  fill(FRAMED);
  const TickType_t start = xTaskGetTickCount();

  TEST_ASSERT_ERR_IS(ERR_BLE_TX_FULL, send(FRAMED, 'a', 4, 0, 50));

  TEST_ASSERT_EQUAL_UINT32(50, xTaskGetTickCount() - start);
}

static bool s_sender_done;
static err_h s_sender_err;

static void sender_task(void* arg) {
  (void)arg;
  s_sender_err = send(FRAMED, 'S', 4, 0, 100);
  s_sender_done = true;
  vTaskDelete(NULL);
}

void test_waiting_send_gets_the_room_an_item_leaves(void) {
  fill(FRAMED);
  s_sender_done = false;
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(sender_task, "sender", 4096, NULL, 5, NULL));
  host_ms(10);
  TEST_ASSERT_FALSE(s_sender_done);

  subscribe(FRAMED); /* the four frames go */
  host_ms(10);

  TEST_ASSERT_TRUE(s_sender_done);
  TEST_ASSERT_NULL(s_sender_err);
}

void test_send_refuses_an_item_longer_than_a_frame(void) {
  err_h e = send(FRAMED, 'a', 513, 0, 100);

  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_BLE_TOO_LONG, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(513, ERR_DATA(e, ERR_BLE_TOO_LONG)->len);
  TEST_ASSERT_EQUAL_UINT16(512, ERR_DATA(e, ERR_BLE_TOO_LONG)->max);
  err_free(e);
}

/* ---- nobody to send to ------------------------------------------------------------------------------------------ */

void test_send_names_a_characteristic_that_cannot_send(void) {
  TEST_ASSERT_ERR_IS(ERR_BLE_NOT_FOUND, send(0x2FFF, 'a', 4, 0, 0));
  TEST_ASSERT_ERR_IS(ERR_BLE_NO_TX, send(NO_OUT, 'a', 4, 0, 0));
}

void test_send_without_a_client_drops_the_item(void) {
  sys_ble_on_disconnect(g_ble.conn);

  TEST_ASSERT_NULL(send(FRAMED, 'a', 4, 0, 0));

  TEST_ASSERT_TRUE(sys_ble_on_connect(2, 100));
  subscribe(FRAMED);
  TEST_ASSERT_EQUAL_INT(0, g_fble.notify_calls);
}

void test_disconnect_drops_what_is_queued(void) {
  TEST_ASSERT_NULL(send(FRAMED, 'a', 4, 0, 0));
  TEST_ASSERT_NULL(send(FRAMED, 'X', 4, CMD_SEND_URGENT, 0));

  sys_ble_on_disconnect(g_ble.conn);

  TEST_ASSERT_TRUE(sys_ble_on_connect(2, 100));
  subscribe(FRAMED);
  TEST_ASSERT_EQUAL_INT(0, g_fble.notify_calls);
}

void test_removed_characteristic_gives_its_queue_back(void) {
  TEST_ASSERT_NO_LEAK({
    TEST_ASSERT_NULL(sys_ble_service_create(0x1900, true));
    TEST_ASSERT_NULL(sys_ble_char_create(0x1900, 0x2B00, SYS_BLE_CHR_NOTIFY | SYS_BLE_CHR_FRAMED, SYS_BLE_TX_BYTES(2),
                                         NULL));
    TEST_ASSERT_NULL(send(0x2B00, 'a', 4, 0, 0));
    TEST_ASSERT_NULL(sys_ble_service_remove(0x1900));
    sys_ble_apply();
    host_ms(1000);
  });
}

/* ---- packets ---------------------------------------------------------------------------------------------------- */

void test_raw_item_goes_as_packets_of_the_mtu_without_a_header(void) {
  uint8_t bytes[30];
  for (uint32_t i = 0; i < sizeof bytes; i++) {
    bytes[i] = (uint8_t)i;
  }
  sys_ble_on_mtu(23); /* 20 bytes in a packet */
  TEST_ASSERT_NULL(sys_ble_send(RAW, (cmd_in_t){bytes, sizeof bytes}, (cmd_in_t){0}, 0, 0));

  subscribe(RAW);

  TEST_ASSERT_EQUAL_INT(2, g_fble.notify_calls);
  TEST_ASSERT_EQUAL_UINT32(20, g_fble.notify_lens[0]);
  TEST_ASSERT_EQUAL_MEMORY(bytes, g_fble.notify_pkts[0], 20);
  TEST_ASSERT_EQUAL_UINT32(10, g_fble.notify_lens[1]);
  TEST_ASSERT_EQUAL_MEMORY(bytes + 20, g_fble.notify_pkts[1], 10);
}

void test_longest_frame_at_the_largest_mtu_goes_in_packets_a_peer_takes(void) {
  sys_ble_on_mtu(527); /* room for 524 bytes; a value has at most 512 */
  TEST_ASSERT_NULL(send(FRAMED, 'L', 512, 0, 0));

  subscribe(FRAMED);

  TEST_ASSERT_EQUAL_INT(2, g_fble.notify_calls);
  TEST_ASSERT_EQUAL_UINT32(512, g_fble.notify_lens[0]);
  TEST_ASSERT_EQUAL_HEX8(0x40, g_fble.notify_pkts[0][0]); /* first, packet 0 */
  TEST_ASSERT_EQUAL_UINT32(2, g_fble.notify_lens[1]);
  TEST_ASSERT_EQUAL_HEX8(0x81, g_fble.notify_pkts[1][0]); /* last, packet 1 */
}

void test_longest_raw_item_at_the_largest_mtu_goes_whole(void) {
  sys_ble_on_mtu(527);
  TEST_ASSERT_NULL(send(RAW, 'L', 512, 0, 0));

  subscribe(RAW);

  TEST_ASSERT_EQUAL_INT(1, g_fble.notify_calls);
  TEST_ASSERT_EQUAL_UINT32(512, g_fble.notify_lens[0]);
}

void test_nimbles_refusal_is_reported_once_until_a_packet_goes(void) {
  subscribe(FRAMED);
  g_fble.notify_rc = 3;
  TEST_ASSERT_NULL(send(FRAMED, 'a', 4, 0, 0));
  TEST_ASSERT_NULL(send(FRAMED, 'b', 4, 0, 0));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_BLE_STACK));

  g_fble.notify_rc = 0;
  TEST_ASSERT_NULL(send(FRAMED, 'c', 4, 0, 0));
  host_idle();
  g_fble.notify_rc = 3;
  TEST_ASSERT_NULL(send(FRAMED, 'd', 4, 0, 0));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(2, host_reports_with(ERR_BLE_STACK));
}

/* ---- a busy client ---------------------------------------------------------------------------------------------- */

void test_long_queue_goes_to_its_end_without_another_send(void) {
  for (int i = 0; i < 40; i++) { /* more than the BLE task sends in a round */
    TEST_ASSERT_NULL(send(FRAMED, 'a', 4, 0, 0));
  }

  subscribe(FRAMED);
  host_ms(20);

  TEST_ASSERT_EQUAL_INT(40, g_fble.notify_calls);
}

/** @brief Another item for every one that goes: the queue is never empty. */
static void refill(void) {
  err_free(send(FRAMED, 'r', 4, CMD_SEND_NOWAIT, 0));
}

void test_busy_client_does_not_hold_up_the_table(void) {
  g_fble.on_notify = refill;
  subscribe(FRAMED);
  refill();
  host_ms(10);
  TEST_ASSERT_NULL(sys_ble_service_create(0x1901, true));

  sys_ble_apply();
  host_ms(APPLIED_MS);

  TEST_ASSERT_EQUAL_INT(1, g_fble.add_calls);
  TEST_ASSERT_GREATER_THAN_INT(100, g_fble.notify_calls); /* it was busy all the time */
  TEST_ASSERT_NULL(sys_ble_service_remove(0x1901)); /* freed by tearDown's apply */
}

static void ignore_rx(void* ctx, const uint8_t* data, uint32_t len) {
  (void)ctx, (void)data, (void)len;
}

/** @brief The central link up, to a peer with connection handle 9. */
static void link_up(void) {
  const uint8_t addr[6] = {1, 2, 3, 4, 5, 6};
  fake_peer_reset(0xFFE0, 0xFFE1, 0);
  sys_ble_central_on_sync(0, SVC);
  TEST_ASSERT_NULL(sys_ble_central_open(0, addr, 0xFFE0, 0xFFE1, SYS_BLE_TX_BYTES(4), ignore_rx, &g_peer));
  host_idle();
  fake_peer_connected(9);
}

static void link_down(void) {
  sys_ble_central_close(&g_peer);
  fake_peer_disconnected();
}

static void send_to_peer(uint32_t len) {
  const uint8_t bytes[512] = {'P'};
  TEST_ASSERT_NULL(sys_ble_central_send((cmd_in_t){bytes, len}, (cmd_in_t){0}, 0, 0));
}

void test_busy_client_does_not_hold_up_the_central_link(void) {
  link_up();
  g_fble.on_notify = refill;
  subscribe(FRAMED);
  refill();
  host_ms(10);

  send_to_peer(1);
  host_ms(2);

  TEST_ASSERT_EQUAL_INT(1, g_peer.write_calls);
  g_fble.on_notify = NULL;
  link_down();
}

/* ---- NimBLE without buffers ------------------------------------------------------------------------------------- */

#define NEVER 1000000 /* refusals that outlast the test */

void test_client_without_buffers_does_not_hold_up_the_central_link(void) {
  link_up();
  subscribe(FRAMED);
  g_fble.notify_nomem_once = NEVER;
  TEST_ASSERT_NULL(send(FRAMED, 'a', 512, 0, 0));
  host_ms(2);

  send_to_peer(1);
  host_ms(2);

  TEST_ASSERT_EQUAL_INT(1, g_peer.write_calls);
  TEST_ASSERT_EQUAL_INT(0, g_fble.notify_calls);
  link_down();
}

void test_central_link_without_buffers_does_not_hold_up_the_client(void) {
  link_up();
  subscribe(FRAMED);
  g_peer.write_nomem = NEVER;
  send_to_peer(1);
  host_ms(2);

  TEST_ASSERT_NULL(send(FRAMED, 'a', 4, 0, 0));
  host_ms(2);

  TEST_ASSERT_EQUAL_INT(1, g_fble.notify_calls);
  link_down();
}

static void no_buffers_from_here(void) {
  g_fble.on_notify = NULL;
  g_fble.notify_nomem_once = NEVER;
}

/** @brief A frame of three packets whose first one goes; another frame waits behind it. */
static void stop_after_a_packet(void) {
  uint8_t bytes[50];
  for (uint32_t i = 0; i < sizeof bytes; i++) {
    bytes[i] = (uint8_t)i;
  }
  sys_ble_on_mtu(23); /* a header and 19 bytes in a packet */
  subscribe(FRAMED);
  g_fble.on_notify = no_buffers_from_here;
  TEST_ASSERT_NULL(sys_ble_send(FRAMED, (cmd_in_t){bytes, sizeof bytes}, (cmd_in_t){0}, 0, 0));
  TEST_ASSERT_NULL(send(FRAMED, 'b', 4, CMD_SEND_URGENT, 0));
  host_ms(20);
}

void test_item_goes_on_where_it_stopped(void) {
  stop_after_a_packet();
  const int before = g_fble.notify_calls;

  g_fble.notify_nomem_once = 0;
  host_ms(10); /* nobody sends: the BLE task looks by itself */

  TEST_ASSERT_EQUAL_INT(4, g_fble.notify_calls);
  TEST_ASSERT_LESS_THAN_INT(4, before);
  const int first = g_fble.notify_pkts[0][0] == 0xC0 ? 1 : 0; /* the urgent frame may be taken first */
  static const uint8_t HDR[] = {0x40, 0x01, 0x82};
  for (int i = 0; i < 3; i++) {
    TEST_ASSERT_EQUAL_HEX8(HDR[i], g_fble.notify_pkts[first + i][0]);
    TEST_ASSERT_EQUAL_UINT8(19 * i, g_fble.notify_pkts[first + i][1]);
  }
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_with(ERR_BLE_STACK));
}

void test_rest_of_an_item_is_not_for_the_next_client(void) {
  stop_after_a_packet();
  const int before = g_fble.notify_calls;

  sys_ble_on_disconnect(g_ble.conn);
  host_ms(10); /* a new connection takes longer */
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 23)); /* the same handle */
  subscribe(FRAMED);
  g_fble.notify_nomem_once = 0;
  host_ms(20);

  TEST_ASSERT_EQUAL_INT(before, g_fble.notify_calls);
}

void test_rest_of_an_item_goes_with_its_characteristic(void) {
  TEST_ASSERT_NULL(sys_ble_service_create(0x1902, true));
  TEST_ASSERT_NULL(sys_ble_char_create(0x1902, 0x2B02, SYS_BLE_CHR_NOTIFY, SYS_BLE_TX_BYTES(2), NULL));
  sys_ble_apply();
  host_ms(APPLIED_MS);
  subscribe(0x2B02);
  g_fble.notify_nomem_once = NEVER;
  TEST_ASSERT_NULL(send(0x2B02, 'a', 4, 0, 0));
  host_ms(2);

  TEST_ASSERT_NULL(sys_ble_service_remove(0x1902));
  sys_ble_apply();
  host_ms(APPLIED_MS);
  g_fble.notify_nomem_once = 0;
  host_ms(20);

  TEST_ASSERT_EQUAL_INT(0, g_fble.notify_calls);
}
