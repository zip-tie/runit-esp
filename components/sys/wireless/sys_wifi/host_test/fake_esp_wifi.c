/**
 * @file fake_esp_wifi.c
 * @brief Fake ESP-IDF Wi-Fi, netif, and event loop implementation for sys_wifi host tests.
 */
#include <string.h>

#include "fake_esp_wifi.h"

const char* const WIFI_EVENT = "WIFI_EVENT";
const char* const IP_EVENT = "IP_EVENT";

fake_wifi_t g_fwifi;

static int s_dummy_netif;
static esp_event_handler_t s_wifi_cb;
static void* s_wifi_arg;
static esp_event_handler_t s_ip_cb;
static void* s_ip_arg;

void fake_wifi_reset(void) {
  memset(&g_fwifi, 0, sizeof g_fwifi);
  g_fwifi.auto_sta_start = true;
}

void fake_wifi_emit_wifi(int32_t id, void* data) {
  if (s_wifi_cb != NULL) {
    s_wifi_cb(s_wifi_arg, WIFI_EVENT, id, data);
  }
}

void fake_wifi_emit_ip(int32_t id, void* data) {
  if (s_ip_cb != NULL) {
    s_ip_cb(s_ip_arg, IP_EVENT, id, data);
  }
}

esp_err_t esp_event_loop_create_default(void) {
  return ESP_OK;
}

esp_err_t esp_event_handler_instance_register(esp_event_base_t base, int32_t id, esp_event_handler_t handler,
                                              void* arg, esp_event_handler_instance_t* instance) {
  (void)id, (void)instance;
  if (base == WIFI_EVENT) {
    s_wifi_cb = handler;
    s_wifi_arg = arg;
  } else if (base == IP_EVENT) {
    s_ip_cb = handler;
    s_ip_arg = arg;
  }
  return ESP_OK;
}

esp_err_t esp_netif_init(void) {
  return ESP_OK;
}

esp_netif_t* esp_netif_create_default_wifi_sta(void) {
  return (esp_netif_t*)&s_dummy_netif;
}

esp_err_t esp_wifi_init(const wifi_init_config_t* config) {
  (void)config;
  return ESP_OK;
}

esp_err_t esp_wifi_deinit(void) {
  return ESP_OK;
}

esp_err_t esp_wifi_set_storage(wifi_storage_t storage) {
  (void)storage;
  return ESP_OK;
}

esp_err_t esp_wifi_set_mode(wifi_mode_t mode) {
  (void)mode;
  return ESP_OK;
}

esp_err_t esp_wifi_set_config(wifi_interface_t iface, wifi_config_t* conf) {
  (void)iface;
  g_fwifi.last_cfg = *conf;
  return ESP_OK;
}

esp_err_t esp_wifi_start(void) {
  g_fwifi.start_calls++;
  if (g_fwifi.start_rc != ESP_OK) {
    return g_fwifi.start_rc;
  }
  if (g_fwifi.auto_sta_start) {
    fake_wifi_emit_wifi(WIFI_EVENT_STA_START, NULL);
  }
  return ESP_OK;
}

esp_err_t esp_wifi_stop(void) {
  g_fwifi.stop_calls++;
  return ESP_OK;
}

esp_err_t esp_wifi_connect(void) {
  g_fwifi.connect_calls++;
  return g_fwifi.connect_rc;
}

esp_err_t esp_wifi_disconnect(void) {
  g_fwifi.disconnect_calls++;
  return ESP_OK;
}

esp_err_t esp_wifi_scan_start(const void* config, bool block) {
  (void)config, (void)block;
  g_fwifi.scan_start_calls++;
  return g_fwifi.scan_start_rc;
}

esp_err_t esp_wifi_scan_get_ap_record(wifi_ap_record_t* ap_info) {
  if (g_fwifi.scan_rec_pos >= g_fwifi.scan_rec_count) {
    return ESP_FAIL;
  }
  *ap_info = g_fwifi.scan_recs[g_fwifi.scan_rec_pos++];
  return ESP_OK;
}

esp_err_t esp_wifi_clear_ap_list(void) {
  g_fwifi.clear_ap_calls++;
  return ESP_OK;
}
