/**
 * @file test_crc.c
 * @brief The board's CRCs (crc.md) over the ROM's (a stand-in of it here, fake_rom_crc.c): the standard check values,
 *        and a CRC-32 that goes on chunk by chunk. What the ROM itself computes is checked on the board only.
 */
#include <string.h>

#include "crc.h"

#include "host_test.h"

void test_crc32_of_the_check_string_is_the_standard_check_value(void) {
  TEST_ASSERT_EQUAL_HEX32(0xCBF43926, crc32_ieee(0, "123456789", 9));
}

void test_crc32_of_known_strings(void) {
  TEST_ASSERT_EQUAL_HEX32(0xE8B7BE43, crc32_ieee(0, "a", 1));
  TEST_ASSERT_EQUAL_HEX32(0x414FA339, crc32_ieee(0, "The quick brown fox jumps over the lazy dog", 43));
}

void test_crc32_of_no_bytes_is_the_crc_it_goes_on_from(void) {
  TEST_ASSERT_EQUAL_HEX32(0x00000000, crc32_ieee(0, "", 0));
  TEST_ASSERT_EQUAL_HEX32(0xCBF43926, crc32_ieee(0xCBF43926, "x", 0));
}

void test_crc32_goes_on_from_the_crc_of_the_bytes_before(void) {
  const uint32_t first = crc32_ieee(0, "1234", 4);

  TEST_ASSERT_EQUAL_HEX32(0xCBF43926, crc32_ieee(first, "56789", 5));
}

void test_crc32_of_every_split_of_a_buffer_is_the_crc_of_the_whole(void) {
  static const char text[] = "The quick brown fox jumps over the lazy dog";
  const uint32_t len = (uint32_t)strlen(text);

  for (uint32_t at = 0; at <= len; at++) {
    const uint32_t head = crc32_ieee(0, text, at);
    TEST_ASSERT_EQUAL_HEX32(0x414FA339, crc32_ieee(head, text + at, len - at));
  }
}

void test_crc32_of_binary_bytes_with_zeros_and_ones(void) {
  static const uint8_t zeros[32] = {0};
  static const uint8_t ones[32] = {[0 ... 31] = 0xFF};

  TEST_ASSERT_EQUAL_HEX32(0x190A55AD, crc32_ieee(0, zeros, sizeof zeros));
  TEST_ASSERT_EQUAL_HEX32(0xFF6CAB0B, crc32_ieee(0, ones, sizeof ones));
}

void test_crc16_of_the_check_string_is_the_standard_check_value(void) {
  TEST_ASSERT_EQUAL_HEX16(0x29B1, crc16_ccitt("123456789", 9));
}

void test_crc16_of_no_bytes_and_of_binary_ones(void) {
  static const uint8_t zeros[32] = {0};
  static const uint8_t ones[32] = {[0 ... 31] = 0xFF};

  TEST_ASSERT_EQUAL_HEX16(0xFFFF, crc16_ccitt("", 0));
  TEST_ASSERT_EQUAL_HEX16(0xF14C, crc16_ccitt(zeros, sizeof zeros));
  TEST_ASSERT_EQUAL_HEX16(0x75F8, crc16_ccitt(ones, sizeof ones));
}
