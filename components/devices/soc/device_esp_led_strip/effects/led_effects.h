/**
 * @file led_effects.h
 * @brief The effects of an LED strip (led_effect_e): each is a function that draws the whole strip as it is at one moment.
 *
 * An effect keeps nothing between two pictures: all it knows is in led_scene_t. So a late picture only skips ahead, a speed
 * changes at once, and an effect can be tested at any moment of its cycle. To add one:
 *   1. a member of led_effect_e, with its alias and description (device_esp_led_strip_ops.h);
 *   2. its function in led_effects.c;
 *   3. its row in the table there.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "device_esp_led_strip_ops.h"

/** @brief A whole cycle, as led_scene_t.phase counts it. */
#define LED_CYCLE 65536u

/** @brief The moment an effect draws. */
typedef struct {
  uint16_t count;          /**< LEDs of the strip, at least 1 */
  uint16_t phase;          /**< Where in the cycle, 0..LED_CYCLE - 1 */
  uint32_t cycle;          /**< Which cycle; wraps */
  led_strip_rgbw_t color;  /**< The effect's colour */
} led_scene_t;

/** @brief Whether there is an effect with this number. */
bool led_effect_known(led_effect_e effect);

/**
 * @brief Draws an effect.
 * @param[in]  effect A known effect (led_effect_e)
 * @param[in]  s      The moment
 * @param[out] out    The strip's `s->count` LEDs, all of them written
 */
void led_effect_draw(led_effect_e effect, const led_scene_t* s, led_strip_rgbw_t* out);

/** @brief A colour at `level` of 255 of its brightness. */
led_strip_rgbw_t led_dimmed(led_strip_rgbw_t color, uint8_t level);
