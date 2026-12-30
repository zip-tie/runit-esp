/**
 * @file test_board.c
 * @brief Host tests of sys_board (sys_board.c, router/sys_board_router.c): board/project boot replay order and
 *        missing-record skipping via real sys_actions + router_queue, error propagation, and router JSON CRUD ops.
 */
#include <string.h>

#include "fake_nvs.h"
#include "kconfig/sys_actions.h"
#include "kconfig/sys_board.h"
#include "nvs_store.h"
#include "router.h"
#include "router_table.h"
#include "sys_actions.h"
#include "sys_board.h"
#include "sys_board_router.h"

#include "host_freertos.h"
#include "host_platform.h"
#include "host_test.h"

#define BT_KEY 0x7Cu

#define BT_OPERATIONS(X, P) X(P, OP_MARK, 0x01, cmd_none_t, uint8_t, 0)
CMD_TABLE_DECLARE(BT)

static uint8_t s_marks[8];
static uint32_t s_mark_count;

ROUTER_WRITE(BT, OP_MARK) {
  (void)c, (void)out;
  if (s_mark_count < sizeof s_marks) {
    s_marks[s_mark_count] = *args;
  }
  s_mark_count++;
  return NULL;
}

static const router_op_t k_bt_ops[] = {
    ROUTER_ENTRY_W(BT, OP_MARK),
};
ROUTER_MODULE(static bt_router, k_bt_ops)
ROUTER_MODULE_REGISTER(BT_KEY, bt_router)

static uint8_t s_ans[128];
static uint32_t s_ans_len;

static err_h route_board(cmd_dir_e dir, uint8_t op, const void* args, uint32_t len) {
  uint8_t req[64] = {MODULE_ID_BOARD, dir, op};
  if (len > 0) {
    memcpy(req + 3, args, len);
  }
  cmd_out_t out = {.data = s_ans, .cap = sizeof s_ans, .len = 0};
  const err_h e = router_route((cmd_in_t){req, 3u + len}, &out);
  s_ans_len = out.len;
  return e;
}

static void store_mark(uint32_t id, uint8_t mark) {
  const uint8_t img[] = {4, 0, BT_KEY, CMD_DIR_WRITE, BT_OP_MARK, mark};
  TEST_ASSERT_NULL(sys_actions_set(id, img, sizeof img));
}

/** @brief Stores record `id` as bytes no frame fits in: ERR_ACTION_BAD_FRAME when it is read. */
static void store_corrupt(uint32_t id) {
  nvs_store_ns_t ns;
  TEST_ASSERT_NULL(nvs_store_open(CONFIG_SYS_ACTIONS_PARTITION, "actions", &ns));
  const uint8_t corrupt[] = {1, 0};
  char key[10];
  snprintf(key, sizeof key, "a%08lx", (unsigned long)id);
  TEST_ASSERT_NULL(nvs_store_set(ns, key, corrupt, sizeof corrupt));
}

/** @brief A start of the board after a reset for `reason`. @return Whether it holds records back */
static bool start_after(esp_reset_reason_t reason) {
  host_reset_reason_set(reason);
  err_h e = sys_board_boot_guard();
  const bool held = e != NULL;
  if (held) {
    TEST_ASSERT_EQUAL_HEX32(ERR_BOARD_BOOT_LOOP, err_tag(e));
  }
  err_free(e);
  return held;
}

/** @brief Stores every boot record, runs the boot and gives how many of them ran. */
static uint32_t boot_all(void) {
  store_mark(SYS_ACTIONS_ID_BOARD, 0x10);
  store_mark(SYS_ACTIONS_ID_WIFI, 0x21);
  store_mark(SYS_ACTIONS_ID_MQTT, 0x22);
  store_mark(SYS_ACTIONS_ID_LINKS, 0x23);
  store_mark(SYS_ACTIONS_ID_PROJECT, 0x24);
  s_mark_count = 0;
  TEST_ASSERT_NULL(sys_board_boot());
  TEST_ASSERT_NULL(sys_board_boot_project());
  host_idle();
  return s_mark_count;
}

void setUp(void) {
  fake_nvs_reset();
  TEST_ASSERT_NULL(nvs_store_init(CONFIG_SYS_ACTIONS_PARTITION));
  TEST_ASSERT_NULL(sys_actions_init());
  TEST_ASSERT_NULL(sys_board_init());
  s_mark_count = 0;
}

void tearDown(void) {
  start_after(ESP_RST_POWERON);  // the count does not reach the next test
}

void test_boot_and_boot_project_skip_missing_and_replay_in_order(void) {
  /* Nothing stored -> both succeed without injecting anything. */
  TEST_ASSERT_NULL(sys_board_boot());
  TEST_ASSERT_NULL(sys_board_boot_project());
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_mark_count);

  /* Board record present -> replayed by sys_board_boot(). */
  store_mark(SYS_ACTIONS_ID_BOARD, 0x10);
  TEST_ASSERT_NULL(sys_board_boot());
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_mark_count);
  TEST_ASSERT_EQUAL_HEX8(0x10, s_marks[0]);

  /* Project records present -> replayed in WIFI, MQTT, LINKS, PROJECT order. */
  s_mark_count = 0;
  store_mark(SYS_ACTIONS_ID_WIFI, 0x21);
  store_mark(SYS_ACTIONS_ID_MQTT, 0x22);
  store_mark(SYS_ACTIONS_ID_LINKS, 0x23);
  store_mark(SYS_ACTIONS_ID_PROJECT, 0x24);
  TEST_ASSERT_NULL(sys_board_boot_project());
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(4, s_mark_count);
  TEST_ASSERT_EQUAL_HEX8(0x21, s_marks[0]);
  TEST_ASSERT_EQUAL_HEX8(0x22, s_marks[1]);
  TEST_ASSERT_EQUAL_HEX8(0x23, s_marks[2]);
  TEST_ASSERT_EQUAL_HEX8(0x24, s_marks[3]);
}

void test_boot_propagates_non_not_found_errors(void) {
  store_corrupt(SYS_ACTIONS_ID_WIFI);

  err_h e = sys_board_boot_project();
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_ACTION_BAD_FRAME, err_tag(e));
  err_free(e);
}

void test_a_record_that_cannot_be_queued_holds_up_none_after_it(void) {
  store_mark(SYS_ACTIONS_ID_MQTT, 0x22);
  store_mark(SYS_ACTIONS_ID_LINKS, 0x23);
  store_mark(SYS_ACTIONS_ID_PROJECT, 0x24);
  store_corrupt(SYS_ACTIONS_ID_WIFI);

  err_h e = sys_board_boot_project();
  host_idle();

  TEST_ASSERT_EQUAL_HEX32(ERR_ACTION_BAD_FRAME, err_tag(e));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(3, s_mark_count);
  TEST_ASSERT_EQUAL_HEX8(0x22, s_marks[0]);
  TEST_ASSERT_EQUAL_HEX8(0x23, s_marks[1]);
  TEST_ASSERT_EQUAL_HEX8(0x24, s_marks[2]);
}

void test_router_json_append_info_read_and_erase(void) {
  uint8_t p1[4 + 5] = {0};
  memcpy(p1 + 4, "{\"a\":", 5);
  TEST_ASSERT_NULL(route_board(CMD_DIR_WRITE, BOARD_OP_JSON_APPEND, p1, sizeof p1));

  uint8_t p2[4 + 2] = {5, 0, 0, 0, '1', '}'};
  TEST_ASSERT_NULL(route_board(CMD_DIR_WRITE, BOARD_OP_JSON_APPEND, p2, sizeof p2));

  TEST_ASSERT_NULL(route_board(CMD_DIR_READ, BOARD_OP_JSON_INFO, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(sizeof(nvs_store_json_info_t), s_ans_len);
  nvs_store_json_info_t info;
  memcpy(&info, s_ans, sizeof info);
  TEST_ASSERT_EQUAL_UINT32(7, info.bytes);
  TEST_ASSERT_EQUAL_UINT16(2, info.chunks);

  sys_board_read_args_t rd = {.chunk = 0};
  TEST_ASSERT_NULL(route_board(CMD_DIR_READ, BOARD_OP_JSON_READ, &rd, sizeof rd));
  TEST_ASSERT_EQUAL_UINT32(5, s_ans_len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY("{\"a\":", s_ans, 5);

  rd.chunk = 1;
  TEST_ASSERT_NULL(route_board(CMD_DIR_READ, BOARD_OP_JSON_READ, &rd, sizeof rd));
  TEST_ASSERT_EQUAL_UINT32(2, s_ans_len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY("1}", s_ans, 2);

  TEST_ASSERT_NULL(route_board(CMD_DIR_WRITE, BOARD_OP_JSON_ERASE, NULL, 0));
  TEST_ASSERT_NULL(route_board(CMD_DIR_READ, BOARD_OP_JSON_INFO, NULL, 0));
  memcpy(&info, s_ans, sizeof info);
  TEST_ASSERT_EQUAL_UINT32(0, info.bytes);
  TEST_ASSERT_EQUAL_UINT16(0, info.chunks);
}

/* ---- boot loop --------------------------------------------------------------------------------------------------- */

void test_three_crashes_in_a_row_hold_the_project_back_and_leave_the_network(void) {
  TEST_ASSERT_FALSE(start_after(ESP_RST_PANIC));
  TEST_ASSERT_FALSE(start_after(ESP_RST_TASK_WDT));
  TEST_ASSERT_EQUAL_UINT32(5, boot_all());

  TEST_ASSERT_TRUE(start_after(ESP_RST_BROWNOUT));

  TEST_ASSERT_EQUAL_UINT32(2, boot_all());
  TEST_ASSERT_EQUAL_HEX8(0x21, s_marks[0]);
  TEST_ASSERT_EQUAL_HEX8(0x22, s_marks[1]);
}

void test_six_crashes_in_a_row_hold_everything_stored_back(void) {
  for (uint32_t i = 0; i < 6; i++) {
    (void)start_after(ESP_RST_PANIC);
  }
  TEST_ASSERT_EQUAL_UINT32(0, boot_all());
}

void test_a_restart_that_was_asked_for_starts_the_count_again(void) {
  (void)start_after(ESP_RST_PANIC);
  (void)start_after(ESP_RST_PANIC);
  TEST_ASSERT_FALSE(start_after(ESP_RST_SW));
  TEST_ASSERT_FALSE(start_after(ESP_RST_PANIC));
  TEST_ASSERT_EQUAL_UINT32(5, boot_all());
}

void test_a_start_that_lasts_clears_the_count_but_not_what_it_held_back(void) {
  for (uint32_t i = 0; i < 3; i++) {
    (void)start_after(ESP_RST_PANIC);
  }
  host_ms(CONFIG_SYS_BOARD_STABLE_S * 1000u);
  TEST_ASSERT_EQUAL_UINT32(2, boot_all());
  TEST_ASSERT_FALSE(start_after(ESP_RST_PANIC));
}
