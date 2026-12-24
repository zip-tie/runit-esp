/**
 * @file test_stats_counter.c
 * @brief The counter (stats_counter.h): what is counted is taken once, in one sum, and across the wrap of the count.
 */
#include "stats_counter.h"

#include "host_test.h"

void test_counter_zeroed_has_nothing_to_take(void) {
  stats_counter_t c = {0};

  TEST_ASSERT_EQUAL_UINT32(0, stats_counter_take(&c));
}

void test_counter_gives_all_that_was_added_in_one_take(void) {
  stats_counter_t c = {0};

  stats_counter_add(&c, 1);
  stats_counter_add(&c, 1);
  stats_counter_add(&c, 40);

  TEST_ASSERT_EQUAL_UINT32(42, stats_counter_take(&c));
}

void test_counter_gives_each_one_once(void) {
  stats_counter_t c = {0};
  stats_counter_add(&c, 3);
  (void)stats_counter_take(&c);

  TEST_ASSERT_EQUAL_UINT32(0, stats_counter_take(&c));
  stats_counter_add(&c, 2);
  TEST_ASSERT_EQUAL_UINT32(2, stats_counter_take(&c));
}

void test_counter_is_right_across_the_wrap(void) {
  stats_counter_t c = {0};
  stats_counter_add(&c, UINT32_MAX - 1u);
  (void)stats_counter_take(&c);

  stats_counter_add(&c, 5);

  TEST_ASSERT_EQUAL_UINT32(5, stats_counter_take(&c));
  TEST_ASSERT_EQUAL_UINT32(0, stats_counter_take(&c));
}
