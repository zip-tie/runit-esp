/**
 * @file test_board_deadline.c
 * @brief A deadline (board_deadline.h): armed, cancelled, due, taken, the ticks left, and all of it across the wrap of
 *        the tick count.
 */
#include "board_deadline.h"

#include "host_freertos.h"
#include "host_test.h"

void test_deadline_zeroed_is_not_armed_and_never_due(void) {
  board_deadline_t d = {0};

  TEST_ASSERT_FALSE(board_deadline_due(&d));
  TEST_ASSERT_FALSE(board_deadline_take(&d));
  TEST_ASSERT_EQUAL_UINT32(portMAX_DELAY, board_deadline_left(&d));
}

void test_deadline_is_due_on_its_tick_and_stays_due(void) {
  board_deadline_t d;
  board_deadline_arm(&d, 10);

  TEST_ASSERT_EQUAL_UINT32(MSEC(10), board_deadline_left(&d));
  host_ticks_pass(MSEC(10) - 1u);
  TEST_ASSERT_FALSE(board_deadline_due(&d));
  TEST_ASSERT_EQUAL_UINT32(1, board_deadline_left(&d));

  host_ticks_pass(1);
  TEST_ASSERT_TRUE(board_deadline_due(&d));
  TEST_ASSERT_EQUAL_UINT32(0, board_deadline_left(&d));

  host_ticks_pass(1000);
  TEST_ASSERT_TRUE(board_deadline_due(&d));
  TEST_ASSERT_EQUAL_UINT32(0, board_deadline_left(&d));
}

void test_deadline_of_0_ms_is_due_at_once(void) {
  board_deadline_t d;
  board_deadline_arm(&d, 0);

  TEST_ASSERT_TRUE(board_deadline_due(&d));
}

void test_deadline_armed_again_counts_from_now(void) {
  board_deadline_t d;
  board_deadline_arm(&d, 10);
  host_ticks_pass(MSEC(10));

  board_deadline_arm(&d, 20);

  TEST_ASSERT_FALSE(board_deadline_due(&d));
  TEST_ASSERT_EQUAL_UINT32(MSEC(20), board_deadline_left(&d));
}

void test_deadline_cancelled_is_never_due(void) {
  board_deadline_t d;
  board_deadline_arm(&d, 0);

  board_deadline_cancel(&d);

  TEST_ASSERT_FALSE(board_deadline_due(&d));
  TEST_ASSERT_EQUAL_UINT32(portMAX_DELAY, board_deadline_left(&d));
}

void test_deadline_is_taken_once_and_not_before_it_is_due(void) {
  board_deadline_t d;
  board_deadline_arm(&d, 5);

  TEST_ASSERT_FALSE(board_deadline_take(&d));
  TEST_ASSERT_TRUE(d.armed);

  host_ticks_pass(MSEC(5));
  TEST_ASSERT_TRUE(board_deadline_take(&d));
  TEST_ASSERT_FALSE(d.armed);
  TEST_ASSERT_FALSE(board_deadline_take(&d));
}

void test_deadline_longer_than_half_the_tick_range_is_the_furthest_one_not_due(void) {
  board_deadline_t d;
  board_deadline_arm(&d, UINT32_MAX);

  TEST_ASSERT_FALSE(board_deadline_due(&d));
  TEST_ASSERT_EQUAL_UINT32(BOARD_DEADLINE_MAX_TICKS, board_deadline_left(&d));
}

void test_ticks_left_across_the_wrap_of_the_tick_count(void) {
  TEST_ASSERT_EQUAL_UINT32(10, board_ticks_left(5, UINT32_MAX - 4u)); /* due after the wrap */
  TEST_ASSERT_EQUAL_UINT32(0, board_ticks_left(5, 5));
  TEST_ASSERT_EQUAL_UINT32(0, board_ticks_left(UINT32_MAX - 4u, 5)); /* it came before the wrap */
  TEST_ASSERT_EQUAL_UINT32(1, board_ticks_left(0, UINT32_MAX));
}
