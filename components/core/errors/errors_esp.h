/**
 * @file errors_esp.h
 * @brief ESP-IDF error conversion helpers (ERR_ESP / ERR_TRY_ESP): kept out of errors.h so platform-independent
 * modules and device drivers do not pull in esp_err.h.
 */

#pragma once

#include "esp_err.h"
#include "errors.h"

/**
 * @brief Converts an ESP-IDF call result: NULL on ESP_OK, otherwise a new
 * ERR_ESP_ERR node with the esp_err_t code.
 * @usage err_h e = ERR_ESP(gpio_set_level(pin, 1));
 */
#define ERR_ESP(esp_call)                                                       \
  ({                                                                            \
    esp_err_t _err_esp_rc_ = esp_call;                                          \
    _err_esp_rc_ == ESP_OK ? NULL : ERR_NEW(ERR_ESP_ERR, .code = _err_esp_rc_); \
  })

/**
 * @brief ERR_TRY for an ESP-IDF call.
 * @usage ERR_TRY_ESP(i2c_master_transmit(h, buf, len, MSEC(10)));
 */
#define ERR_TRY_ESP(esp_call) ERR_TRY(ERR_ESP(esp_call))
