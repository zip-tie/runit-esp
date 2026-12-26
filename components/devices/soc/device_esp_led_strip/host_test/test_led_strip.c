/**
 * @file test_led_strip.c
 * @brief The LED strip (device_esp_led_strip.md): the bytes its LEDs get for each op, what replaces what, a picture made while
 *        another is on its way, an effect run by the timer, and the strip suspended, reset, removed or not made.
 */
#include "host_err.h"
#include "../../../../sys/devices_contracts/sys_io_contract/host_test/iotest.h"

#include "board_timer.h"
#include "device_esp_led_strip_ops.h"
#include "fake_rmt.h"
#include "kconfig/device_esp_led_strip.h"

#define LED_STRIP_TYPE 0x0051u
#define GPIO  1
#define STRIP 2
#define OTHER 3
#define PIN   3

enum { GRB = 0, RGB = 1, GRBW = 2 };

/** @brief The strip's CREATE config, as device_esp_led_strip.c has it. */
typedef struct __attribute__((packed)) {
  sys_io_pin_t pin;
  uint16_t count;
  uint8_t type;
  uint8_t max_pct;
} strip_cfg_t;

static err_h create_strip(uint8_t id, uint8_t gpio, uint16_t count, uint8_t type, uint8_t max_pct) {
  const strip_cfg_t cfg = {.pin = pin_of(GPIO, gpio), .count = count, .type = type, .max_pct = max_pct};
  return create_raw(id, LED_STRIP_TYPE, 0, &cfg, sizeof cfg);
}

static void make_strip(uint16_t count, uint8_t type) {
  TEST_ASSERT_NULL(create_strip(STRIP, PIN, count, type, 100));
}

void setUp(void) {
  dev_setup();
  io_reset();
  fake_rmt_reset();
  mk_gpio(GPIO, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
}

void tearDown(void) {
  dev_teardown();
}

/** @brief A colour written as 0xRRGGBB. */
static led_strip_rgbw_t rgb_of(uint32_t rgb) {
  return (led_strip_rgbw_t){.red = (uint8_t)(rgb >> 16), .green = (uint8_t)(rgb >> 8), .blue = (uint8_t)rgb};
}

static err_h color(uint32_t rgb, uint8_t white) {
  led_strip_rgbw_t v = rgb_of(rgb);
  v.white = white;
  return sys_device_write(STRIP, OWN_LED_STRIP_OP_COLOR, &v, sizeof v);
}

static err_h fill(uint16_t first, uint16_t count, uint32_t rgb) {
  return SYS_DEVICE_SET(STRIP, OWN_LED_STRIP, OP_FILL, .first = first, .count = count, .color = rgb_of(rgb));
}

static err_h effect(uint8_t which, int16_t speed, uint32_t rgb) {
  return SYS_DEVICE_SET(STRIP, OWN_LED_STRIP, OP_EFFECT, .effect = which, .speed_cpm = speed, .color = rgb_of(rgb));
}

/** @brief PIXELS with red `r` for each of `n` LEDs. */
static err_h reds(uint16_t first, uint8_t n, uint8_t r, uint8_t shown) {
  struct __attribute__((packed)) {
    led_strip_pixels_t head;
    led_strip_rgbw_t led[16];
  } v = {.head = {.first = first, .show = shown}};
  for (uint8_t i = 0; i < n; i++) {
    v.led[i].red = r;
  }
  return sys_device_write(STRIP, OWN_LED_STRIP_OP_PIXELS, &v, (uint32_t)(sizeof v.head + n * sizeof v.led[0]));
}

/** @brief What the LEDs of the strip got last. */
#define ASSERT_LEDS(...)                                                                \
  do {                                                                                  \
    const uint8_t want[] = {__VA_ARGS__};                                               \
    TEST_ASSERT_EQUAL_UINT32(sizeof want, g_leds[PIN].bytes);                           \
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, g_leds[PIN].data, sizeof want);                  \
  } while (0)

/* ---- What the LEDs get ---- */

void test_a_new_strip_is_dark(void) {
  make_strip(2, GRB);
  ASSERT_LEDS(0, 0, 0, 0, 0, 0);
  TEST_ASSERT_EQUAL_UINT32(1, g_leds[PIN].pictures);
}

void test_the_colours_go_in_the_order_of_the_leds_kind(void) {
  make_strip(1, GRB);
  TEST_ASSERT_NULL(color(0x112233, 0));
  ASSERT_LEDS(0x22, 0x11, 0x33);
  TEST_ASSERT_NULL(op_write(STRIP, CONTRACT_SYS_DEVICE_OP_REMOVE));
  make_strip(1, RGB);
  TEST_ASSERT_NULL(color(0x112233, 0));
  ASSERT_LEDS(0x11, 0x22, 0x33);
  TEST_ASSERT_NULL(op_write(STRIP, CONTRACT_SYS_DEVICE_OP_REMOVE));
  make_strip(1, GRBW);
  TEST_ASSERT_NULL(color(0x112233, 0x44));
  ASSERT_LEDS(0x22, 0x11, 0x33, 0x44);
}

void test_a_strip_without_a_white_led_leaves_the_white_out(void) {
  make_strip(1, GRB);
  TEST_ASSERT_NULL(color(0x10F000, 0x20));
  ASSERT_LEDS(0xF0, 0x10, 0);
}

void test_the_brightness_dims_what_is_shown_and_the_highest_one_bounds_it(void) {
  TEST_ASSERT_NULL(create_strip(STRIP, PIN, 1, GRB, 50));
  TEST_ASSERT_NULL(color(0xC80000, 0));
  ASSERT_LEDS(0, 100, 0);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(STRIP, OWN_LED_STRIP, OP_BRIGHTNESS, 10));
  ASSERT_LEDS(0, 10, 0);
  uint8_t is = 0;
  TEST_ASSERT_NULL(SYS_DEVICE_GET(STRIP, OWN_LED_STRIP, OP_BRIGHTNESS, &is));
  TEST_ASSERT_EQUAL_UINT8(10, is);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(STRIP, OWN_LED_STRIP, OP_BRIGHTNESS, 100));
  ASSERT_LEDS(0, 100, 0);
}

void test_a_long_strip_gets_every_byte(void) {
  make_strip(CONFIG_ESP_LED_STRIP_LEDS_MAX, GRBW);
  TEST_ASSERT_NULL(fill(CONFIG_ESP_LED_STRIP_LEDS_MAX - 1, 1, 0x010203));
  TEST_ASSERT_EQUAL_UINT32(CONFIG_ESP_LED_STRIP_LEDS_MAX * 4, g_leds[PIN].bytes);
  const uint8_t last[4] = {2, 1, 3, 0};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(last, &g_leds[PIN].data[(CONFIG_ESP_LED_STRIP_LEDS_MAX - 1) * 4], 4);
}

/* ---- The ops ---- */

void test_fill_paints_over_what_is_there(void) {
  make_strip(3, RGB);
  TEST_ASSERT_NULL(color(0x010101, 0));
  TEST_ASSERT_NULL(fill(1, 1, 0x050000));
  ASSERT_LEDS(1, 1, 1, 5, 0, 0, 1, 1, 1);
}

void test_a_run_past_the_end_is_refused_and_changes_nothing(void) {
  make_strip(3, RGB);
  const uint32_t before = g_leds[PIN].pictures;
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, fill(3, 1, 1));
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, fill(1, 3, 1));
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, reds(2, 2, 9, 1));
  TEST_ASSERT_EQUAL_UINT32(before, g_leds[PIN].pictures);
}

void test_a_level_lights_the_start_and_dims_its_last_led(void) {
  make_strip(4, RGB);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(STRIP, OWN_LED_STRIP, OP_LEVEL, .level_x10 = 375, .color = rgb_of(0xFF0000)));
  ASSERT_LEDS(0xFF, 0, 0, 0x7F, 0, 0, 0, 0, 0, 0, 0, 0);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(STRIP, OWN_LED_STRIP, OP_LEVEL, .level_x10 = 1000, .color = rgb_of(0x000001)));
  ASSERT_LEDS(0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1);
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, SYS_DEVICE_SET(STRIP, OWN_LED_STRIP, OP_LEVEL, .level_x10 = 1001, .color = rgb_of(1)));
}

void test_pixels_are_seen_when_their_last_part_is_there(void) {
  make_strip(4, RGB);
  const uint32_t before = g_leds[PIN].pictures;
  TEST_ASSERT_NULL(reds(0, 2, 7, 0));
  TEST_ASSERT_EQUAL_UINT32(before, g_leds[PIN].pictures);
  TEST_ASSERT_NULL(reds(2, 1, 8, 1));
  TEST_ASSERT_EQUAL_UINT32(before + 1, g_leds[PIN].pictures);
  ASSERT_LEDS(7, 0, 0, 7, 0, 0, 8, 0, 0, 0, 0, 0);
}

void test_pixels_cut_in_an_led_are_refused(void) {
  make_strip(4, RGB);
  const uint8_t v[] = {0, 0, 1, 9, 9, 9};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_device_write(STRIP, OWN_LED_STRIP_OP_PIXELS, v, sizeof v));
}

/* ---- Sending ---- */

void test_a_picture_made_while_another_is_on_its_way_goes_after_it(void) {
  make_strip(1, RGB);
  g_rmt_quick = false;
  TEST_ASSERT_NULL(color(0x010000, 0));
  TEST_ASSERT_NULL(color(0x020000, 0));
  TEST_ASSERT_NULL(color(0x030000, 0));
  ASSERT_LEDS(1, 0, 0);
  host_ms(3 * CONFIG_ESP_LED_STRIP_FRAME_MS);
  ASSERT_LEDS(1, 0, 0);
  g_rmt_quick = true;
  fake_rmt_end(PIN);
  host_ms(CONFIG_ESP_LED_STRIP_FRAME_MS + BOARD_TIMER_STEP_MS);
  ASSERT_LEDS(3, 0, 0);
  const uint32_t sent = g_leds[PIN].pictures;
  host_ms(10 * CONFIG_ESP_LED_STRIP_FRAME_MS);
  TEST_ASSERT_EQUAL_UINT32(sent, g_leds[PIN].pictures);  // a picture that stands still is sent once
}

void test_off_is_seen_a_frame_later_unless_something_is_drawn_first(void) {
  make_strip(1, RGB);
  TEST_ASSERT_NULL(effect(LED_EFFECT_BREATHE, 60, 0xFF0000));
  TEST_ASSERT_NULL(color(0x050000, 0));
  TEST_ASSERT_NULL(sys_device_write(STRIP, OWN_LED_STRIP_OP_OFF, NULL, 0));
  ASSERT_LEDS(5, 0, 0);
  TEST_ASSERT_NULL(color(0x000900, 0));
  ASSERT_LEDS(0, 9, 0);
  const uint32_t sent = g_leds[PIN].pictures;
  host_ms(5 * CONFIG_ESP_LED_STRIP_FRAME_MS);
  TEST_ASSERT_EQUAL_UINT32(sent, g_leds[PIN].pictures);  // the dark was never sent
  TEST_ASSERT_NULL(sys_device_write(STRIP, OWN_LED_STRIP_OP_OFF, NULL, 0));
  host_ms(CONFIG_ESP_LED_STRIP_FRAME_MS + BOARD_TIMER_STEP_MS);
  ASSERT_LEDS(0, 0, 0);
}

/* ---- Effects ---- */

void test_an_effect_runs_by_itself_until_something_else_is_shown(void) {
  make_strip(1, RGB);
  TEST_ASSERT_NULL(effect(LED_EFFECT_BLINK, 60, 0xFF0000));
  ASSERT_LEDS(0xFF, 0, 0);
  host_ms(700);
  ASSERT_LEDS(0, 0, 0);
  host_ms(500);
  ASSERT_LEDS(0xFF, 0, 0);
  TEST_ASSERT_NULL(color(0x000005, 0));
  const uint32_t sent = g_leds[PIN].pictures;
  host_ms(1000);
  ASSERT_LEDS(0, 0, 5);
  TEST_ASSERT_EQUAL_UINT32(sent, g_leds[PIN].pictures);
}

void test_the_effect_that_runs_takes_a_new_colour_where_it_is(void) {
  make_strip(1, RGB);
  TEST_ASSERT_NULL(effect(LED_EFFECT_BLINK, 60, 0xFF0000));
  host_ms(700);
  TEST_ASSERT_NULL(effect(LED_EFFECT_BLINK, 60, 0x00FF00));
  ASSERT_LEDS(0, 0, 0);  // still in the dark half
  host_ms(500);
  ASSERT_LEDS(0, 0xFF, 0);
  TEST_ASSERT_NULL(effect(LED_EFFECT_BREATHE, 60, 0x00FF00));
  ASSERT_LEDS(0, 0, 0);  // another one starts from its beginning
}

void test_an_effect_runs_backwards_at_a_negative_speed(void) {
  make_strip(4, RGB);
  TEST_ASSERT_NULL(effect(LED_EFFECT_CHASE, -60, 1));
  ASSERT_LEDS(0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  host_ms(150);
  ASSERT_LEDS(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1);
}

void test_an_unknown_effect_or_speed_is_refused(void) {
  make_strip(1, RGB);
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, effect(LED_EFFECT_TWINKLE + 1, 60, 1));
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, effect(LED_EFFECT_BLINK, LED_STRIP_SPEED_MAX + 1, 1));
}

/* ---- The device ---- */

void test_a_suspended_strip_is_dark_and_shows_its_picture_again(void) {
  make_strip(1, RGB);
  g_rmt_quick = false;
  TEST_ASSERT_NULL(color(0x040000, 0));
  TEST_ASSERT_NULL(op_write(STRIP, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  ASSERT_LEDS(0, 0, 0);
  TEST_ASSERT_FALSE(g_leds[PIN].sending);  // it is dark when the call returns
  TEST_ASSERT_NULL(op_write(STRIP, CONTRACT_SYS_DEVICE_OP_RESUME));
  ASSERT_LEDS(4, 0, 0);
}

void test_a_suspended_effect_goes_on_after_it(void) {
  make_strip(1, RGB);
  TEST_ASSERT_NULL(effect(LED_EFFECT_BLINK, 60, 0xFF0000));
  TEST_ASSERT_NULL(op_write(STRIP, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  const uint32_t sent = g_leds[PIN].pictures;
  host_ms(700);
  TEST_ASSERT_EQUAL_UINT32(sent, g_leds[PIN].pictures);
  TEST_ASSERT_NULL(op_write(STRIP, CONTRACT_SYS_DEVICE_OP_RESUME));
  ASSERT_LEDS(0xFF, 0, 0);  // the time it was suspended does not count
  host_ms(700);
  ASSERT_LEDS(0, 0, 0);
}

void test_a_reset_makes_it_dark_at_full_brightness(void) {
  make_strip(1, RGB);
  TEST_ASSERT_NULL(effect(LED_EFFECT_RAINBOW, 60, 0));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(STRIP, OWN_LED_STRIP, OP_BRIGHTNESS, 10));
  TEST_ASSERT_NULL(op_write(STRIP, CONTRACT_SYS_DEVICE_OP_RESET));
  ASSERT_LEDS(0, 0, 0);
  TEST_ASSERT_NULL(color(0x640000, 0));
  ASSERT_LEDS(100, 0, 0);
}

void test_two_strips_have_a_channel_each_and_a_third_is_told_there_is_none(void) {
  make_strip(1, RGB);
  TEST_ASSERT_NULL(create_strip(OTHER, 5, 1, RGB, 100));
  TEST_ASSERT_TRUE(g_leds[PIN].dma);
  TEST_ASSERT_FALSE(g_leds[5].dma);
  TEST_ASSERT_ERR_ROOT(ERR_IO_PULSE_CHANNELS_EXHAUSTED, create_strip(6, 6, 1, RGB, 100));
  TEST_ASSERT_NULL(op_write(STRIP, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_FALSE(g_leds[PIN].open);
  TEST_ASSERT_NULL(create_strip(6, 6, 1, RGB, 100));
  TEST_ASSERT_TRUE(g_leds[6].dma);
}

void test_a_config_out_of_range_makes_no_strip(void) {
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, create_strip(STRIP, PIN, 0, RGB, 100));
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, create_strip(STRIP, PIN, CONFIG_ESP_LED_STRIP_LEDS_MAX + 1, RGB, 100));
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, create_strip(STRIP, PIN, 1, 3, 100));
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, create_strip(STRIP, PIN, 1, RGB, 0));
  TEST_ASSERT_FALSE(g_leds[PIN].open);
}

void test_a_pin_of_an_expander_is_no_data_line(void) {
  mk_gpio(OTHER, TFIXED_TYPE_ID, (tgpio_cfg_t){.count = 8});
  const strip_cfg_t cfg = {.pin = pin_of(OTHER, PIN), .count = 1, .max_pct = 100};
  TEST_ASSERT_ERR_ROOT(ERR_DEV_UNKNOWN_OP, create_raw(STRIP, LED_STRIP_TYPE, 0, &cfg, sizeof cfg));
}

void test_a_removed_strip_gives_its_memory_back(void) {
  TEST_ASSERT_NO_LEAK({
    make_strip(8, GRBW);
    TEST_ASSERT_NULL(op_write(STRIP, CONTRACT_SYS_DEVICE_OP_REMOVE));
  });
  ASSERT_LEDS(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
}
