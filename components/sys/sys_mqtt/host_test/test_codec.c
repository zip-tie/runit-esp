/**
 * @file test_codec.c
 * @brief Host tests of sys_mqtt_codec: CONNECT packet encoding with and without credentials, argument and buffer
 *        bounds.
 */
#include <string.h>

#include "sys_mqtt_codec.h"

#include "host_err.h"
#include "host_test.h"

void test_connect_without_credentials(void) {
  uint8_t buf[64];
  size_t len = 0;
  TEST_ASSERT_NULL(sys_mqtt_codec_build_connect(buf, sizeof buf, "node1", NULL, NULL, 60, true, &len));
  const uint8_t want[] = {0x10, 0x11, 0x00, 0x04, 'M', 'Q', 'T', 'T', 0x04, 0x02, 0x00, 0x3C,
                          0x00, 0x05, 'n',  'o',  'd', 'e', '1'};
  TEST_ASSERT_EQUAL_UINT(sizeof want, len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, buf, sizeof want);
}

void test_connect_with_username_and_password(void) {
  uint8_t buf[64];
  size_t len = 0;
  TEST_ASSERT_NULL(sys_mqtt_codec_build_connect(buf, sizeof buf, "node1", "bob", "pw", 60, true, &len));
  const uint8_t want[] = {0x10, 0x1A, 0x00, 0x04, 'M', 'Q', 'T', 'T', 0x04, 0xC2, 0x00, 0x3C, 0x00, 0x05,
                          'n',  'o',  'd',  'e',  '1', 0x00, 0x03, 'b', 'o', 'b', 0x00, 0x02, 'p', 'w'};
  TEST_ASSERT_EQUAL_UINT(sizeof want, len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, buf, sizeof want);
}

void test_connect_with_username_only(void) {
  uint8_t buf[64];
  size_t len = 0;
  TEST_ASSERT_NULL(sys_mqtt_codec_build_connect(buf, sizeof buf, "n", "bob", "", 30, true, &len));
  const uint8_t want[] = {0x10, 0x12, 0x00, 0x04, 'M', 'Q', 'T', 'T', 0x04, 0x82, 0x00, 0x1E,
                          0x00, 0x01, 'n',  0x00, 0x03, 'b', 'o', 'b'};
  TEST_ASSERT_EQUAL_UINT(sizeof want, len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, buf, sizeof want);
}

void test_connect_password_without_username_is_not_sent(void) {
  uint8_t with[64], without[64];
  size_t len_with = 0, len_without = 0;
  TEST_ASSERT_NULL(sys_mqtt_codec_build_connect(with, sizeof with, "n", "", "secret", 30, true, &len_with));
  TEST_ASSERT_NULL(sys_mqtt_codec_build_connect(without, sizeof without, "n", NULL, NULL, 30, true, &len_without));
  TEST_ASSERT_EQUAL_UINT(len_without, len_with);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(without, with, len_without);
}

void test_connect_refuses_bad_arguments(void) {
  uint8_t buf[64];
  size_t len = 0;
  TEST_ASSERT_ERR_IS(ERR_MQTT_BAD_ARG, sys_mqtt_codec_build_connect(buf, sizeof buf, NULL, NULL, NULL, 60, true, &len));
  TEST_ASSERT_ERR_IS(ERR_MQTT_BAD_ARG, sys_mqtt_codec_build_connect(buf, sizeof buf, "", NULL, NULL, 60, false, &len));
  TEST_ASSERT_ERR_IS(ERR_MQTT_BAD_ARG, sys_mqtt_codec_build_connect(NULL, sizeof buf, "n", NULL, NULL, 60, true, &len));
}

void test_connect_buffer_one_byte_short(void) {
  uint8_t buf[32];
  memset(buf, 0xAA, sizeof buf);
  size_t len = 0;
  TEST_ASSERT_ERR_IS(ERR_MQTT_BUFFER_FULL, sys_mqtt_codec_build_connect(buf, 27, "node1", "bob", "pw", 60, true, &len));
  TEST_ASSERT_EQUAL_HEX8(0xAA, buf[27]);
  TEST_ASSERT_NULL(sys_mqtt_codec_build_connect(buf, 28, "node1", "bob", "pw", 60, true, &len));
  TEST_ASSERT_EQUAL_UINT(28, len);
}
