/**
 * @file test_channel.c
 * @brief Channels of sys_ble (sys_ble_channel.c): a message out is one whole notification or an error, and the last
 *        message in is read once by each reader.
 */
#include <string.h>

#include "fake_ble_stack.h"
#include "fake_nimble.h"
#include "host/ble_hs.h"
#include "kconfig/sys_ble.h"
#include "sys_ble.h"
#include "sys_ble_channel.h"
#include "sys_ble_internal.h"

#include "host_err.h"
#include "host_test.h"

#define SVC 0x1800
#define CHR 0x2A01
#define ID  0x10u

static uint8_t s_buf[SYS_BLE_CHANNEL_MAX];
static size_t s_len;

void setUp(void) {
  static bool started;
  if (!started) {
    TEST_ASSERT_NULL(sys_ble_start(SVC));
    started = true;
  }
  fake_ble_reset();
  fake_peer_reset(0, 0, 0);
  TEST_ASSERT_NULL(sys_ble_service_create(SVC, true));
  TEST_ASSERT_NULL(sys_ble_char_create(SVC, CHR, SYS_BLE_CHR_WRITE | SYS_BLE_CHR_NOTIFY, SYS_BLE_TX_BYTES(4), NULL));
  sys_ble_apply();
  host_idle();
  TEST_ASSERT_NULL(sys_ble_channel_open(ID, CHR));
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 23)); /* 20 bytes in a packet */
  host_idle();
}

void tearDown(void) {
  sys_ble_channel_close(ID);
  sys_ble_on_disconnect(g_ble.conn);
  TEST_ASSERT_NULL(sys_ble_service_remove(SVC));
  sys_ble_apply();
  host_idle();
}

static void subscribe(void) {
  sys_ble_on_subscribe(g_ble.services->chars->val_handle, true);
  host_idle();
}

static err_h send(uint32_t len) {
  static const uint8_t bytes[SYS_BLE_CHANNEL_MAX + 1u] = {'m'};
  return sys_ble_channel_send(ID, (cmd_in_t){.data = bytes, .len = len});
}

static void rx(const char* text) {
  sys_ble_channel_rx(ID, (const uint8_t*)text, strlen(text));
}

/** @brief Reads the channel as a reader whose last message is `seq`. */
static bool poll(uint32_t* seq) {
  return sys_ble_channel_poll(ID, seq, s_buf, sizeof s_buf, &s_len);
}

void test_a_message_is_one_notification_as_long_as_the_mtu_takes(void) {
  subscribe();
  TEST_ASSERT_NULL(send(20));
  host_idle();
  TEST_ASSERT_EQUAL_INT(1, g_fble.notify_calls);
  TEST_ASSERT_EQUAL_UINT32(20, g_fble.notify_lens[0]);

  sys_ble_on_mtu(100);
  TEST_ASSERT_NULL(send(97));
  host_idle();
  TEST_ASSERT_EQUAL_INT(2, g_fble.notify_calls);
  TEST_ASSERT_EQUAL_UINT32(97, g_fble.notify_lens[1]);
}

void test_a_message_over_the_mtu_is_refused_whole(void) {
  subscribe();
  TEST_ASSERT_ERR_IS(ERR_BLE_TOO_LONG, send(21));
  sys_ble_on_mtu(527); /* room for 524 bytes; a value has at most 512 */
  TEST_ASSERT_ERR_IS(ERR_BLE_TOO_LONG, send(513));
  host_idle();
  TEST_ASSERT_EQUAL_INT(0, g_fble.notify_calls);
}

void test_a_message_nobody_listens_for_is_not_kept(void) {
  TEST_ASSERT_ERR_IS(ERR_BLE_NO_CLIENT, send(4));
  subscribe();
  TEST_ASSERT_EQUAL_INT(0, g_fble.notify_calls);
  sys_ble_on_disconnect(g_ble.conn);
  TEST_ASSERT_ERR_IS(ERR_BLE_NO_CLIENT, send(4));
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 23));
}

void test_the_last_message_is_read_once_by_each_reader(void) {
  uint32_t a = 0, b = 0;
  TEST_ASSERT_FALSE(poll(&a));
  rx("one");
  rx("two!");
  TEST_ASSERT_TRUE(poll(&a));
  TEST_ASSERT_EQUAL_UINT32(4, s_len);
  TEST_ASSERT_EQUAL_MEMORY("two!", s_buf, 4);
  TEST_ASSERT_FALSE(poll(&a));
  TEST_ASSERT_TRUE(poll(&b));
  rx("two!"); /* the same again is a new message */
  TEST_ASSERT_TRUE(poll(&a));
}

void test_a_channel_opened_again_has_no_message_and_new_ones_are_new(void) {
  uint32_t seq = 0;
  rx("old");
  TEST_ASSERT_TRUE(poll(&seq));
  sys_ble_channel_close(ID);
  TEST_ASSERT_FALSE(poll(&seq));
  TEST_ASSERT_ERR_IS(ERR_BLE_CHANNEL, send(4));

  TEST_ASSERT_NULL(sys_ble_channel_open(ID, CHR));
  uint32_t fresh = 0;
  TEST_ASSERT_FALSE(poll(&fresh));
  rx("new");
  TEST_ASSERT_TRUE(poll(&seq));
  TEST_ASSERT_EQUAL_MEMORY("new", s_buf, 3);
}

void test_there_are_as_many_channels_as_configured(void) {
  for (uint8_t i = 1; i < CONFIG_SYS_BLE_CHANNELS_MAX; i++) {
    TEST_ASSERT_NULL(sys_ble_channel_open((uint8_t)(ID + i), (uint16_t)(CHR + i)));
  }
  TEST_ASSERT_ERR_IS(ERR_FULL, sys_ble_channel_open(0x80u, 0x2B00));
  for (uint8_t i = 1; i < CONFIG_SYS_BLE_CHANNELS_MAX; i++) {
    sys_ble_channel_close((uint8_t)(ID + i));
  }
}
