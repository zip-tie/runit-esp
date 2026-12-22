/**
 * @file fake_usb.c
 * @brief The fake USB-Serial-JTAG (fake_usb.h).
 */
#include "fake_usb.h"

#include <string.h>

#include "driver/usb_serial_jtag.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "host_test.h"

fake_usb_t g_usb;

esp_err_t usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t* config) {
  (void)config;
  g_usb.installed = true;
  return ESP_OK;
}

bool usb_serial_jtag_is_driver_installed(void) {
  return g_usb.installed;
}

bool usb_serial_jtag_is_connected(void) {
  return g_usb.connected;
}

int usb_serial_jtag_read_bytes(void* buf, uint32_t length, uint32_t ticks_to_wait) {
  (void)buf, (void)length, (void)ticks_to_wait;
  return 0;
}

int usb_serial_jtag_write_bytes(const void* src, size_t size, uint32_t ticks_to_wait) {
  if (g_usb.stuck) {
    vTaskDelay(ticks_to_wait);  // first-ok: the driver blocks its caller, in the simulated time
    return 0;
  }
  if (g_usb.got_len + size > sizeof g_usb.got) {
    host_fail("fake USB: more than the test can hold");
  }
  memcpy(g_usb.got + g_usb.got_len, src, size);
  g_usb.got_len += (uint32_t)size;
  return (int)size;
}
