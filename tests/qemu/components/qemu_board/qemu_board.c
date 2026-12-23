/**
 * @file qemu_board.c
 * @brief What Espressif's QEMU lacks of the board, for the firmware's tests in it (tests/qemu/README.md). Each function
 * takes the place of the firmware's or ESP-IDF's own at link time (`--wrap`, CMakeLists.txt).
 *
 * ADC: its calibration waits for a conversion before app_main, and QEMU's ADC never ends one.
 * BLE: there is no radio and no controller. The board's GATT table is kept as on the board, with no client ever there.
 * Wi-Fi: the driver's start waits for the radio for ever, and the command that made it with it.
 */
#include "errors.h"
#include "esp_wifi.h"
#include "hal/adc_hal_common.h"
#include "host/ble_hs.h"

/** @brief The ADC's calibration code: none. */
uint32_t __wrap_adc_hal_self_calibration(adc_unit_t adc_n, adc_atten_t atten, bool internal_gnd) {
  (void)adc_n, (void)atten, (void)internal_gnd;
  return 0;
}

/** @brief Wi-Fi's driver: there is none, so a scan and a connect are refused at once. */
esp_err_t __wrap_esp_wifi_init(const wifi_init_config_t* config) {
  (void)config;
  return ESP_ERR_NOT_SUPPORTED;
}

/** @brief NimBLE's init: nothing is started. */
err_h __wrap_sys_ble_stack_init(uint16_t adv_service) {
  (void)adv_service;
  return NULL;
}

/** @brief A service of the boot: taken. */
err_h __wrap_sys_ble_stack_add_boot(struct ble_gatt_svc_def* svcs) {
  (void)svcs;
  return NULL;
}

/** @brief NimBLE's host task: not started. */
err_h __wrap_sys_ble_stack_run(void) {
  return NULL;
}

/** @brief A service made at run time: taken. */
err_h __wrap_sys_ble_stack_add(uint16_t uuid, struct ble_gatt_svc_def* svcs) {
  (void)uuid, (void)svcs;
  return NULL;
}

/** @brief A service removed at run time: gone. */
err_h __wrap_sys_ble_stack_delete(uint16_t uuid) {
  (void)uuid;
  return NULL;
}

/** @brief A notification: there is no connection to send it on. */
int __wrap_sys_ble_stack_notify(uint16_t conn, uint16_t val_handle, const uint8_t* data, uint32_t len, bool indicate) {
  (void)conn, (void)val_handle, (void)data, (void)len, (void)indicate;
  return BLE_HS_ENOTCONN;
}

/** @brief The end of a connection: there is none. */
int __wrap_sys_ble_stack_terminate(uint16_t conn) {
  (void)conn;
  return BLE_HS_ENOTCONN;
}
