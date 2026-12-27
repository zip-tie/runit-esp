/**
 * @file board_log_esp.c
 * @brief The board's log on ESP-IDF (board_log.h).
 */
#include "board_log.h"

#include <stdarg.h>
#include <stdio.h>

#include "esp_log.h"

void board_log(const char* format, ...) {
  char line[BOARD_LOG_LINE];
  va_list args;
  va_start(args, format);
  (void)vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  ESP_LOGI("driver", "%s", line);
}
