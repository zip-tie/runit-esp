/**
 * @file test_board_log.c
 * @brief Host tests of board_log() over the harness's log.
 */
#include <string.h>

#include "board_log.h"
#include "host_log.h"
#include "host_test.h"

void test_a_line_is_formatted(void) {
  board_log("raw 0x%04X, %d mV", 0x1Fu, -5);
  TEST_ASSERT_NOT_NULL(host_log_find("driver", "raw 0x001F, -5 mV"));
}

void test_a_long_line_is_cut(void) {
  board_log("%0300d", 7);
  TEST_ASSERT_EQUAL_size_t(1, host_log_count());
  TEST_ASSERT_EQUAL_size_t(BOARD_LOG_LINE - 1, strlen(host_log_at(0)->text));
}
