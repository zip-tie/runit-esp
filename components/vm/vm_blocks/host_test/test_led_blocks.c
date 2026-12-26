/**
 * @file test_led_blocks.c
 * @brief The blocks of an LED strip: LED_STRIP (the values a strip gets) and LED_COLORS (arrays drawn on a strip, sent when
 *        they change).
 */
#include "vm_blocks.h"
/* Each block is one self-contained source (VM_BLOCKS.MD); include them here to access their state structs. */
#include "device-contract/vm_block_device.c"
#include "device-custom-block/led_colors/vm_block_led_colors.c"
#include "device-custom-block/led_strip/vm_block_led_strip.c"
#include "host_err.h"
#include "host_reports.h"
#include "sys_device_driver.h"
#include "vm_host.h"

/* ---- a strip that keeps what it gets --------------------------------------------------------------------------- */

#define STRIP 5u
#define LEDS  100u

typedef struct {
  uint8_t id;
} tstrip_t;

static struct {
  led_strip_rgbw_t led[LEDS];
  uint32_t parts;     // PIXELS
  uint32_t shown;     // PIXELS with show
  uint32_t others;    // every other op
  led_strip_fill_t fill;
  led_strip_rgbw_t color;
  led_strip_level_t level;
  led_strip_effect_t effect;
  uint8_t brightness;
  uint32_t offs;
} s_strip;

static uint16_t s_count;  // the COUNT of the next LED_COLORS blocks

SYS_DEVICE_TYPE_DECLARE(TSTRIP, 0x7F82)
#define SYS_DEVICE_CTX tstrip_t
OP_DECLARE_WRITE_TAIL(OWN_LED_STRIP, OP_PIXELS) {
  const uint32_t n = tail_len / 4u;
  ERR_CHECK_RANGE(args->first + n, 0, LEDS);
  memcpy(&s_strip.led[args->first], tail, tail_len);
  s_strip.parts++;
  s_strip.shown += args->show;
  return NULL;
}
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_FILL) {
  s_strip.fill = *args;
  s_strip.others++;
  return NULL;
}
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_COLOR) {
  s_strip.color = *args;
  s_strip.others++;
  return NULL;
}
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_LEVEL) {
  s_strip.level = *args;
  s_strip.others++;
  return NULL;
}
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_EFFECT) {
  s_strip.effect = *args;
  s_strip.others++;
  return NULL;
}
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_OFF) {
  memset(s_strip.led, 0, sizeof s_strip.led);
  s_strip.color = (led_strip_rgbw_t){0};
  s_strip.offs++;
  return NULL;
}
static err_h tstrip_create(uint8_t id, tstrip_t* c, const cmd_none_t* cfg CMD_UNUSED) {
  c->id = id;
  return NULL;
}
static err_h tstrip_hook(tstrip_t* c CMD_UNUSED) {
  return NULL;
}
static const sys_device_op_t k_tstrip[] = {
    OP_ENTRY_W(OWN_LED_STRIP, OP_PIXELS), OP_ENTRY_W(OWN_LED_STRIP, OP_FILL), OP_ENTRY_W(OWN_LED_STRIP, OP_LEVEL),
    OP_ENTRY_W(OWN_LED_STRIP, OP_EFFECT), OP_ENTRY_W(OWN_LED_STRIP, OP_OFF),
    OP_ENTRY_W(OWN_LED_STRIP, OP_COLOR),
};
SYS_DEVICE_TYPE_DEFINE(TSTRIP, cmd_none_t, tstrip_create, tstrip_hook, tstrip_hook, k_tstrip)
#undef SYS_DEVICE_CTX

/* What the VM's core asks of the actions, which no block here uses. */
err_h sys_actions_request(uint32_t id, bool urgent) {
  (void)id, (void)urgent;
  return NULL;
}

void setUp(void) {
  vmh_clean();
  host_reports_start();
  memset(&s_strip, 0, sizeof s_strip);
  s_count = 0;
  const uint8_t frame[SYS_DEVICE_CREATE_HDR] = {TSTRIP_TYPE & 0xFFu, TSTRIP_TYPE >> 8, 0};
  TEST_ASSERT_NULL(sys_device_write(STRIP, CONTRACT_SYS_DEVICE_OP_CREATE, frame, sizeof frame));
}

void tearDown(void) {
  vmh_clean();
  host_reports_stop();
  TEST_ASSERT_NULL(sys_device_write(STRIP, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0));
}

/* ---- LED_COLORS ------------------------------------------------------------------------------------------------ */

/** @brief The block with arrays on its pins (VM_ID_NONE: not wired) from LED `first` on. @return its ENO. */
static uint16_t colors_block(vmh_prog_t* p, uint16_t r, uint16_t g, uint16_t b, uint16_t w, uint16_t first, uint16_t en) {
  const uint16_t arrays[4] = {r, g, b, w};
  static vm_block_led_colors_data_t d;
  d = (vm_block_led_colors_data_t){.device_id = STRIP, .first = first, .count = s_count, .idle_op = OWN_LED_STRIP_OP_OFF};
  const uint16_t eno = vmh_b(p, false);
  vmh_blk_t blk = {.type = VM_BLK_LED_COLORS, .nin = 4, .state = &d, .state_len = sizeof d, .has_eno = true, .eno = eno};
  for (uint8_t i = 0; i < 4; i++) {
    blk.in[i] = arrays[i] == VM_ID_NONE ? VM_ID_NONE : vmh_pin(p, arrays[i]);
  }
  if (en != VM_ID_NONE) {
    blk.nen = 1;
    blk.en[0] = vmh_pin(p, en);
  }
  vmh_block(p, &blk);
  return eno;
}

/** @brief An array of bytes in the program. */
static uint16_t bytes(vmh_prog_t* p, uint16_t n, uint8_t first) {
  const uint16_t arr = vmh_obj(p, VM_OBJ_U8, n, VM_OBJ_F_MUTABLE, NULL);
  for (uint16_t i = 0; i < n; i++) {
    const uint8_t v = (uint8_t)(first + i);
    vmh_data(p, arr, i, &v, 1);
  }
  return arr;
}

#define ASSERT_RGBW(got, r, g, b, w)                                                      \
  do {                                                                                    \
    const led_strip_rgbw_t want = {.red = (r), .green = (g), .blue = (b), .white = (w)}; \
    TEST_ASSERT_EQUAL_HEX8_ARRAY(&want, &(got), 4);                                       \
  } while (0)
#define ASSERT_LED(i, r, g, b, w) ASSERT_RGBW(s_strip.led[i], r, g, b, w)

void test_arrays_are_drawn_an_element_for_each_led(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t eno = colors_block(&p, bytes(&p, 3, 10), bytes(&p, 3, 20), bytes(&p, 3, 30), bytes(&p, 3, 40), 2, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  ASSERT_LED(1, 0, 0, 0, 0);
  ASSERT_LED(2, 10, 20, 30, 40);
  ASSERT_LED(4, 12, 22, 32, 42);
  ASSERT_LED(5, 0, 0, 0, 0);
}

void test_a_shorter_array_or_none_gives_no_light_of_its_colour(void) {
  vmh_prog_t p;
  vmh_init(&p);
  (void)colors_block(&p, bytes(&p, 1, 10), VM_ID_NONE, bytes(&p, 2, 30), VM_ID_NONE, 0, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_pass();
  ASSERT_LED(0, 10, 0, 30, 0);
  ASSERT_LED(1, 0, 0, 31, 0);
}

void test_numbers_of_any_type_are_held_to_a_byte(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t red = vmh_obj(&p, VM_OBJ_F, 3, VM_OBJ_F_MUTABLE, NULL);
  vmh_data(&p, red, 0, (const float[]){-5.0f, 99.6f, 1000.0f}, 3 * sizeof(float));
  (void)colors_block(&p, red, VM_ID_NONE, VM_ID_NONE, VM_ID_NONE, 0, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_pass();
  ASSERT_LED(0, 0, 0, 0, 0);
  ASSERT_LED(1, 100, 0, 0, 0);
  ASSERT_LED(2, 255, 0, 0, 0);
}

void test_a_long_array_goes_in_parts_seen_as_one_picture(void) {
  vmh_prog_t p;
  vmh_init(&p);
  (void)colors_block(&p, bytes(&p, LEDS, 1), VM_ID_NONE, VM_ID_NONE, VM_ID_NONE, 0, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32((LEDS + CHUNK - 1u) / CHUNK, s_strip.parts);
  TEST_ASSERT_EQUAL_UINT32(1, s_strip.shown);
  ASSERT_LED(LEDS - 1u, LEDS, 0, 0, 0);
}

void test_arrays_are_sent_only_when_one_changes(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t green = bytes(&p, 2, 1);
  const uint16_t eno = colors_block(&p, bytes(&p, 2, 1), green, VM_ID_NONE, VM_ID_NONE, 0, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_passes(5);
  TEST_ASSERT_EQUAL_UINT32(1, s_strip.shown);
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_NULL(vmh_write(green, 1, (const uint8_t[]){77}, 1));
  vmh_passes(5);
  TEST_ASSERT_EQUAL_UINT32(2, s_strip.shown);
  ASSERT_LED(1, 2, 77, 0, 0);
}

void test_a_block_enabled_again_draws_its_arrays_again(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, true);
  const uint16_t eno = colors_block(&p, bytes(&p, 2, 1), VM_ID_NONE, VM_ID_NONE, VM_ID_NONE, 0, en);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(2, s_strip.shown);
}

void test_with_no_array_nothing_is_drawn(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t eno = colors_block(&p, VM_ID_NONE, VM_ID_NONE, VM_ID_NONE, VM_ID_NONE, 0, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_UINT32(0, s_strip.parts);
}

void test_arrays_past_the_end_of_the_strip_are_reported_and_clear_eno(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t eno = colors_block(&p, bytes(&p, 2, 1), VM_ID_NONE, VM_ID_NONE, VM_ID_NONE, LEDS - 1u, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_RANGE));
}

void test_a_block_without_a_device_is_not_loaded(void) {
  vmh_prog_t p;
  vmh_init(&p);
  static const vm_block_led_colors_data_t d = {.device_id = SYS_DEVICE_ID_NONE};
  const vmh_blk_t blk = {.type = VM_BLK_LED_COLORS, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &blk);
  err_h e = vmh_load(&p);
  TEST_ASSERT_NOT_NULL(e);
  err_free(e);
}

void test_a_count_sets_how_many_leds_the_arrays_fill(void) {
  vmh_prog_t p;
  vmh_init(&p);
  s_count = 2;
  (void)colors_block(&p, bytes(&p, 4, 10), VM_ID_NONE, VM_ID_NONE, VM_ID_NONE, 1, VM_ID_NONE);
  s_count = 3;
  (void)colors_block(&p, VM_ID_NONE, bytes(&p, 1, 20), VM_ID_NONE, VM_ID_NONE, 10, VM_ID_NONE);
  memset(&s_strip.led[3], 0xEE, 4);
  memset(&s_strip.led[12], 0xEE, 4);
  vmh_start_scan(&p);
  vmh_pass();
  ASSERT_LED(2, 11, 0, 0, 0);
  ASSERT_LED(3, 0xEE, 0xEE, 0xEE, 0xEE);
  ASSERT_LED(10, 0, 20, 0, 0);
  ASSERT_LED(12, 0, 0, 0, 0);  // past the end of the array: no light
}

void test_a_disabled_block_turns_the_strip_off_once(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, false);
  (void)colors_block(&p, bytes(&p, 2, 1), VM_ID_NONE, VM_ID_NONE, VM_ID_NONE, 0, en);
  vmh_start_scan(&p);
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(0, s_strip.offs);  // it showed nothing yet
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(1, s_strip.offs);
  ASSERT_LED(0, 0, 0, 0, 0);
}

/* ---- LED_STRIP -------------------------------------------------------------------------------------------------- */

/** @brief The block with an op, its inputs constants `k` and pin 0 wired to `in` (VM_ID_NONE: a constant too). */
static uint16_t strip_block(vmh_prog_t* p, uint16_t op, const int32_t k[6], uint16_t in, uint16_t en) {
  static vm_block_device_data_t d;
  d = (vm_block_device_data_t){.device_id = STRIP, .op = op, .dir = CMD_DIR_WRITE, .idle_op = OWN_LED_STRIP_OP_OFF};
  memcpy(d.k, k, sizeof d.k);
  const uint16_t eno = vmh_b(p, false);
  vmh_blk_t blk = {.type = VM_BLK_LED_STRIP, .state = &d, .state_len = sizeof d, .has_eno = true, .eno = eno};
  if (in != VM_ID_NONE) {
    blk.nin = 1;
    blk.in[0] = vmh_pin(p, in);
  }
  if (en != VM_ID_NONE) {
    blk.nen = 1;
    blk.en[0] = vmh_pin(p, en);
  }
  vmh_block(p, &blk);
  return eno;
}

void test_an_effect_is_sent_once_and_the_strip_goes_dark_when_disabled(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, true);
  (void)strip_block(&p, OWN_LED_STRIP_OP_EFFECT, (const int32_t[6]){LED_EFFECT_SCANNER, -90, 1, 2, 3, 7}, VM_ID_NONE, en);
  vmh_start_scan(&p);
  vmh_passes(4);
  TEST_ASSERT_EQUAL_UINT32(1, s_strip.others);
  TEST_ASSERT_EQUAL_UINT8(LED_EFFECT_SCANNER, s_strip.effect.effect);
  TEST_ASSERT_EQUAL_INT16(-90, s_strip.effect.speed_cpm);
  ASSERT_RGBW(s_strip.effect.color, 1, 2, 3, 7);
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(1, s_strip.offs);
}

void test_a_level_is_percent_and_held_to_the_strip(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t level = vmh_f(&p, 12.5f);
  (void)strip_block(&p, OWN_LED_STRIP_OP_LEVEL, (const int32_t[6]){0, 0, 255, 0, 0}, level, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT16(125, s_strip.level.level_x10);
  ASSERT_RGBW(s_strip.level.color, 0, 255, 0, 0);
  TEST_ASSERT_NULL(vmh_write_f(level, 130.0f));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT16(LED_STRIP_LEVEL_MAX, s_strip.level.level_x10);
  TEST_ASSERT_NULL(vmh_write_f(level, -3.0f));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT16(0, s_strip.level.level_x10);
}

void test_a_wired_first_led_is_sixteen_bits(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t first = vmh_u32(&p, 290);
  (void)strip_block(&p, OWN_LED_STRIP_OP_FILL, (const int32_t[6]){0, 3, 0, 0, 255, 0}, first, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT16(290, s_strip.fill.first);
  TEST_ASSERT_EQUAL_UINT16(3, s_strip.fill.count);
  TEST_ASSERT_NULL(vmh_write_u32(first, 70000));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT16(UINT16_MAX, s_strip.fill.first);  // never another LED: the strip refuses it
}

void test_a_colour_is_four_numbers_each_held_to_a_byte(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t red = vmh_f(&p, 300.0f);
  const uint16_t eno = strip_block(&p, OWN_LED_STRIP_OP_COLOR, (const int32_t[6]){0, 20, 30, 40}, red, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_passes(3);
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_UINT32(1, s_strip.others);
  ASSERT_RGBW(s_strip.color, 255, 20, 30, 40);
  TEST_ASSERT_NULL(vmh_write_f(red, 7.0f));
  vmh_pass();
  ASSERT_RGBW(s_strip.color, 7, 20, 30, 40);
}

/** @brief Two blocks of one strip, `first` before `second` in the program, change places: the one that comes on is seen. */
static void take_over(bool first_on) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en1 = vmh_b(&p, first_on), en2 = vmh_b(&p, !first_on);
  (void)strip_block(&p, OWN_LED_STRIP_OP_COLOR, (const int32_t[6]){11, 0, 0, 0}, VM_ID_NONE, en1);
  (void)strip_block(&p, OWN_LED_STRIP_OP_COLOR, (const int32_t[6]){22, 0, 0, 0}, VM_ID_NONE, en2);
  vmh_start_scan(&p);
  vmh_passes(3);
  ASSERT_RGBW(s_strip.color, first_on ? 11 : 22, 0, 0, 0);
  TEST_ASSERT_NULL(vmh_write_b(en1, !first_on));
  TEST_ASSERT_NULL(vmh_write_b(en2, first_on));
  vmh_passes(2);
  ASSERT_RGBW(s_strip.color, first_on ? 22 : 11, 0, 0, 0);
  const uint32_t sent = s_strip.others;
  vmh_passes(5);
  TEST_ASSERT_EQUAL_UINT32(sent, s_strip.others);
}

void test_a_later_block_takes_over_from_an_earlier_one(void) {
  take_over(true);
}

void test_an_earlier_block_takes_over_from_a_later_one(void) {
  take_over(false);
}

void test_arrays_are_drawn_again_when_another_block_turned_the_strip_off(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, true);
  (void)colors_block(&p, bytes(&p, 2, 5), VM_ID_NONE, VM_ID_NONE, VM_ID_NONE, 0, VM_ID_NONE);
  (void)strip_block(&p, OWN_LED_STRIP_OP_FILL, (const int32_t[6]){8, 1, 9, 0, 0, 0}, VM_ID_NONE, en);
  vmh_start_scan(&p);
  vmh_passes(2);
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_passes(2);
  TEST_ASSERT_EQUAL_UINT32(1, s_strip.offs);
  ASSERT_LED(1, 6, 0, 0, 0);
}
