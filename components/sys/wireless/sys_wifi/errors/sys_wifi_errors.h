/**
 * @file sys_wifi_errors.h
 * @brief Error definitions for the Wi-Fi station (MODULE_ID_WIFI).
 *
 * Declared via X-Macros for automatic generation of enum tags, packed payload
 * types, compile-time assertions, duplicate ID checks, and logger metadata.
 */

#pragma once

#include "errors.h"
#include "sys_wifi_id.h"

/**
 * @brief The Wi-Fi station's error map: one X-Macro row per error (tag, ID, severity, payload).
 * @param X Called once per row with (M, tag, ID, severity, payload).
 * @param M The map's first argument, passed through to X.
 */
#define ERR_SYS_WIFI_MAP(X, M)                                                                                        \
  X(M, ERR_WIFI_BAD_ARG,       1, ERR_SEV_HIGH,   {}) /* NULL pointer, empty SSID, or invalid parameter */            \
  X(M, ERR_WIFI_BAD_STATE,     2, ERR_SEV_HIGH,   { uint8_t state; }) /* connect with no network set */               \
  X(M, ERR_WIFI_NO_MEM,        3, ERR_SEV_HIGH,   {}) /* the station's network interface not created */               \
  X(M, ERR_WIFI_HW,            4, ERR_SEV_HIGH,   { int32_t esp_err; }) /* ESP-IDF Wi-Fi driver call failed */        \
  X(M, ERR_WIFI_BUF_TOO_SMALL, 7, ERR_SEV_MEDIUM, { uint32_t needed_len; uint32_t buffer_len; })

ERR_TAGS_DECLARE(MODULE_ID_WIFI, ERR_SYS_WIFI_MAP)
