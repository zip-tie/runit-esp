/**
 * @file linktest.h
 * @brief What the test files of the link share: a board on Wi-Fi with one channel, and a send on it.
 */
#pragma once

#include <string.h>

#include "cmd.h"
#include "fake_broker.h"
#include "fake_esp_wifi.h"
#include "fake_nvs.h"
#include "kconfig/sys_mqtt.h"
#include "sys_mqtt_link.h"
#include "sys_wifi.h"

#include "host_test.h"

/** @brief The test's channel: it publishes on "t/out". */
#define CHANNEL 1

/** @brief The link's client ID. */
#define CLIENT_ID "runit001122334455"

static void linktest_rx(void* ctx, const uint8_t* data, uint32_t len) {
  (void)ctx, (void)data, (void)len;
}

/** @brief A new broker, Wi-Fi connected and the channel open. The link itself is set up once: a test file is a boot. */
static void linktest_setup(void) {
  static bool s_booted;
  memset(&g_broker, 0, sizeof g_broker);
  if (!s_booted) {
    fake_nvs_reset();
    TEST_ASSERT_NULL(nvs_store_init("nvs"));
    fake_wifi_reset();
    TEST_ASSERT_NULL(sys_wifi_configure("net", ""));
    TEST_ASSERT_NULL(sys_wifi_connect());
    ip_event_got_ip_t got = {.ip_info = {.ip = {.addr = 0x0100000Au}}};
    fake_wifi_emit_ip(IP_EVENT_STA_GOT_IP, &got);
    TEST_ASSERT_NULL(sys_mqtt_link_init("broker", 1883, CLIENT_ID));
    s_booted = true;
  }
  TEST_ASSERT_NULL(sys_mqtt_link_open(CHANNEL, "t/out", "", linktest_rx, NULL));
}

/** @brief The channel closed and the link off. */
static void linktest_teardown(void) {
  sys_mqtt_link_close(CHANNEL);
  TEST_ASSERT_NULL(sys_mqtt_link_disconnect());
  host_idle();
}

/** @brief Sends `len` bytes, each `fill`, on `channel`. @return The error's tag; 0: queued. */
static uint32_t send_on(uint8_t channel, char fill, uint32_t len, cmd_send_flag_e flags, uint32_t wait_ms) {
  uint8_t data[SYS_MQTT_MAX_MSG_SIZE + 1];
  memset(data, fill, sizeof data);
  err_h e = sys_mqtt_link_send(channel, (cmd_in_t){data, len}, (cmd_in_t){0}, flags, wait_ms);
  const uint32_t tag = e != NULL ? err_tag(e) : 0;
  err_free(e);
  return tag;
}
