/**
 * @file fake_ble_stack.h
 * @brief Controls and spies for the fake sys_ble_stack in sys_ble host tests.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  int init_calls;
  int add_boot_calls;
  int run_calls;
  int add_calls;
  int delete_calls;
  int terminate_calls;
  uint16_t terminated;       /**< The connection of the last terminate */
  int hide_calls;            /**< Times the advertising was stopped for a client */
  int notify_calls;
  int notify_nomem_once;
  int notify_rc;             /**< What a notification gives; 0: taken */
  void (*on_notify)(void);   /**< Called at every notification, on the BLE task; NULL: nothing */
  void (*on_add)(void);      /**< Called once, while a service is being added; NULL: nothing */
  uint16_t add_refused;      /**< The service NimBLE does not add; 0: none */
  uint16_t delete_refused;   /**< The service NimBLE does not delete; 0: none */
  uint16_t next_handle;
  uint8_t notify_pkts[16][64];
  uint32_t notify_lens[16];
  bool notify_ind[16];
} fake_ble_t;

extern fake_ble_t g_fble;

void fake_ble_reset(void);
