/**
 * @file esp_wifi.h
 * @brief Fake ESP-IDF Wi-Fi driver header for sys_wifi host tests.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_event.h"

extern const char* const WIFI_EVENT;

enum {
  WIFI_EVENT_SCAN_DONE = 1,
  WIFI_EVENT_STA_START = 2,
  WIFI_EVENT_STA_DISCONNECTED = 5,
};

enum {
  WIFI_REASON_AUTH_EXPIRE = 2,
  WIFI_REASON_ASSOC_LEAVE = 8,
  WIFI_REASON_STA_LEAVING = 36,
  WIFI_REASON_NO_AP_FOUND = 201,
};

typedef enum {
  WIFI_AUTH_OPEN = 0,
  WIFI_AUTH_WPA_PSK = 2,
  WIFI_AUTH_WPA2_PSK = 3,
} wifi_auth_mode_t;

typedef enum {
  WIFI_STORAGE_FLASH = 0,
  WIFI_STORAGE_RAM = 1,
} wifi_storage_t;

typedef enum {
  WIFI_MODE_NULL = 0,
  WIFI_MODE_STA = 1,
} wifi_mode_t;

typedef enum {
  WIFI_IF_STA = 0,
} wifi_interface_t;

typedef struct {
  int dummy;
} wifi_init_config_t;

#define WIFI_INIT_CONFIG_DEFAULT() \
  { .dummy = 1 }

typedef struct {
  uint8_t ssid[32];
  uint8_t password[64];
  struct {
    wifi_auth_mode_t authmode;
  } threshold;
} wifi_sta_config_t;

typedef union {
  wifi_sta_config_t sta;
} wifi_config_t;

typedef struct {
  uint8_t ssid[33];
  int8_t rssi;
  wifi_auth_mode_t authmode;
} wifi_ap_record_t;

typedef struct {
  uint8_t reason;
} wifi_event_sta_disconnected_t;

esp_err_t esp_wifi_init(const wifi_init_config_t* config);
esp_err_t esp_wifi_deinit(void);
esp_err_t esp_wifi_set_storage(wifi_storage_t storage);
esp_err_t esp_wifi_set_mode(wifi_mode_t mode);
esp_err_t esp_wifi_set_config(wifi_interface_t iface, wifi_config_t* conf);
esp_err_t esp_wifi_start(void);
esp_err_t esp_wifi_stop(void);
esp_err_t esp_wifi_connect(void);
esp_err_t esp_wifi_disconnect(void);
esp_err_t esp_wifi_scan_start(const void* config, bool block);
esp_err_t esp_wifi_scan_get_ap_record(wifi_ap_record_t* ap_info);
esp_err_t esp_wifi_clear_ap_list(void);
