/**
 * @file fake_esp_wifi.h
 * @brief Controls and event-injection helpers for the fake ESP-IDF Wi-Fi driver in sys_wifi host tests.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_netif.h"
#include "esp_wifi.h"

typedef struct {
  int start_calls;
  int stop_calls;
  int connect_calls;
  int disconnect_calls;
  int scan_start_calls;
  int clear_ap_calls;
  esp_err_t start_rc;
  esp_err_t connect_rc;
  esp_err_t scan_start_rc;
  bool auto_sta_start;
  wifi_config_t last_cfg;
  wifi_ap_record_t scan_recs[20];
  int scan_rec_count;
  int scan_rec_pos;
} fake_wifi_t;

extern fake_wifi_t g_fwifi;

void fake_wifi_reset(void);
void fake_wifi_emit_wifi(int32_t id, void* data);
void fake_wifi_emit_ip(int32_t id, void* data);
