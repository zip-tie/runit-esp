/**
 * @file runit.c
 * @brief Firmware composition and boot sequence (runit.md): brings up NVS, modules, data-matrix wiring, the error sink
 * and the board's own devices and project.
 */

#include "runit.h"

#include <esp_log.h>
#include "board_id.h"
#include "board_mem.h"
#include "board_time.h"
#include "err_log.h"
#include "err_sink.h"
#include "kconfig/sys_actions.h"
#include "errors.h"
#include "nvs_store.h"
#include "package_store.h"
#include "router_queue.h"
#include "runit_connectivity.h"
#include "runit_ids.h"
#include "sys_actions.h"
#include "sys_board.h"
#include "sys_device.h"
#include "sys_device_policy.h"
#include "sys_event.h"
#include "sys_event_stream.h"
#include "sys_log.h"
#include "sys_device_remote.h"
#include "sys_session.h"
#include "sys_system.h"
#include "sys_update.h"
#include "sys_watch.h"
#include "vm_retain.h"

/** @brief Log tag for boot messages. */
#define TAG __FILE_NAME__

/**
 * @brief Error sink callback: runs the device policy on every reported chain, logs it and forwards it to remote-device
 * peers, reporting any policy response as well.
 * @param[in] chain Reported error chain.
 * @param[in] cmd   Originating command context, or NULL.
 */
static void error_sink(err_h chain, const cmd_req_t* cmd) {
  err_h response = sys_device_policy_handle(chain);
  sys_log_report(chain, cmd);
  sys_device_remote_on_error(chain, cmd);
  if (response != NULL) {
    err_log(response);
    sys_log_report(response, NULL);
    err_free(response);
  }
}

void runit_start(void) {
  board_time_start();
  ESP_LOGI(TAG, "runIT rework: up, uptime %llu ms", (unsigned long long)board_time_now_ms());
  // The store's partitions: "nvs" (identity, retained values) and the project's (records, the profile's JSON). An erased
  // one is reported once the error sink runs, so the log keeps it for the app.
  err_h nvs_err = nvs_store_init("nvs");
  err_h project_err = nvs_store_init(CONFIG_SYS_ACTIONS_PARTITION);
  err_h package_err = package_store_start();  // before any command can come and any device is made
  err_report(board_id_init());
  err_report(sys_actions_init());
  err_report(sys_board_init());
  // The modules' ports before the links to them (the router's, the VM's and the others' are up before app_main).
  err_report(sys_log_init());
  err_report(vm_retain_init());
  err_h way_errs[RUNIT_WAY_COUNT];
  const bool reachable = runit_data_matrix_setup(way_errs);
  err_set_sink(error_sink);
  // The GPIO before any report: a critical one puts the board into the safe state, where nothing is created.
  err_report(sys_device_create_system(RUNIT_DEV_GPIO, RUNIT_DEV_TYPE_GPIO, NULL, 0u));
  err_report(nvs_err);
  err_report(project_err);
  err_report(package_err);
  for (uint32_t i = 0; i < RUNIT_WAY_COUNT; i++) {
    err_report(way_errs[i]);
  }
  err_report(sys_board_boot_guard());
  if (reachable) {
    err_report(sys_board_boot());          // the profile's devices, after the board's own: its frames name the GPIO's pins
    err_report(sys_board_boot_project());  // the stored project: settings (USB-PD, log, power) and project devices/start commands
    err_report(sys_system_tell_started());
  } else {
    ESP_LOGE(TAG, "neither the console nor BLE is up: the profile and the project are not started");
  }
  // The RAM left once the board's modules are up; the boot records run after it (Wi-Fi and MQTT log what they take).
  ESP_LOGI(TAG, "started: internal heap %u B free (largest block %u B), PSRAM %u B free",
           (unsigned)board_mem_free_size(BOARD_MEM_INTERNAL),
           (unsigned)board_mem_largest_free(BOARD_MEM_INTERNAL),
           (unsigned)board_mem_free_size(BOARD_MEM_SPIRAM));
  sys_update_settle(reachable);  // last: it waits while a new firmware shows that it works
}
