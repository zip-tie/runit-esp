/**
 * @file led_effects.c
 * @brief The effects of an LED strip and their table (led_effects.h).
 */
#include "led_effects.h"

#include <stddef.h>

/** @brief The dark LED. */
static const led_strip_rgbw_t k_dark = {0};

led_strip_rgbw_t led_dimmed(led_strip_rgbw_t color, uint8_t level) {
  return (led_strip_rgbw_t){.red = (uint8_t)((color.red * level + 127u) / 255u),
                            .green = (uint8_t)((color.green * level + 127u) / 255u),
                            .blue = (uint8_t)((color.blue * level + 127u) / 255u),
                            .white = (uint8_t)((color.white * level + 127u) / 255u)};
}

/** @brief All LEDs in one colour. */
static void fill(const led_scene_t* s, led_strip_rgbw_t color, led_strip_rgbw_t* out) {
  for (uint32_t i = 0; i < s->count; i++) {
    out[i] = color;
  }
}

/** @brief Up to 255 in the middle of the cycle and back to 0, squared: the eye sees an even change. */
static uint8_t swell(uint16_t phase) {
  const uint32_t up = phase < LED_CYCLE / 2u ? phase : LED_CYCLE - 1u - phase;  // 0..32767
  return (uint8_t)((up * up) >> 22);
}

/** @brief A number that looks random, the same for the same input. */
static uint32_t scatter(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7FEB352Du;
  x ^= x >> 15;
  x *= 0x846CA68Bu;
  return x ^ (x >> 16);
}

/** @brief A full colour of the wheel: red at 0, then green and blue at each third of LED_CYCLE. */
static led_strip_rgbw_t wheel(uint16_t hue) {
  const uint32_t x = hue * 3u;
  const uint8_t to = (uint8_t)(x >> 8);
  const uint8_t from = (uint8_t)(255u - to);
  switch (x >> 16) {
    case 0:
      return (led_strip_rgbw_t){.red = from, .green = to};
    case 1:
      return (led_strip_rgbw_t){.green = from, .blue = to};
    default:
      return (led_strip_rgbw_t){.blue = from, .red = to};
  }
}

/** @brief A quarter of the strip, at least 1 LED. */
static uint32_t quarter(const led_scene_t* s) {
  return (s->count + 3u) / 4u;
}

/* ---- The effects ---- */

static void draw_blink(const led_scene_t* s, led_strip_rgbw_t* out) {
  fill(s, s->phase < LED_CYCLE / 2u ? s->color : k_dark, out);
}

static void draw_breathe(const led_scene_t* s, led_strip_rgbw_t* out) {
  fill(s, led_dimmed(s->color, swell(s->phase)), out);
}

static void draw_rainbow(const led_scene_t* s, led_strip_rgbw_t* out) {
  for (uint32_t i = 0; i < s->count; i++) {
    out[i] = wheel((uint16_t)(i * LED_CYCLE / s->count - s->phase));
  }
}

static void draw_chase(const led_scene_t* s, led_strip_rgbw_t* out) {
  const uint32_t head = s->phase * (uint32_t)s->count / LED_CYCLE;
  const uint32_t lit = quarter(s);
  for (uint32_t i = 0; i < s->count; i++) {
    out[i] = (head + s->count - i) % s->count < lit ? s->color : k_dark;
  }
}

static void draw_scanner(const led_scene_t* s, led_strip_rgbw_t* out) {
  // The way there and back as one round: LED i is at step i on the way there, at `round - i` on the way back.
  const uint32_t round = s->count > 1u ? 2u * (s->count - 1u) : 1u;
  const uint32_t head = (uint32_t)((uint64_t)s->phase * round / LED_CYCLE);
  const uint32_t tail = quarter(s);
  for (uint32_t i = 0; i < s->count; i++) {
    const uint32_t there = (head + round - i % round) % round;
    const uint32_t back = (head + i) % round;
    const uint32_t behind = there < back ? there : back;  // steps since the light was here
    out[i] = behind < tail ? led_dimmed(s->color, (uint8_t)(255u * (tail - behind) / tail)) : k_dark;
  }
}

static void draw_twinkle(const led_scene_t* s, led_strip_rgbw_t* out) {
  for (uint32_t i = 0; i < s->count; i++) {
    const uint32_t own = scatter(i + 1u);  // each LED has a cycle of its own: they do not flash together
    const uint32_t at = (uint32_t)s->phase + (own & (LED_CYCLE - 1u));
    const uint32_t cycle = s->cycle + (at >> 16);
    const bool lit = scatter(own ^ (cycle * 0x9E3779B9u)) % 4u == 0u;  // a quarter of them in each cycle
    out[i] = lit ? led_dimmed(s->color, swell((uint16_t)at)) : k_dark;
  }
}

/* ---- The table ---- */

/** @brief Draws the whole strip at one moment. */
typedef void (*led_effect_f)(const led_scene_t* s, led_strip_rgbw_t* out);

/** @brief The effects by number (led_effect_e). */
static const led_effect_f k_effects[] = {
    [LED_EFFECT_BLINK] = draw_blink,     [LED_EFFECT_BREATHE] = draw_breathe, [LED_EFFECT_RAINBOW] = draw_rainbow,
    [LED_EFFECT_CHASE] = draw_chase,     [LED_EFFECT_SCANNER] = draw_scanner, [LED_EFFECT_TWINKLE] = draw_twinkle,
};

bool led_effect_known(led_effect_e effect) {
  return effect < sizeof(k_effects) / sizeof(k_effects[0]) && k_effects[effect] != NULL;
}

void led_effect_draw(led_effect_e effect, const led_scene_t* s, led_strip_rgbw_t* out) {
  k_effects[effect](s, out);
}
