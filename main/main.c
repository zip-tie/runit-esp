/**
 * @file main.c
 * @brief Firmware entry point: starts runIT.
 */

#include "runit.h"

/** @brief ESP-IDF entry point: starts runIT and returns, so ESP-IDF deletes the main task and frees its stack. */
void app_main(void) {
  runit_start();
}
