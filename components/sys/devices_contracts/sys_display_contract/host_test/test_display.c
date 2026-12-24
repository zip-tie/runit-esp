/**
 * @file test_display.c
 * @brief The display contract's C API (sys_display_contract.h): the range checks of the backlight and the
 *        orientation, the NULL checks of the reads and of FLUSH, each value reaching its device as given and each
 *        read answering what the device has, and the device's error passed on.
 */
#include "host_err.h"
#include "disptest.h"

void setUp(void) {
  dev_setup();
  memset(tdisp_seen, 0, sizeof tdisp_seen);
  mk_disp(5);
  mk_disp(6);
}

void tearDown(void) {
  dev_teardown();
}

/** @brief Asserts `e` is ERR_RANGE{value, min, max}, and frees it. */
static void assert_range(err_h e, int32_t value, int32_t min, int32_t max) {
  TEST_ASSERT_EQUAL_HEX32(ERR_RANGE, err_tag(e));
  TEST_ASSERT_EQUAL_INT32(value, ERR_DATA(e, ERR_RANGE)->value);
  TEST_ASSERT_EQUAL_INT32(min, ERR_DATA(e, ERR_RANGE)->min);
  TEST_ASSERT_EQUAL_INT32(max, ERR_DATA(e, ERR_RANGE)->max);
  err_free(e);
}

static void done(void* ctx) {
  (void)ctx;
}

void test_set_backlight_takes_0_to_the_max(void) {
  TEST_ASSERT_NULL(sys_display_set_backlight(5, SYS_DISPLAY_BRIGHTNESS_MAX));
  TEST_ASSERT_EQUAL_UINT16(SYS_DISPLAY_BRIGHTNESS_MAX, tdisp_seen[5].brightness_duty);
  TEST_ASSERT_NULL(sys_display_set_backlight(5, 0));
  TEST_ASSERT_EQUAL_UINT16(0, tdisp_seen[5].brightness_duty);
  TEST_ASSERT_NULL(sys_display_set_backlight(6, 1234));
  TEST_ASSERT_EQUAL_UINT16(1234, tdisp_seen[6].brightness_duty);
  TEST_ASSERT_EQUAL_UINT32(2, tdisp_seen[5].writes);
}

void test_set_backlight_refuses_past_the_max(void) {
  assert_range(sys_display_set_backlight(5, SYS_DISPLAY_BRIGHTNESS_MAX + 1), SYS_DISPLAY_BRIGHTNESS_MAX + 1, 0,
               SYS_DISPLAY_BRIGHTNESS_MAX);
  assert_range(sys_display_set_backlight(5, 0xFFFF), 0xFFFF, 0, SYS_DISPLAY_BRIGHTNESS_MAX);
  TEST_ASSERT_EQUAL_UINT32(0, tdisp_seen[5].writes);
}

void test_get_backlight(void) {
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_display_get_backlight(5, NULL));
  tdisp_seen[5].brightness_duty = 3210;
  uint16_t duty = 0;
  TEST_ASSERT_NULL(sys_display_get_backlight(5, &duty));
  TEST_ASSERT_EQUAL_UINT16(3210, duty);
  tdisp_seen[6].fail = true;
  duty = 7;
  assert_call_err(ERR_T_LOW, sys_display_get_backlight(6, &duty), 6, CONTRACT_DISPLAY_OP_BACKLIGHT, CMD_DIR_READ);
  TEST_ASSERT_EQUAL_UINT16(7, duty);
}

void test_set_orientation_takes_0_to_270(void) {
  for (uint8_t o = SYS_DISPLAY_ORIENTATION_0; o <= SYS_DISPLAY_ORIENTATION_270; o++) {
    TEST_ASSERT_NULL(sys_display_set_orientation(5, o));
    TEST_ASSERT_EQUAL_UINT8(o, tdisp_seen[5].orientation);
  }
  TEST_ASSERT_EQUAL_UINT32(4, tdisp_seen[5].writes);
  assert_range(sys_display_set_orientation(5, SYS_DISPLAY_ORIENTATION_270 + 1), SYS_DISPLAY_ORIENTATION_270 + 1,
               SYS_DISPLAY_ORIENTATION_0, SYS_DISPLAY_ORIENTATION_270);
  assert_range(sys_display_set_orientation(5, 0xFF), 0xFF, SYS_DISPLAY_ORIENTATION_0, SYS_DISPLAY_ORIENTATION_270);
  TEST_ASSERT_EQUAL_UINT32(4, tdisp_seen[5].writes);
  tdisp_seen[6].fail = true;
  assert_call_err(ERR_T_LOW, sys_display_set_orientation(6, 1), 6, CONTRACT_DISPLAY_OP_ORIENTATION, CMD_DIR_WRITE);
}

void test_get_orientation(void) {
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_display_get_orientation(5, NULL));
  tdisp_seen[5].orientation = SYS_DISPLAY_ORIENTATION_180;
  uint8_t o = 0;
  TEST_ASSERT_NULL(sys_display_get_orientation(5, &o));
  TEST_ASSERT_EQUAL_UINT8(SYS_DISPLAY_ORIENTATION_180, o);
  tdisp_seen[6].fail = true;
  o = 9;
  assert_call_err(ERR_T_LOW, sys_display_get_orientation(6, &o), 6, CONTRACT_DISPLAY_OP_ORIENTATION, CMD_DIR_READ);
  TEST_ASSERT_EQUAL_UINT8(9, o);
}

void test_flush_passes_every_arg(void) {
  static const uint8_t pixels[8];
  const display_window_t w = {.x1 = 1, .y1 = 2, .x2 = 300, .y2 = 400};
  int ctx;
  TEST_ASSERT_NULL(sys_display_flush(5, pixels, 4321, &w, done, &ctx));
  const display_flush_args_t* f = &tdisp_seen[5].flush;
  TEST_ASSERT_EQUAL_PTR(pixels, f->pixels);
  TEST_ASSERT_EQUAL_UINT32(4321, f->len);
  TEST_ASSERT_EQUAL_UINT16(1, f->window.x1);
  TEST_ASSERT_EQUAL_UINT16(2, f->window.y1);
  TEST_ASSERT_EQUAL_UINT16(300, f->window.x2);
  TEST_ASSERT_EQUAL_UINT16(400, f->window.y2);
  TEST_ASSERT_EQUAL_PTR(done, f->done);
  TEST_ASSERT_EQUAL_PTR(&ctx, f->done_ctx);
  TEST_ASSERT_EQUAL_UINT32(0, tdisp_seen[6].writes);
}

void test_flush_needs_a_window_and_a_done(void) {
  static const uint8_t pixels[8];
  const display_window_t w = {0};
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_display_flush(5, pixels, 8, NULL, done, NULL));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_display_flush(5, pixels, 8, &w, NULL, NULL));
  TEST_ASSERT_EQUAL_UINT32(0, tdisp_seen[5].writes);
  TEST_ASSERT_NULL(sys_display_flush(5, pixels, 8, &w, done, NULL));
  TEST_ASSERT_EQUAL_UINT32(1, tdisp_seen[5].writes);
  tdisp_seen[6].fail = true;
  assert_call_err(ERR_T_LOW, sys_display_flush(6, pixels, 8, &w, done, NULL), 6, CONTRACT_DISPLAY_OP_FLUSH,
                  CMD_DIR_WRITE);
}
