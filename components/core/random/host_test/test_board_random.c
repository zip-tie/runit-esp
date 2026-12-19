/**
 * @file test_board_random.c
 * @brief Host tests of board_random_u32() over the harness's esp_random stand-in.
 */
#include "board_random.h"
#include "esp_random.h"

#include "host_test.h"

void test_board_random_returns_pushed_words_in_order(void) {
  host_random_push(0x12345678u);
  host_random_push(0xDEADBEEFu);

  TEST_ASSERT_EQUAL_HEX32(0x12345678u, board_random_u32());
  TEST_ASSERT_EQUAL_HEX32(0xDEADBEEFu, board_random_u32());
}

void test_board_random_follows_seed(void) {
  host_random_seed(42u);
  const uint32_t a = board_random_u32();
  const uint32_t b = board_random_u32();

  host_random_seed(42u);
  TEST_ASSERT_EQUAL_HEX32(a, board_random_u32());
  TEST_ASSERT_EQUAL_HEX32(b, board_random_u32());
}
