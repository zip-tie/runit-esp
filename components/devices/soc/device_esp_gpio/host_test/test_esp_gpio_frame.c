/**
 * @file test_esp_gpio_frame.c
 * @brief Host tests of a frame the hardware timed (esp_gpio_frame.h): which edges come out of the levels, and when they were.
 */
#include "esp_gpio_frame.h"
#include "unity.h"

#define LOW(us)  (us)
#define HIGH(us) ((us) | 0x8000u)
#define WORD(first, second) ((uint32_t)(first) | (uint32_t)(second) << 16)

#define PAUSE 300u
#define END   10000u

static uint32_t s_us[8];

void setUp(void) { memset(s_us, 0, sizeof s_us); }
void tearDown(void) {}

static sys_io_edges_t edges(sys_io_intr_mode_e mode, uint16_t max) {
  return (sys_io_edges_t){.us = s_us, .max = max, .mode = mode, .frame_us = PAUSE};
}

/** @brief High 13, low 83, high 87, low 54, then high for good: as a DHT11 begins. */
static const uint32_t k_words[] = {WORD(HIGH(13u), LOW(83u)), WORD(HIGH(87u), LOW(54u)), WORD(HIGH(0u), LOW(0u))};
#define LENGTH (13u + 83u + 87u + 54u)
#define START  (END - PAUSE - LENGTH)

void test_falls_are_where_a_low_level_starts(void) {
  sys_io_edges_t e = edges(SYS_IO_INTR_MODE_FALLING_EDGE, 8);
  esp_gpio_frame_edges(k_words, 3, END, &e);
  TEST_ASSERT_EQUAL_UINT16(2, e.count);
  TEST_ASSERT_EQUAL_UINT32(START + 13u, s_us[0]);
  TEST_ASSERT_EQUAL_UINT32(START + 13u + 83u + 87u, s_us[1]);
}

void test_the_edge_into_the_level_that_stays_counts(void) {
  sys_io_edges_t e = edges(SYS_IO_INTR_MODE_RISING_EDGE, 8);
  esp_gpio_frame_edges(k_words, 3, END, &e);
  TEST_ASSERT_EQUAL_UINT16(3, e.count);
  TEST_ASSERT_EQUAL_UINT32(START, s_us[0]);
  TEST_ASSERT_EQUAL_UINT32(END - PAUSE, s_us[2]);
}

void test_an_odd_number_of_levels_and_both_kinds(void) {
  const uint32_t words[] = {WORD(LOW(1100u), HIGH(30u)), WORD(LOW(80u), HIGH(0u))};
  sys_io_edges_t e = edges(SYS_IO_INTR_MODE_BOTH_EDGES, 8);
  esp_gpio_frame_edges(words, 2, END, &e);
  TEST_ASSERT_EQUAL_UINT16(4, e.count);
  TEST_ASSERT_EQUAL_UINT32(1100u, s_us[1] - s_us[0]);
  TEST_ASSERT_EQUAL_UINT32(30u, s_us[2] - s_us[1]);
  TEST_ASSERT_EQUAL_UINT32(80u, s_us[3] - s_us[2]);
}

void test_no_more_than_fit_are_noted_also_with_no_end_mark(void) {
  sys_io_edges_t e = edges(SYS_IO_INTR_MODE_BOTH_EDGES, 3);
  esp_gpio_frame_edges(k_words, 2, END, &e);
  TEST_ASSERT_EQUAL_UINT16(3, e.count);
  TEST_ASSERT_EQUAL_UINT32(0, s_us[3]);
}

void test_an_empty_frame_has_no_edge(void) {
  const uint32_t none = 0;
  sys_io_edges_t e = edges(SYS_IO_INTR_MODE_BOTH_EDGES, 8);
  e.count = 5;
  esp_gpio_frame_edges(&none, 1, END, &e);
  TEST_ASSERT_EQUAL_UINT16(0, e.count);
}
