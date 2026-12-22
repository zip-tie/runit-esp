/**
 * @file test_link_offline.c
 * @brief The link before it is first online (sys_mqtt.md): it has no send queue, so it takes no message. No test here
 *        gets the link online: its queue would stay.
 */
#include "linktest.h"

void setUp(void) {
  linktest_setup();
}

void tearDown(void) {
  host_heap_fail_after(-1);
  linktest_teardown();
}

void test_send_is_refused_before_the_link_is_first_online(void) {
  TEST_ASSERT_EQUAL_HEX32(ERR_MQTT_NOT_CONNECTED, send_on(CHANNEL, 'a', 4, 0, 100));
}

void test_link_stays_offline_without_memory_for_its_queue(void) {
  TEST_ASSERT_NULL(sys_mqtt_link_connect()); /* makes the worker, which needs memory too */
  host_heap_fail_after(0);

  host_ms(CONFIG_SYS_MQTT_POLL_MS + 1);

  TEST_ASSERT_LOGGED(NULL, "ERR_MQTT_NO_MEM");
  TEST_ASSERT_FALSE(sys_mqtt_link_is_online());
  TEST_ASSERT_EQUAL_HEX32(ERR_MQTT_NOT_CONNECTED, send_on(CHANNEL, 'a', 4, 0, 0));
}
