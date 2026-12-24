/**
 * @file test_client.c
 * @brief Host tests of sys_mqtt_client: the parser (small PUBLISH delivery, over-long packets skipped, a fresh start with
 *        every connection), the time limits of the broker, a refused subscription, and a lost transport.
 */
#include <string.h>

#include "kconfig/sys_mqtt.h"
#include "sys_mqtt_client.h"

#include "host_err.h"
#include "host_freertos.h"
#include "host_reports.h"
#include "host_test.h"

static int s_messages;
static char s_last_topic[16];
static uint8_t s_last_payload[8];
static size_t s_last_payload_len;

static uint32_t s_sent, s_pings;  // packets sent, the PINGREQs of them

static int transport_send(void* ctx, const uint8_t* data, size_t len) {
  (void)ctx;
  s_sent++;
  s_pings += data[0] == 0xC0;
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
  s_sent = s_pings = 0;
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

static const uint8_t CONNACK_OK[] = {0x20, 0x02, 0x00, 0x00};

void test_a_connection_after_a_cut_packet_takes_its_connack(void) {
  const uint8_t cut[] = {0x30, 0x64, 0x00, 0x03, 'a', '/', 'b', 'h', 'i'};  // 100 bytes announced, the link drops
  TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, cut, sizeof cut));
  TEST_ASSERT_NULL(sys_mqtt_client_connect(&s_client));
  TEST_ASSERT_EQUAL(SYS_MQTT_STATE_CONNECTING, s_client.state);
  TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, CONNACK_OK, sizeof CONNACK_OK));
  TEST_ASSERT_EQUAL(SYS_MQTT_STATE_CONNECTED, s_client.state);
  TEST_ASSERT_EQUAL_INT(0, s_messages);
}

void test_a_missing_connack_times_out_with_no_keep_alive(void) {
  TEST_ASSERT_NULL(sys_mqtt_client_set_keepalive(&s_client, 0));
  TEST_ASSERT_NULL(sys_mqtt_client_connect(&s_client));
  host_ms(CONFIG_SYS_MQTT_CONNECT_TIMEOUT_MS - 100);
  TEST_ASSERT_NULL(sys_mqtt_client_yield(&s_client));
  host_ms(200);
  TEST_ASSERT_ERR_IS(ERR_MQTT_TIMEOUT, sys_mqtt_client_yield(&s_client));
  TEST_ASSERT_EQUAL(SYS_MQTT_STATE_ERROR, s_client.state);
}

void test_a_dead_link_is_noticed_while_publishing(void) {
  TEST_ASSERT_NULL(sys_mqtt_client_set_keepalive(&s_client, 10));
  TEST_ASSERT_NULL(sys_mqtt_client_connect(&s_client));
  TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, CONNACK_OK, sizeof CONNACK_OK));
  s_client.heard_ms = (uint32_t)host_now_ms();
  err_h err = NULL;
  uint32_t seconds = 0;
  for (; seconds < 60 && err == NULL; seconds++) {  // a message every second: the board never goes quiet
    host_ms(1000);
    TEST_ASSERT_NULL(sys_mqtt_client_publish(&s_client, "a/b", (const uint8_t*)"x", 1));
    err = sys_mqtt_client_yield(&s_client);
  }
  TEST_ASSERT_ERR_IS(ERR_MQTT_TIMEOUT, err);
  TEST_ASSERT_UINT32_WITHIN(2, 20, seconds);  // 10 s with nothing heard, then 10 s for the PINGRESP
  TEST_ASSERT_EQUAL_UINT32(1, s_pings);
}

void test_a_refused_filter_is_reported_and_the_session_goes_on(void) {
  const uint8_t refused[] = {0x90, 0x03, 0x00, 0x01, 0x80};
  TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, refused, sizeof refused));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_MQTT_SUB_FAIL));
  TEST_ASSERT_EQUAL(SYS_MQTT_STATE_CONNECTED, s_client.state);
  TEST_ASSERT_NULL(sys_mqtt_client_parser_feed(&s_client, SMALL_PUBLISH, sizeof SMALL_PUBLISH));
  TEST_ASSERT_EQUAL_INT(1, s_messages);
}

void test_a_lost_client_sends_nothing(void) {
  sys_mqtt_client_lost(&s_client);
  TEST_ASSERT_ERR_IS(ERR_MQTT_NOT_CONNECTED, sys_mqtt_client_subscribe(&s_client, "a/b", on_message, NULL, NULL));
  TEST_ASSERT_ERR_IS(ERR_MQTT_NOT_CONNECTED, sys_mqtt_client_publish(&s_client, "a/b", (const uint8_t*)"x", 1));
  TEST_ASSERT_NULL(sys_mqtt_client_disconnect(&s_client));
  TEST_ASSERT_EQUAL_UINT32(0, s_sent);
}
