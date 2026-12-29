/**
 * @file qemu_board.c
 * @brief What Espressif's QEMU lacks of the board, for the firmware's tests in it (tests/qemu/README.md). Each function
 * takes the place of the firmware's or ESP-IDF's own at link time (`--wrap`, CMakeLists.txt).
 *
 * ADC: its calibration waits for a conversion before app_main, and QEMU's ADC never ends one.
 * BLE: there is no radio and no controller. The board's GATT table is kept as on the board, with no client ever there.
 * Wi-Fi: the driver's start waits for the radio for ever, and the command that made it with it.
 * The ESP32's interrupts: a line that was raised stays so when its source is routed away from it, also over a restart (a byte
 * for the console while the board starts does it). Whoever gets the line next would have an interrupt without end.
 * The ESP32's cache lock: against this fault of revision 3 ESP-IDF lets the interrupt watchdog bark every 20 ms and answers it
 * by a register that QEMU does not have, so a computer busy that long looked like a "Cache error". QEMU has no such fault.
 */
#include "errors.h"
#include "esp_wifi.h"
#include "hal/adc_hal_common.h"
#include "host/ble_hs.h"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32
#include "esp_rom_sys.h"
#include "soc/dport_reg.h"
#include "soc/interrupts.h"
#include "soc/soc.h"
#include "soc/uart_reg.h"
#endif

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

#if CONFIG_IDF_TARGET_ESP32
/** @brief Whether the chip's caches can lock each other: not here. The interrupt watchdog then has its own time. */
bool __wrap_soc_has_cache_lock_bug(void) {
  return false;
}

void __real_esp_rom_route_intr_matrix(int cpu, uint32_t source, uint32_t line);

/** @brief Whether a source is routed to the line. */
static bool line_used(int cpu, uint32_t line) {
  const uint32_t map = cpu == 0 ? DPORT_PRO_MAC_INTR_MAP_REG : DPORT_APP_MAC_INTR_MAP_REG;
  for (uint32_t source = 0; source < ETS_MAX_INTR_SOURCE; source++) {
    if (DPORT_READ_PERI_REG(map + 4u * source) == line) {
      return true;
    }
  }
  return false;
}

/** @brief Routes an interrupt; a line nothing was routed to is let go of first. */
void __wrap_esp_rom_route_intr_matrix(int cpu, uint32_t source, uint32_t line) {
  if (line != ETS_INVALID_INUM && !line_used(cpu, line)) {
    // The line takes the level that UART2 tells at each write: it has no interrupt on, and the simulated hardware leaves it alone
    __real_esp_rom_route_intr_matrix(cpu, ETS_UART2_INTR_SOURCE, line);
    WRITE_PERI_REG(UART_INT_ENA_REG(2), 0);
    __real_esp_rom_route_intr_matrix(cpu, ETS_UART2_INTR_SOURCE, ETS_INVALID_INUM);
  }
  __real_esp_rom_route_intr_matrix(cpu, source, line);
}
#endif
