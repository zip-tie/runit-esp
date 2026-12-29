/**
 * @file test_chart.c
 * @brief Host tests of a chart's numbers (sys_screen_chart.c): the ring of its points, the scale that fits them, the axes' texts.
 */
#include <math.h>

#include "host_test.h"
#include "sys_render.h"
#include "sys_screen_chart.h"
#include "sys_screen_interface.h"

/* What the suite's sys_screen.c is linked with; nothing here calls it. */
const sys_screen_driver_t sys_screen_driver;
void sys_render_lock(void) {
}
void sys_render_unlock(void) {
}
err_h sys_render_pool_check(uint32_t need) {
  (void)need;
  return NULL;
}

#define PLACES 4u

static float s_at[PLACES];
static sys_screen_ring_t s_ring;

void setUp(void) {
  s_ring = (sys_screen_ring_t){.at = s_at, .count = PLACES};
  sys_screen_ring_clear(&s_ring);
}

void tearDown(void) {
}

static void assert_scale(float a, float b, uint8_t most, float min, float max, uint8_t parts) {
  sys_screen_ring_clear(&s_ring);
  sys_screen_ring_add(&s_ring, a);
  sys_screen_ring_add(&s_ring, b);
  sys_screen_scale_t s;
  TEST_ASSERT_TRUE(sys_screen_scale_fit(&s_ring, 1, most, &s));
  TEST_ASSERT_FLOAT_WITHIN(fabsf(max - min) * 1e-3f, min, s.min);
  TEST_ASSERT_FLOAT_WITHIN(fabsf(max - min) * 1e-3f, max, s.max);
  TEST_ASSERT_EQUAL_UINT8(parts, s.parts);
}

static void assert_marks(sys_screen_scale_t s, const char* const* want) {
  for (uint8_t i = 0; i <= s.parts; i++) {
    char text[SYS_SCREEN_CHART_TEXT];
    sys_screen_scale_text(&s, i, text);
    TEST_ASSERT_EQUAL_STRING(want[i], text);
  }
}

void test_the_oldest_point_goes_first(void) {
  for (int i = 1; i <= 5; i++) {
    sys_screen_ring_add(&s_ring, (float)i);
  }
  TEST_ASSERT_EQUAL_FLOAT(5.0f, s_at[0]);
  TEST_ASSERT_EQUAL_UINT16(1, s_ring.head);
  TEST_ASSERT_EQUAL_FLOAT(2.0f, s_at[s_ring.head]);
}

void test_a_scale_fits_in_round_numbers(void) {
  assert_scale(21.3f, 24.4f, 4, 21.0f, 25.0f, 4);
  assert_scale(0.0f, 100.0f, 4, 0.0f, 100.0f, 2);
  assert_scale(-3.0f, 7.0f, 5, -4.0f, 8.0f, 6);
  assert_scale(24.31f, 24.38f, 4, 24.3f, 24.38f, 4);
}

void test_one_value_gets_room_around_it(void) {
  assert_scale(24.0f, 24.0f, 4, 23.0f, 25.0f, 4);
  assert_scale(0.0f, 0.0f, 2, -1.0f, 1.0f, 2);
}

void test_no_point_and_no_number_is_no_scale(void) {
  sys_screen_scale_t s;
  TEST_ASSERT_FALSE(sys_screen_scale_fit(&s_ring, 1, 4, &s));
  sys_screen_ring_add(&s_ring, INFINITY);
  sys_screen_ring_add(&s_ring, 3e38f);
  TEST_ASSERT_FALSE(sys_screen_scale_fit(&s_ring, 1, 4, &s));
  assert_scale(NAN, 24.0f, 4, 23.0f, 25.0f, 4);
}

void test_one_scale_holds_two_lines(void) {
  float other_at[] = {60.0f, NAN};
  const sys_screen_ring_t rings[] = {s_ring, {.at = other_at, .count = 2}};
  s_at[0] = 25.0f;
  sys_screen_scale_t s;
  TEST_ASSERT_TRUE(sys_screen_scale_fit(rings, 2, 4, &s));
  TEST_ASSERT_EQUAL_FLOAT(20.0f, s.min);
  TEST_ASSERT_EQUAL_FLOAT(60.0f, s.max);
}

static void assert_match(float a, float b, uint8_t parts, float min, float max) {
  sys_screen_ring_clear(&s_ring);
  sys_screen_ring_add(&s_ring, a);
  sys_screen_ring_add(&s_ring, b);
  sys_screen_scale_t s;
  TEST_ASSERT_TRUE(sys_screen_scale_match(&s_ring, parts, &s));
  TEST_ASSERT_FLOAT_WITHIN((max - min) * 1e-3f, min, s.min);
  TEST_ASSERT_FLOAT_WITHIN((max - min) * 1e-3f, max, s.max);
  TEST_ASSERT_EQUAL_UINT8(parts, s.parts);
}

void test_a_second_scale_has_the_parts_of_the_first(void) {
  sys_screen_scale_t s;
  TEST_ASSERT_FALSE(sys_screen_scale_match(&s_ring, 4, &s));
  assert_match(56.0f, 63.0f, 4, 56.0f, 64.0f);
  assert_match(59.0f, 63.0f, 2, 55.0f, 65.0f);
  assert_match(-0.9f, 1.1f, 2, -2.0f, 2.0f);
  assert_match(60.0f, 60.0f, 5, 59.0f, 61.5f);
}

void test_the_marks_have_the_decimals_they_need(void) {
  assert_marks((sys_screen_scale_t){21.0f, 25.0f, 4}, (const char*[]){"21", "22", "23", "24", "25"});
  assert_marks((sys_screen_scale_t){-0.5f, 0.5f, 2}, (const char*[]){"-0.5", "0.0", "0.5"});
  assert_marks((sys_screen_scale_t){24.3f, 24.38f, 4}, (const char*[]){"24.30", "24.32", "24.34", "24.36", "24.38"});
  assert_marks((sys_screen_scale_t){0.0f, 50.0f, 4}, (const char*[]){"0.0", "12.5", "25.0", "37.5", "50.0"});
}

void test_the_time_ago_in_the_unit_that_fits(void) {
  const struct {
    float s;
    const char* text;
  } k[] = {{0, "now"}, {2.5f, "-2.5 s"}, {60, "-60 s"}, {120, "-2 min"}, {150, "-2.5 min"}, {1800, "-30 min"}, {3600, "-1 h"}, {65535, "-18.2 h"}};
  for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) {
    char text[SYS_SCREEN_CHART_TEXT];
    sys_screen_ago_text(k[i].s, text);
    TEST_ASSERT_EQUAL_STRING(k[i].text, text);
  }
}

void test_the_points_are_even_over_the_time(void) {
  TEST_ASSERT_EQUAL_UINT32(600, sys_screen_chart_step_ms(60, 101));
  TEST_ASSERT_EQUAL_UINT32(60000, sys_screen_chart_step_ms(60, 1));
  TEST_ASSERT_EQUAL_UINT32(1, sys_screen_chart_step_ms(1, 5000));
}
