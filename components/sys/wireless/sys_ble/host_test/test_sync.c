/**
 * @file test_sync.c
 * @brief The staged table on its way into NimBLE (sys_ble.md, Logic): a change made while a service is added, a service
 *        NimBLE refuses beside others, and a characteristic that goes while a peer writes to it.
 */
#include <string.h>

#include "fake_ble_stack.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kconfig/sys_ble.h"
#include "sys_ble.h"
#include "sys_ble_internal.h"

#include "host_err.h"
#include "host_reports.h"
#include "host_test.h"

#define BOARD 0x1800
#define SVC_A 0x1900
#define SVC_B 0x1A00
#define CHR_A 0x2A00
#define CHR_B 0x2B00
#define CHR_C 0x2C00

#define BOTH (SYS_BLE_CHR_WRITE | SYS_BLE_CHR_NOTIFY)

void setUp(void) {
  static bool started;
  if (!started) {
    TEST_ASSERT_NULL(sys_ble_start(BOARD));
    started = true;
  }
  fake_ble_reset();
  host_reports_start();
}

void tearDown(void) {
  sys_ble_on_disconnect(g_ble.conn);
  g_fble.add_refused = g_fble.delete_refused = 0;
  err_free(sys_ble_service_remove(SVC_A));
  err_free(sys_ble_service_remove(SVC_B));
  sys_ble_apply();
  host_idle();
  host_reports_stop();
  TEST_ASSERT_NULL_MESSAGE(g_ble.services, "a service was left");
}

static void make(uint16_t svc, uint16_t chr) {
  TEST_ASSERT_NULL(sys_ble_service_create(svc, true));
  TEST_ASSERT_NULL(sys_ble_char_create(svc, chr, BOTH, 128, NULL));
}

static void apply(void) {
  sys_ble_apply();
  host_idle();
}

/** @brief Whether a client gets what is sent on a characteristic: its service is live with it. */
static bool reaches_a_client(uint16_t uuid) {
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 100));
  uint16_t handle = 0;
  for (const ble_svc_t* s = g_ble.services; s != NULL; s = s->next) {
    for (const ble_char_t* c = s->chars; c != NULL; c = c->next) {
      handle = c->uuid == uuid ? c->val_handle : handle;
    }
  }
  sys_ble_on_subscribe(handle, true);
  const int before = g_fble.notify_calls;
  TEST_ASSERT_NULL(sys_ble_send(uuid, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0}, 0, 0));
  host_idle();
  sys_ble_on_disconnect(g_ble.conn);
  return g_fble.notify_calls == before + 1;
}

/* ---- changes while NimBLE adds a service -------------------------------------------------------------------------- */

static void add_a_characteristic(void) {
  TEST_ASSERT_NULL(sys_ble_char_create(SVC_A, CHR_B, BOTH, 128, NULL));
  sys_ble_apply();
}

void test_characteristic_made_while_its_service_is_added_goes_live_with_the_next_apply(void) {
  make(SVC_A, CHR_A);
  g_fble.on_add = add_a_characteristic;

  apply();

  TEST_ASSERT_EQUAL_INT(2, g_fble.add_calls); /* without it, then with it */
  TEST_ASSERT_TRUE(reaches_a_client(CHR_A));
  TEST_ASSERT_TRUE(reaches_a_client(CHR_B));
}

static void remove_the_characteristic(void) {
  TEST_ASSERT_NULL(sys_ble_char_remove(CHR_A));
  sys_ble_apply();
}

void test_characteristic_removed_while_its_service_is_added_goes_with_the_next_apply(void) {
  make(SVC_A, CHR_A);
  TEST_ASSERT_NULL(sys_ble_char_create(SVC_A, CHR_B, BOTH, 128, NULL));
  g_fble.on_add = remove_the_characteristic;

  apply();

  TEST_ASSERT_EQUAL_INT(1, g_fble.delete_calls);
  TEST_ASSERT_EQUAL_INT(2, g_fble.add_calls);
  TEST_ASSERT_EQUAL_HEX16(CHR_B, g_ble.services->chars->uuid);
  TEST_ASSERT_NULL(g_ble.services->chars->next);
}

/* ---- a client that leaves for the new table ------------------------------------------------------------------------ */

void test_disconnect_puts_a_pending_table_live_at_once(void) {
  TEST_ASSERT_TRUE(sys_ble_on_connect(1, 100));
  make(SVC_A, CHR_A);
  sys_ble_apply();
  host_ms(CONFIG_SYS_BLE_APPLY_DELAY_MS / 2);
  TEST_ASSERT_EQUAL_INT(0, g_fble.add_calls); /* the answer goes out first */

  sys_ble_on_disconnect(1);
  host_idle();
  TEST_ASSERT_EQUAL_INT(1, g_fble.add_calls);
}

/* ---- a service NimBLE refuses ------------------------------------------------------------------------------------ */

void test_refused_service_does_not_keep_the_ones_after_it(void) {
  make(SVC_A, CHR_A);
  make(SVC_B, CHR_B);
  g_fble.add_refused = SVC_A;

  apply();

  TEST_ASSERT_TRUE(reaches_a_client(CHR_B));
  TEST_ASSERT_FALSE(reaches_a_client(CHR_A));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX16(SVC_A, HOST_REPORT_DATA(0, ERR_BLE_GATT)->uuid);
}

void test_refused_service_is_tried_again_until_it_works_and_reported_once(void) {
  make(SVC_A, CHR_A);
  g_fble.add_refused = SVC_A;
  apply();

  host_ms(CONFIG_SYS_BLE_APPLY_RETRY_MS - 10);
  TEST_ASSERT_EQUAL_INT(1, g_fble.add_calls);
  host_ms(20);
  TEST_ASSERT_EQUAL_INT(2, g_fble.add_calls);
  g_fble.add_refused = 0;
  host_ms(CONFIG_SYS_BLE_APPLY_RETRY_MS);
  TEST_ASSERT_EQUAL_INT(3, g_fble.add_calls);
  host_ms(2 * CONFIG_SYS_BLE_APPLY_RETRY_MS);

  TEST_ASSERT_EQUAL_INT(3, g_fble.add_calls); /* done */
  TEST_ASSERT_TRUE(reaches_a_client(CHR_A));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
}

void test_apply_reports_a_service_that_is_still_refused(void) {
  make(SVC_A, CHR_A);
  g_fble.add_refused = SVC_A;
  apply();

  apply();

  TEST_ASSERT_EQUAL_INT(2, g_fble.add_calls);
  TEST_ASSERT_EQUAL_UINT32(2, host_reports_count());
}

void test_service_made_again_waits_until_nimble_has_let_the_old_one_go(void) {
  make(SVC_A, CHR_A);
  apply();
  g_fble.delete_refused = SVC_A;
  TEST_ASSERT_NULL(sys_ble_service_remove(SVC_A));
  make(SVC_A, CHR_C);
  make(SVC_B, CHR_B);
  apply();
  TEST_ASSERT_TRUE(reaches_a_client(CHR_B));
  TEST_ASSERT_FALSE(reaches_a_client(CHR_C)); /* two services with one UUID: NimBLE would delete either */

  g_fble.delete_refused = 0;
  host_ms(CONFIG_SYS_BLE_APPLY_RETRY_MS + 10);

  TEST_ASSERT_TRUE(reaches_a_client(CHR_C));
}

/* ---- a characteristic that goes while a peer writes --------------------------------------------------------------- */

static void ignore(void* ctx, const uint8_t* data, uint32_t len) {
  (void)ctx, (void)data, (void)len;
}

void test_write_and_name_of_a_characteristic_that_is_gone(void) {
  TEST_ASSERT_NULL(sys_ble_service_create(SVC_A, true));
  TEST_ASSERT_NULL(sys_ble_char_create(SVC_A, CHR_A, BOTH, 128, "data"));
  TEST_ASSERT_NULL(sys_ble_hook(CHR_A, ignore, NULL, NULL));
  apply();
  char name[3];
  TEST_ASSERT_EQUAL_INT(0, sys_ble_on_write(CHR_A, (const uint8_t*)"x", 1));
  TEST_ASSERT_EQUAL_UINT32(3, sys_ble_char_name(CHR_A, name, sizeof name)); /* cut */
  TEST_ASSERT_EQUAL_MEMORY("dat", name, 3);

  TEST_ASSERT_NULL(sys_ble_char_remove(CHR_A));

  TEST_ASSERT_EQUAL_INT(3, sys_ble_on_write(CHR_A, (const uint8_t*)"x", 1)); /* write not permitted */
  TEST_ASSERT_EQUAL_UINT32(0, sys_ble_char_name(CHR_A, name, sizeof name));
}

static uint8_t s_kept[40];
static bool s_gone_in_hook;
static size_t s_blocks_before; /* heap blocks in the hook, before and after the sync: the TX queue is one */
static size_t s_blocks_after;

static void remover(void* arg) {
  (void)arg;
  err_free(sys_ble_char_remove(CHR_A));
  vTaskDelete(NULL);
}

/** @brief A hook during which the characteristic is removed and the table applied, before it reads its data. */
static void removed_under_way(void* ctx, const uint8_t* data, uint32_t len) {
  (void)ctx;
  if (data == NULL) {
    return;
  }
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(remover, "remover", 4096, NULL, 5, NULL));
  host_idle();
  s_blocks_before = host_heap_blocks();
  sys_ble_apply();
  host_idle();
  s_blocks_after = host_heap_blocks();
  s_gone_in_hook = g_ble.services->chars == NULL;
  memcpy(s_kept, data, len < sizeof s_kept ? len : sizeof s_kept);
}

void test_data_of_a_write_lasts_until_its_hook_returns(void) {
  uint8_t packet[41] = {LINK_PACKET_FIRST | LINK_PACKET_LAST};
  for (uint32_t i = 1; i < sizeof packet; i++) {
    packet[i] = (uint8_t)(0x80u + i);
  }
  TEST_ASSERT_NULL(sys_ble_service_create(SVC_A, true));
  TEST_ASSERT_NULL(sys_ble_char_create(SVC_A, CHR_A, BOTH | SYS_BLE_CHR_FRAMED, 128, NULL));
  TEST_ASSERT_NULL(sys_ble_hook(CHR_A, removed_under_way, NULL, NULL));
  apply();

  TEST_ASSERT_EQUAL_INT(0, sys_ble_on_write(CHR_A, packet, sizeof packet));
  host_idle();

  TEST_ASSERT_TRUE(s_gone_in_hook);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(packet + 1, s_kept, sizeof s_kept);
  TEST_ASSERT_EQUAL_size_t(s_blocks_before, s_blocks_after); /* taken out, and not freed yet */
  TEST_ASSERT_LESS_THAN_size_t(s_blocks_after, host_heap_blocks());
}
