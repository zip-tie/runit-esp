/**
 * @file test_led_effects.c
 * @brief The effects of an LED strip (led_effects.h) at chosen moments of their cycle.
 */
#include <string.h>

#include "host_test.h"

#include "../effects/led_effects.h"

#define LEDS 8u
#define HALF (LED_CYCLE / 2u)

static led_strip_rgbw_t s_led[LEDS];

/** @brief Draws an effect in white (red 200) at a moment. */
static void draw(led_effect_e effect, uint16_t count, uint32_t phase, uint32_t cycle) {
  const led_scene_t s = {.count = count, .phase = (uint16_t)phase, .cycle = cycle, .color = {.red = 200, .white = 100}};
  memset(s_led, 0xEE, sizeof s_led);
  led_effect_draw(effect, &s, s_led);
}

/** @brief The red of the LEDs. */
#define ASSERT_REDS(...)                                                      \
  do {                                                                        \
    const uint8_t want[] = {__VA_ARGS__};                                     \
    for (uint32_t i = 0; i < sizeof want; i++) {                              \
      TEST_ASSERT_EQUAL_UINT8(want[i], s_led[i].red);                           \
    }                                                                         \
  } while (0)

void test_every_effect_draws_the_whole_strip_at_any_length_and_moment(void) {
  uint8_t effects = 0;
  for (; led_effect_known(effects); effects++) {
    for (uint16_t count = 1; count <= LEDS; count++) {
      for (uint32_t phase = 0; phase < LED_CYCLE; phase += 4095u) {
        draw(effects, count, phase, 3);
        for (uint32_t i = 0; i < LEDS; i++) {
          const bool drawn = s_led[i].green != 0xEE || s_led[i].red != 0xEE || s_led[i].blue != 0xEE || s_led[i].white != 0xEE;
          TEST_ASSERT_EQUAL_INT(i < count, drawn);
        }
      }
    }
  }
  TEST_ASSERT_EQUAL_UINT8(LED_EFFECT_TWINKLE + 1, effects);
}

void test_blink_is_on_for_the_first_half(void) {
  draw(LED_EFFECT_BLINK, 2, HALF - 1u, 0);
  ASSERT_REDS(200, 200);
  draw(LED_EFFECT_BLINK, 2, HALF, 0);
  ASSERT_REDS(0, 0);
}

void test_breathe_is_brightest_in_the_middle(void) {
  draw(LED_EFFECT_BREATHE, 1, 0, 0);
  ASSERT_REDS(0);
  draw(LED_EFFECT_BREATHE, 1, HALF, 0);
  ASSERT_REDS(200);
  TEST_ASSERT_EQUAL_UINT8(100, s_led[0].white);
  draw(LED_EFFECT_BREATHE, 1, LED_CYCLE - 1u, 0);
  ASSERT_REDS(0);
}

void test_rainbow_moves_along_the_strip(void) {
  draw(LED_EFFECT_RAINBOW, 8, 0, 0);
  TEST_ASSERT_EQUAL_UINT8(255, s_led[0].red);
  const led_strip_rgbw_t second = s_led[1];
  draw(LED_EFFECT_RAINBOW, 8, LED_CYCLE / 8u, 0);
  TEST_ASSERT_EQUAL_UINT8(255, s_led[1].red);
  TEST_ASSERT_EQUAL_MEMORY(&second, &s_led[2], sizeof second);
}

void test_chase_runs_round(void) {
  draw(LED_EFFECT_CHASE, 8, LED_CYCLE / 2u, 0);
  ASSERT_REDS(0, 0, 0, 200, 200, 0, 0, 0);
  draw(LED_EFFECT_CHASE, 8, 0, 0);
  ASSERT_REDS(200, 0, 0, 0, 0, 0, 0, 200);
}

void test_scanner_leaves_its_tail_behind_it_both_ways(void) {
  const uint32_t step = LED_CYCLE / 14u + 1u;  // 8 LEDs: 14 steps there and back
  draw(LED_EFFECT_SCANNER, 8, 3u * step, 0);
  ASSERT_REDS(0, 0, 100, 200, 0, 0, 0, 0);
  draw(LED_EFFECT_SCANNER, 8, 7u * step, 0);
  ASSERT_REDS(0, 0, 0, 0, 0, 0, 100, 200);
  draw(LED_EFFECT_SCANNER, 8, 11u * step, 0);
  ASSERT_REDS(0, 0, 0, 200, 100, 0, 0, 0);
}

void test_twinkle_lights_others_in_each_cycle(void) {
  uint32_t lit[LEDS] = {0};
  uint32_t dark_ones = 0;
  for (uint32_t cycle = 0; cycle < 64u; cycle++) {
    draw(LED_EFFECT_TWINKLE, LEDS, HALF, cycle);
    for (uint32_t i = 0; i < LEDS; i++) {
      lit[i] += s_led[i].red > 0;
      dark_ones += s_led[i].red == 0;
    }
  }
  for (uint32_t i = 0; i < LEDS; i++) {
    TEST_ASSERT_GREATER_THAN_UINT32(2, lit[i]);  // each has its turns
  }
  TEST_ASSERT_GREATER_THAN_UINT32(64u * LEDS / 2u, dark_ones);  // and most are dark
}
