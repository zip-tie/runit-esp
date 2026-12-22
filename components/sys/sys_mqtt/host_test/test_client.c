/**
 * @file test_client.c
 * @brief Host tests of sys_mqtt_client parser: small PUBLISH delivery and skipping over-long packets cleanly.
 */
#include <string.h>

#include "sys_mqtt_client.h"

#include "host_reports.h"
#include "host_test.h"

static int s_messages;
static char s_last_topic[16];
static uint8_t s_last_payload[8];
static size_t s_last_payload_len;

static int transport_send(void* ctx, const uint8_t* data, size_t len) {
  (void)ctx, (void)data;
  return (int)len;
}

static int transport_receive(void* ctx, uint8_t* buf, size_t max_len) {
  (void)ctx, (void)buf, (void)max_len;
  return 0;
}

static const sys_mqtt_transport_ops_t s_ops = {.send = transport_send, .receive = transport_receive};
static sys_mqtt_client_t s_client;

static void on_message(void* ctx, const char* topic, size_t topic_len, const uint8_t* payload, size_t payload_len) {
  (void)ctx;
  s_messages++;
  memcpy(s_last_topic, topic, topic_len);
  s_last_topic[topic_len] = '\0';
  memcpy(s_last_payload, payload, payload_len);
  s_last_payload_len = payload_len;
}

void setUp(void) {
  s_messages = 0;
  s_last_topic[0] = '\0';
  s_last_payload_len = 0;
  host_reports_start();
  TEST_ASSERT_NULL(sys_mqtt_client_init(&s_client, &s_ops, NULL, "node1"));
  s_client.state = SYS_MQTT_STATE_CONNECTED;
  s_client.message_cb = on_message;
}

void tearDown(void) {
  err_free(sys_mqtt_client_deinit(&s_client));
  host_reports_stop();
}

static const uint8_t SMALL_PUBLISH[] = {0x30, 0x07, 0x00, 0x03, 'a', '/', 'b', 'h', 'i'};

void test_small_publish_reaches_the_callback(void) {
  TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, SMALL_PUBLISH, sizeof SMALL_PUBLISH));
  TEST_ASSERT_EQUAL_INT(1, s_messages);
  TEST_ASSERT_EQUAL_STRING("a/b", s_last_topic);
  TEST_ASSERT_EQUAL_UINT(2, s_last_payload_len);
}

void test_too_long_packet_is_reported_and_skipped(void) {
  uint8_t piece[300];
  memset(piece, 'z', sizeof piece);
  const uint8_t header[] = {0x30, 0xE8, 0x07, 0x00, 0x03, 'a', '/', 'b'};
  TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, header, sizeof header));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_MQTT_RX_TOO_LONG));
  size_t left = 1000u - 5u;
  while (left > 0u) {
    size_t n = left < sizeof piece ? left : sizeof piece;
    TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, piece, n));
    left -= n;
  }
  TEST_ASSERT_EQUAL_INT(0, s_messages);

  TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, SMALL_PUBLISH, sizeof SMALL_PUBLISH));
  TEST_ASSERT_EQUAL_INT(1, s_messages);
  TEST_ASSERT_EQUAL_STRING("a/b", s_last_topic);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_MQTT_RX_TOO_LONG));
  TEST_ASSERT_EQUAL(SYS_MQTT_STATE_CONNECTED, s_client.state);
}

void test_skip_ends_inside_one_read(void) {
  uint8_t buf[700 + sizeof SMALL_PUBLISH];
  const uint8_t header[] = {0x30, 0xBC, 0x05};
  TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, header, sizeof header));
  memset(buf, 'z', 700);
  memcpy(&buf[700], SMALL_PUBLISH, sizeof SMALL_PUBLISH);
  TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, buf, sizeof buf));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_MQTT_RX_TOO_LONG));
  TEST_ASSERT_EQUAL_INT(1, s_messages);
  TEST_ASSERT_EQUAL_STRING("a/b", s_last_topic);
}
