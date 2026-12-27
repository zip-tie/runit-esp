/**
 * @file esp_gpio_fast.c
 * @brief A pin written straight in its register (esp_gpio.h, "Fast"): what is too fast for the ops of the device.
 */
#include "esp_attr.h"
#include "esp_gpio.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"

void IRAM_ATTR esp_gpio_fast_low(void* pin) {
  gpio_ll_set_level(&GPIO, (gpio_num_t)(uintptr_t)pin, 0u);
}

void IRAM_ATTR esp_gpio_fast_high(void* pin) {
  gpio_ll_set_level(&GPIO, (gpio_num_t)(uintptr_t)pin, 1u);
}
