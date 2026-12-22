/**
 * @file esp_netif.h
 * @brief Fake ESP-IDF netif header for sys_wifi host tests.
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_event.h"

typedef struct esp_netif_s esp_netif_t;

typedef struct {
  uint32_t addr;
} esp_ip4_addr_t;

typedef struct {
  esp_ip4_addr_t ip;
} esp_netif_ip_info_t;

typedef struct {
  esp_netif_ip_info_t ip_info;
} ip_event_got_ip_t;

#define IPSTR          "%u.%u.%u.%u"
#define IP2STR(ipaddr) (unsigned)((ipaddr)->addr & 0xFFu), (unsigned)(((ipaddr)->addr >> 8) & 0xFFu), \
                       (unsigned)(((ipaddr)->addr >> 16) & 0xFFu), (unsigned)(((ipaddr)->addr >> 24) & 0xFFu)

extern const char* const IP_EVENT;

enum {
  IP_EVENT_STA_GOT_IP = 0,
  IP_EVENT_STA_LOST_IP = 1,
};

esp_err_t esp_netif_init(void);
esp_netif_t* esp_netif_create_default_wifi_sta(void);
