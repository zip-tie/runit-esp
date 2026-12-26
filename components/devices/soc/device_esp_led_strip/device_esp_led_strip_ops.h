/**
 * @file device_esp_led_strip_ops.h
 * @brief The LED strip's own ops (device_esp_led_strip.md): the only thing the driver publishes, for the blocks that run
 * them. The driver is reached by the device's ID, never called.
 */
#pragma once

#include "sys_device.h"

/** @brief A level of LEVEL in tenths of a percent: the whole strip. */
#define LED_STRIP_LEVEL_MAX  1000
/** @brief The highest speed of an effect either way, in cycles a minute. */
#define LED_STRIP_SPEED_MAX  600
/** @brief The highest brightness, in percent. */
#define LED_STRIP_BRIGHTNESS_MAX 100

/**
 * @brief The effects the strip runs by itself. A new one is a member here, its picture in effects/led_effects.c and its
 * row in the table there: the app lists what is here.
 */
//#ref-enum @alias LED effect
typedef enum led_effect_e {
  LED_EFFECT_BLINK = 0,    //@alias Blink @description The whole strip on for half of the cycle, off for the other half
  LED_EFFECT_BREATHE = 1,  //@alias Breathe @description The whole strip brightens and fades once a cycle
  LED_EFFECT_RAINBOW = 2,  //@alias Rainbow @description All the colours along the strip, moving its whole length a cycle; the colour is not used
  LED_EFFECT_CHASE = 3,    //@alias Chase @description A lit quarter of the strip runs along it, once round a cycle, like a turn signal
  LED_EFFECT_SCANNER = 4,  //@alias Scanner @description A light with a fading tail runs to the end and back once a cycle
  LED_EFFECT_TWINKLE = 5,  //@alias Twinkle @description Random LEDs flash up and fade, other ones each cycle
} led_effect_e;

/** @brief One LED's colour, in memory and on the wire. */
typedef struct {
  uint8_t red;    /**< Red */
  uint8_t green;  /**< Green */
  uint8_t blue;   /**< Blue */
  uint8_t white;  /**< White; a strip without a white LED leaves it out */
} led_strip_rgbw_t;

/** @brief FILL's value: a run of LEDs in one colour, the others stay. */
typedef struct __attribute__((packed)) {
  uint16_t first;  /**< The first LED, from 0 */
  uint16_t count;  /**< How many */
  led_strip_rgbw_t color;
} led_strip_fill_t;

/** @brief LEVEL's value: the strip as a bar, lit from its start. */
typedef struct __attribute__((packed)) {
  uint16_t level_x10;  /**< Tenths of a percent of the strip, 0..LED_STRIP_LEVEL_MAX; the last LED is dimmed */
  led_strip_rgbw_t color;
} led_strip_level_t;

/** @brief EFFECT's value: an effect the strip runs until another picture replaces it. */
typedef struct __attribute__((packed)) {
  uint8_t effect;     /**< led_effect_e */
  int16_t speed_cpm;  /**< Cycles a minute, -LED_STRIP_SPEED_MAX..LED_STRIP_SPEED_MAX; negative runs it backwards */
  led_strip_rgbw_t color;
} led_strip_effect_t;

/** @brief PIXELS' head: a run of LEDs, each its own colour. The tail is led_strip_rgbw_t for each LED. */
typedef struct __attribute__((packed)) {
  uint16_t first;  /**< The LED of the first colour, from 0 */
  uint8_t show;    /**< 0: more of this picture comes, nothing is shown yet; 1: shown now */
} led_strip_pixels_t;

_Static_assert(sizeof(led_strip_fill_t) == 8, "FILL value");
_Static_assert(sizeof(led_strip_level_t) == 6, "LEVEL value");
_Static_assert(sizeof(led_strip_effect_t) == 7, "EFFECT value");
_Static_assert(sizeof(led_strip_pixels_t) == 3, "PIXELS head");
_Static_assert(sizeof(led_strip_rgbw_t) == 4 && _Alignof(led_strip_rgbw_t) == 1, "COLOR value, PIXELS tail");

/**
 * @brief OWN_LED_STRIP operations table:
 * - OP_COLOR: the whole strip in one colour
 * - OP_FILL: a run of LEDs in one colour, over what is there
 * - OP_LEVEL: a bar from the start of the strip
 * - OP_EFFECT: an effect the driver runs
 * - OP_BRIGHTNESS: how bright everything is, percent of the strip's highest brightness
 * - OP_OFF: dark, the effect ended; seen a frame later, so a picture drawn at once after it replaces it unseen
 * - OP_PIXELS: a run of LEDs, each its own colour, over what is there
 * - OP_TICK: the timer's step (an effect's next picture, or one that waited)
 */
#define OWN_LED_STRIP_OPERATIONS(X, P)                                          \
  X(P, OP_COLOR,      0x00, cmd_none_t, led_strip_rgbw_t,   0)                  \
  X(P, OP_FILL,       0x01, cmd_none_t, led_strip_fill_t,   0)                  \
  X(P, OP_LEVEL,      0x02, cmd_none_t, led_strip_level_t,  0)                  \
  X(P, OP_EFFECT,     0x03, cmd_none_t, led_strip_effect_t, 0)                  \
  X(P, OP_BRIGHTNESS, 0x04, cmd_none_t, uint8_t,            0)                  \
  X(P, OP_OFF,        0x05, cmd_none_t, cmd_none_t,         0)                  \
  X(P, OP_PIXELS,     0x06, cmd_none_t, led_strip_pixels_t, SYS_DEVICE_OP_TAIL) \
  X(P, OP_TICK,       0x07, cmd_none_t, cmd_none_t,         SYS_DEVICE_OP_LOCAL)

SYS_DEVICE_OWN_DECLARE(OWN_LED_STRIP)
