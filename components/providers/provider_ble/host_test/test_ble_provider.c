/**
 * @file test_ble_provider.c
 * @brief BLE providers (provider_ble.md): several share the service the first of them made, which is there until the
 *        last one goes, and an unframed one is a channel under its ID.
 */
#include "../../../sys/sys_data_provider/host_test/provtest.h"

#include "fake_ble_stack.h"
#include "fake_nimble.h"
#include "provider_ble.h"
#include "sys_ble.h"
#include "sys_ble_channel.h"
#include "sys_ble_internal.h"

#define OWN_SVC 0x1800 /**< The board's own service, of its advertising */
#define SVC     0xEE00
#define FIRST   0x10u
#define SECOND  0x11u

/** @brief The characteristic of provider `id`. */
static uint16_t chr_of(uint8_t id) {
  return (uint16_t)(0xEE00u + id);
}

static err_h make(uint8_t id, provider_ble_flag_e flags) {
  const provider_ble_cfg_t cfg = {.svc = SVC, .chr = chr_of(id), .flags = flags, .rx_flags = CMD_SEND_NOWAIT};
  return sys_data_provider_create(id, SYS_DATA_PROVIDER_TYPE_BLE, false, &cfg, sizeof cfg);
}

/** @brief Whether the service `uuid` is there. */
static bool has_service(uint16_t uuid) {
  const ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    if (s->uuid == uuid) {
      return true;
    }
  }
  return false;
}

/** @brief Whether the program can send on provider `id`: no client is there, and that is all that is missing. */
static bool is_channel(uint8_t id) {
  const err_h err = sys_ble_channel_send(id, (cmd_in_t){.data = (const uint8_t*)"1", .len = 1});
  const bool open = err_tag(err) == ERR_BLE_NO_CLIENT;
  err_free(err);
  return open;
}

void setUp(void) {
  static bool started;
  if (!started) {
    TEST_ASSERT_NULL(sys_ble_start(OWN_SVC));
    started = true;
  }
  fake_ble_reset();
  fake_peer_reset(0, 0, 0);
  prov_setup();
}

void tearDown(void) {
  prov_teardown();
  TEST_ASSERT_FALSE_MESSAGE(has_service(SVC), "the service was left");
}

void test_the_service_stays_for_the_others_when_its_maker_goes(void) {
  TEST_ASSERT_NULL(make(FIRST, 0));
  TEST_ASSERT_NULL(make(SECOND, 0));
  TEST_ASSERT_NULL(sys_data_provider_remove(FIRST));
  host_idle();
  TEST_ASSERT_TRUE(has_service(SVC));
  TEST_ASSERT_EQUAL_HEX16(chr_of(SECOND), g_ble.services->chars->uuid);
  TEST_ASSERT_NULL(g_ble.services->chars->next);
}

void test_the_service_goes_with_the_last_in_any_order(void) {
  TEST_ASSERT_NULL(make(FIRST, 0));
  TEST_ASSERT_NULL(make(SECOND, 0));
  TEST_ASSERT_NULL(sys_data_provider_remove(SECOND));
  TEST_ASSERT_NULL(sys_data_provider_remove(FIRST));
  host_idle();
  TEST_ASSERT_FALSE(has_service(SVC));
}

void test_a_service_of_someone_else_is_joined_and_left(void) {
  TEST_ASSERT_NULL(sys_ble_service_create(SVC, true));
  TEST_ASSERT_NULL(make(FIRST, 0));
  TEST_ASSERT_NULL(sys_data_provider_remove(FIRST));
  host_idle();
  TEST_ASSERT_TRUE(has_service(SVC));
  TEST_ASSERT_NULL(sys_ble_service_remove(SVC));
  sys_ble_apply();
  host_idle();
}

void test_an_unframed_one_is_a_channel_until_it_goes(void) {
  TEST_ASSERT_NULL(make(FIRST, 0));
  TEST_ASSERT_NULL(make(SECOND, PROVIDER_BLE_FRAMED));
  host_idle();
  TEST_ASSERT_TRUE(is_channel(FIRST));
  TEST_ASSERT_FALSE(is_channel(SECOND));
  TEST_ASSERT_NULL(sys_data_provider_remove(FIRST));
  TEST_ASSERT_FALSE(is_channel(FIRST));
}

void test_a_failed_create_leaves_the_service_of_the_others(void) {
  TEST_ASSERT_NULL(make(FIRST, 0));
  const provider_ble_cfg_t taken = {.svc = SVC, .chr = chr_of(FIRST)};
  const err_h err = sys_data_provider_create(SECOND, SYS_DATA_PROVIDER_TYPE_BLE, false, &taken, sizeof taken);
  TEST_ASSERT_NOT_NULL(err);
  err_free(err);
  host_idle();
  TEST_ASSERT_TRUE(has_service(SVC));
  TEST_ASSERT_TRUE(is_channel(FIRST));
}
