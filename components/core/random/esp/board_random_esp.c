/**
 * @file board_random_esp.c
 * @brief The board's random number generator on ESP-IDF (board_random.h): hardware RNG via esp_random().
 */

#include "board_random.h"

#include "esp_random.h"

uint32_t board_random_u32(void) {
  return esp_random();
}
