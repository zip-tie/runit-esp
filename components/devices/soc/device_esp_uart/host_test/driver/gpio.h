/**
 * @file gpio.h
 * @brief The pin checks of ESP-IDF's GPIO driver for host tests: every pin of the chip is there.
 */
#pragma once

#define GPIO_IS_VALID_GPIO(pin)        ((pin) < 49)
#define GPIO_IS_VALID_OUTPUT_GPIO(pin) ((pin) < 49)
