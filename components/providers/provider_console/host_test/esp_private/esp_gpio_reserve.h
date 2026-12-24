/**
 * @file esp_gpio_reserve.h
 * @brief ESP-IDF's table of the pins that native peripherals hold, for host tests: test_console.c keeps the mask.
 */
#pragma once

#include <stdint.h>

/**
 * @brief Reserves pins.
 * @param gpio_mask A bit for each pin
 * @return The pins that were reserved before
 */
uint64_t esp_gpio_reserve(uint64_t gpio_mask);
