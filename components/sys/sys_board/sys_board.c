/**
 * @file sys_board.c
 * @brief Board profile storage and boot replay (sys_board.h): opens the board JSON file and queues boot records.
 */

#include "sys_board.h"

#include <string.h>

#include "board_timer.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "kconfig/sys_actions.h"
#include "router_queue.h"
#include "sys_actions.h"
#include "sys_actions_router.h"
#include "sys_board_internal.h"
#include "sys_board_router.h"

ERR_MODULE_DEFINE(MODULE_ID_BOARD, ERR_SYS_BOARD_MAP)

/** @brief NVS namespace holding the board profile JSON. */
#define JSON_NAMESPACE "board"

/** @brief Handle to the board's stored JSON descriptor. */
static nvs_store_json_t s_json;

/** @brief Crashes in a row from which the profile, the links and the project are held back. */
#define HOLD_PROJECT 3u
/** @brief Crashes in a row from which the Wi-Fi and MQTT records are held back too. */
#define HOLD_ALL 6u
/** @brief A start that lasts this long is a good one: the crashes before it no longer count. */
#define STABLE_MS 30000u
/** @brief Marks s_crashes as written by this firmware: the memory holds anything after a power-on. */
#define CRASHES_MAGIC 0xB007C0DEu

/** @brief The crashes in a row, in memory a reset leaves as it is. */
static RTC_NOINIT_ATTR struct {
  uint32_t magic;  /**< CRASHES_MAGIC, else count means nothing */
  uint32_t count;  /**< Starts in a row that ended in a crash */
} s_crashes;

/** @brief The crashes counted at this start (0 until sys_board_boot_guard): what is held back does not change later. */
static uint32_t s_held;

/** @brief The start lasted. */
static void on_stable(void* ctx) {
  (void)ctx;
  s_crashes.count = 0;
}

/** @brief Runs on_stable once, STABLE_MS after the guard. */
static board_timer_t s_stable = BOARD_TIMER(on_stable, NULL);

/** @brief Whether the last start ended in a crash, not in a restart someone asked for or a power-on. */
static bool crashed(void) {
  switch (esp_reset_reason()) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
    case ESP_RST_BROWNOUT:
    case ESP_RST_PWR_GLITCH:
    case ESP_RST_CPU_LOCKUP:
      return true;
    default:
      return false;
  }
}

err_h sys_board_boot_guard(void) {
  const uint32_t before = s_crashes.magic == CRASHES_MAGIC ? s_crashes.count : 0u;
  s_held = !crashed() ? 0u : before < UINT8_MAX ? before + 1u : before;
  s_crashes.magic = CRASHES_MAGIC;
  s_crashes.count = s_held;
  board_timer_once(&s_stable, STABLE_MS);
  ERR_CHECK(s_held < HOLD_PROJECT, ERR_BOARD_BOOT_LOOP, .resets = (uint8_t)s_held);
  return NULL;
}

err_h sys_board_init(void) {
  return nvs_store_json_open(&s_json, CONFIG_SYS_ACTIONS_PARTITION, JSON_NAMESPACE);
}

nvs_store_json_t* sys_board_json(void) {
  return &s_json;
}

/**
 * @brief Queues a RUN_ALL of stored record `id` on the router if it exists in NVS.
 * @param[in] id Action record ID to replay.
 * @return NULL if queued or not yet stored, or the info/inject error.
 */
static err_h boot_record(uint32_t id) {
  sys_actions_info_t info;
  err_h err = sys_actions_info(id, &info);
  if (err != NULL && err_root_tag(err) == ERR_ACTION_NOT_FOUND) {
    err_free(err);
    return NULL;  // record not stored yet: nothing to replay
  }
  ERR_TRY(err);
  uint8_t req[3 + sizeof(id)] = {MODULE_ID_ACTIONS, CMD_DIR_WRITE, ACTIONS_OP_RUN_ALL};
  memcpy(req + 3, &id, sizeof(id));
  return router_inject((cmd_in_t){req, sizeof(req)}, 0, NULL, NULL);
}

err_h sys_board_boot(void) {
  return s_held < HOLD_PROJECT ? boot_record(SYS_ACTIONS_ID_BOARD) : NULL;
}

err_h sys_board_boot_project(void) {
  err_h err = NULL;
  if (s_held < HOLD_ALL) {
    ERR_KEEP_FIRST(err, boot_record(SYS_ACTIONS_ID_WIFI));
    ERR_KEEP_FIRST(err, boot_record(SYS_ACTIONS_ID_MQTT));
  }
  if (s_held < HOLD_PROJECT) {
    ERR_KEEP_FIRST(err, boot_record(SYS_ACTIONS_ID_LINKS));
    ERR_KEEP_FIRST(err, boot_record(SYS_ACTIONS_ID_PROJECT));
  }
  return err;
}
