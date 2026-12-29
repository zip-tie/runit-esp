/**
 * @file fake_rmt.h
 * @brief The RMT of an ESP32-S3 with LEDs on its pins: 4 transmit channels, DMA on the last one only, and what the LEDs read
 *        from the pulses. A picture stays on its way until the test ends it.
 */
#pragma once

#include "driver/rmt_tx.h"
#include "kconfig/device_esp_led_strip.h"

/** @brief Room for the longest strip, four bytes an LED, and for more than that, which a test then sees. */
#define FAKE_RMT_BYTES (4u * CONFIG_ESP_LED_STRIP_LEDS_MAX + 100u)

/** @brief The LEDs on a GPIO, as they read the line. */
typedef struct {
  bool open;                     /**< A channel drives the pin */
  bool dma;                      /**< It is the one with DMA */
  bool sending;                  /**< A picture is on its way */
  uint32_t pictures;             /**< Pictures that began */
  uint32_t bytes;                /**< Of the last one */
  uint8_t data[FAKE_RMT_BYTES];  /**< Its bytes */
} fake_leds_t;

/** @brief The LEDs on `gpio`; a test's GPIOs are 0..7. */
extern fake_leds_t g_leds[8];

/** @brief A picture is out as soon as it is sent (true, as after fake_rmt_reset), or stays on its way. */
extern bool g_rmt_quick;

/** @brief The picture on its way is out: the interrupt at its end. */
void fake_rmt_end(uint8_t gpio);

/** @brief Starts anew; every channel must have been given back. */
void fake_rmt_reset(void);
