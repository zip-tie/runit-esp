/**
 * @file test_link_send.c
 * @brief The link's way out (sys_mqtt.md "Send"): from a channel to the broker, in what order, and what is refused.
 *
 * The worker runs only when a test lets it, so what a test sends in a row is queued together. A message of 512 bytes
 * on "t/out" takes 528 of the queue: 6 of the topic with its NUL, rounded up to 520, and a header of 8. The normal lane
 * is 4096 bytes.
 */
#include "linktest.h"

#define LONG_CHANNEL 2
#define NO_CHANNEL   9
#define LONG_TOPIC   "a/topic/of/63/characters/the/longest/one/that/a/channel/can/use"

void setUp(void) {
  linktest_setup();
  TEST_ASSERT_NULL(sys_mqtt_link_connect());
  host_ms(2 * CONFIG_SYS_MQTT_POLL_MS);
  TEST_ASSERT_TRUE(sys_mqtt_link_is_online());
}

void tearDown(void) {
  linktest_teardown();
}

static uint32_t send(char fill, uint32_t len, cmd_send_flag_e flags) {
  return send_on(CHANNEL, fill, len, flags, 0);
}

/** @brief Asserts that the broker got these messages, by the first byte of each, and no others. */
static void assert_got(const char* want) {
  char got[FAKE_BROKER_MSGS + 1] = {0};
  for (uint32_t i = 0; i < g_broker.count; i++) {
    got[i] = (char)g_broker.msgs[i].data[0];
  }
  TEST_ASSERT_EQUAL_STRING(want, got);
}

void test_link_connects_under_the_id_it_was_given(void) {
  TEST_ASSERT_EQUAL_STRING(CLIENT_ID, g_broker.client_id);
}

void test_message_goes_out_on_the_channels_topic(void) {
  const cmd_in_t rest = {(const uint8_t*)"llo", 3};
  TEST_ASSERT_NULL(sys_mqtt_link_send(CHANNEL, (cmd_in_t){(const uint8_t*)"he", 2}, rest, 0, 0));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, g_broker.count);
  TEST_ASSERT_EQUAL_STRING("t/out", g_broker.msgs[0].topic);
  TEST_ASSERT_EQUAL_UINT32(5, g_broker.msgs[0].len);
  TEST_ASSERT_EQUAL_MEMORY("hello", g_broker.msgs[0].data, 5);
}

void test_longest_message_goes_out_whole_from_both_lanes(void) {
  _Static_assert(sizeof LONG_TOPIC == SYS_MQTT_LINK_TOPIC_MAX, "the longest topic");
  uint8_t want[512];
  memset(want, 'x', sizeof want);
  TEST_ASSERT_NULL(sys_mqtt_link_open(LONG_CHANNEL, LONG_TOPIC, "", linktest_rx, NULL));

  const uint32_t normal = send_on(LONG_CHANNEL, 'x', 512, 0, 0);
  const uint32_t urgent = send_on(LONG_CHANNEL, 'x', 512, CMD_SEND_URGENT, 0);
  host_idle();
  sys_mqtt_link_close(LONG_CHANNEL);

  TEST_ASSERT_EQUAL_HEX32(0, normal);
  TEST_ASSERT_EQUAL_HEX32(0, urgent);
  TEST_ASSERT_EQUAL_UINT32(2, g_broker.count);
  for (uint32_t i = 0; i < 2; i++) {
    TEST_ASSERT_EQUAL_STRING(LONG_TOPIC, g_broker.msgs[i].topic);
    TEST_ASSERT_EQUAL_UINT32(512, g_broker.msgs[i].len);
    TEST_ASSERT_EQUAL_MEMORY(want, g_broker.msgs[i].data, 512);
  }
}

void test_payload_of_no_bytes_or_past_the_longest_is_refused(void) {
  TEST_ASSERT_EQUAL_HEX32(ERR_MQTT_BAD_ARG, send('a', 0, 0));
  TEST_ASSERT_EQUAL_HEX32(ERR_MQTT_BUFFER_FULL, send('a', 513, 0));
}

void test_send_on_a_channel_that_is_not_there_or_only_hears_is_refused(void) {
  TEST_ASSERT_NULL(sys_mqtt_link_open(LONG_CHANNEL, "", "t/in", linktest_rx, NULL));

  const uint32_t closed = send_on(NO_CHANNEL, 'a', 4, 0, 0);
  const uint32_t hears = send_on(LONG_CHANNEL, 'a', 4, 0, 0);
  sys_mqtt_link_close(LONG_CHANNEL);
  host_idle();

  TEST_ASSERT_EQUAL_HEX32(ERR_MQTT_NO_CHANNEL, closed);
  TEST_ASSERT_EQUAL_HEX32(ERR_MQTT_NO_CHANNEL, hears);
  TEST_ASSERT_EQUAL_UINT32(0, g_broker.count);
}

void test_reply_with_nobody_to_answer_yet_is_dropped(void) {
  TEST_ASSERT_NULL(sys_mqtt_link_open(LONG_CHANNEL, "t/re/+", "t/ask/+", linktest_rx, NULL));

  const uint32_t reply = send_on(LONG_CHANNEL, 'a', 4, 0, 0);
  sys_mqtt_link_close(LONG_CHANNEL);
  host_idle();

  TEST_ASSERT_EQUAL_HEX32(0, reply);
  TEST_ASSERT_EQUAL_UINT32(0, g_broker.count);
}

void test_urgent_message_goes_before_the_queued_ones(void) {
  TEST_ASSERT_EQUAL_HEX32(0, send('a', 4, 0));
  TEST_ASSERT_EQUAL_HEX32(0, send('b', 4, 0));
  TEST_ASSERT_EQUAL_HEX32(0, send('X', 4, CMD_SEND_URGENT));
  host_idle();

  assert_got("Xab");
}

static void send_urgent(void) {
  (void)send('X', 4, CMD_SEND_URGENT | CMD_SEND_NOWAIT);
}

void test_urgent_message_goes_next_while_the_queue_is_going_out(void) {
  TEST_ASSERT_EQUAL_HEX32(0, send('a', 4, 0));
  TEST_ASSERT_EQUAL_HEX32(0, send('b', 4, 0));
  TEST_ASSERT_EQUAL_HEX32(0, send('c', 4, 0));
  g_broker.on_publish = send_urgent; /* as 'a' is out */
  host_idle();

  assert_got("aXbc");
}

void test_spare_message_is_refused_past_half_and_an_answer_is_not(void) {
  for (int i = 0; i < 3; i++) { /* 1584 of 2048 */
    TEST_ASSERT_EQUAL_HEX32(0, send('t', 512, CMD_SEND_SPARE));
  }

  TEST_ASSERT_EQUAL_HEX32(ERR_BUSY, send('u', 512, CMD_SEND_SPARE));
  TEST_ASSERT_EQUAL_HEX32(0, send('a', 512, CMD_SEND_NOWAIT));
  host_idle();

  assert_got("ttta");
}

void test_nowait_message_is_refused_at_once_when_the_queue_is_full(void) {
  for (int i = 0; i < 7; i++) { /* 3696 of 4096 */
    TEST_ASSERT_EQUAL_HEX32(0, send('f', 512, CMD_SEND_NOWAIT));
  }
  const uint64_t start = host_now_ms();

  TEST_ASSERT_EQUAL_HEX32(ERR_BUSY, send_on(CHANNEL, 'z', 512, CMD_SEND_NOWAIT, 100));

  TEST_ASSERT_EQUAL_UINT64(start, host_now_ms());
  host_idle();
  assert_got("fffffff");
}

void test_message_waits_for_the_room_the_worker_makes(void) {
  for (int i = 0; i < 7; i++) {
    TEST_ASSERT_EQUAL_HEX32(0, send('f', 512, 0));
  }

  TEST_ASSERT_EQUAL_HEX32(0, send_on(CHANNEL, 'w', 512, 0, 100));
  host_idle();

  assert_got("fffffffw");
}

void test_message_that_fails_is_lost_and_the_next_goes_after_the_reconnect(void) {
  g_broker.refuses = true;
  TEST_ASSERT_EQUAL_HEX32(0, send('a', 4, 0));
  TEST_ASSERT_EQUAL_HEX32(0, send('b', 4, 0));
  host_idle();
  TEST_ASSERT_FALSE(sys_mqtt_link_is_online());

  g_broker.refuses = false;
  host_ms(CONFIG_SYS_MQTT_RECONNECT_BACKOFF_MS + 3 * CONFIG_SYS_MQTT_POLL_MS);

  assert_got("b");
}
