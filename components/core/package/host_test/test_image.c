/**
 * @file test_image.c
 * @brief An image is taken only when it is whole and fits this board, and its words get the board's addresses
 * (package_image.h).
 */
#include "package_image.h"

#include "host_err.h"
#include "host_test.h"
#include "pkgtest.h"

static pt_image_t s_image;
static package_image_t s_open;

void setUp(void) {
  s_image = pt_image();
}

static err_h open_it(void) {
  return package_image_open(&s_image, sizeof(s_image), PACKAGE_CHIP_ESP32S3, &s_open);
}

static err_h open_sealed(void) {
  pt_seal(&s_image);
  return open_it();
}

/** @brief The image is refused as broken in `part`. */
static void assert_bad(uint8_t part, err_h err) {
  TEST_ASSERT_NOT_NULL(err);
  TEST_ASSERT_EQUAL_HEX32(ERR_PACKAGE_BAD_IMAGE, err_tag(err));
  TEST_ASSERT_EQUAL_UINT8(part, ERR_DATA(err, ERR_PACKAGE_BAD_IMAGE)->part);
  err_free(err);
}

void test_the_words_get_the_addresses_of_the_board(void) {
  TEST_ASSERT_NULL(open_it());
  package_place_t place = {.code = 0x42010000, .consts = 0x3C050000};
  uint32_t words[8];

  TEST_ASSERT_EQUAL_UINT32(6, package_image_next(&s_open, &place, words, 8));

  const uint32_t want[] = {0x3C050004, (uint32_t)(uintptr_t)&pt_variable + 4u, 0xE7000036, 0x44, 0x42010008, 7};
  TEST_ASSERT_EQUAL_HEX32_ARRAY(want, words, 6);
}

void test_the_words_are_the_same_taken_in_parts(void) {
  TEST_ASSERT_NULL(open_it());
  package_place_t whole = {.code = 0x42010000, .consts = 0x3C050000};
  package_place_t parts = whole;
  uint32_t want[6], words[6];
  package_image_next(&s_open, &whole, want, 6);

  for (uint32_t i = 0; i < 6; i++) {
    TEST_ASSERT_EQUAL_UINT32(1, package_image_next(&s_open, &parts, &words[i], 1));
  }

  TEST_ASSERT_EQUAL_HEX32_ARRAY(want, words, 6);
  TEST_ASSERT_EQUAL_UINT32(0, package_image_next(&s_open, &parts, words, 6));
}

void test_a_changed_byte_is_refused(void) {
  s_image.code[2] ^= 1u;
  assert_bad(PACKAGE_PART_CRC, open_it());
}

void test_erased_flash_is_no_image(void) {
  memset(&s_image, 0xFF, sizeof(s_image));
  assert_bad(PACKAGE_PART_HEADER, open_it());
}

void test_sizes_past_the_room_are_refused_before_anything_is_read(void) {
  s_image.header.fixes = UINT32_MAX;
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_TOO_BIG, open_it());
}

void test_an_image_cut_short_is_refused(void) {
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_TOO_BIG,
                     package_image_open(&s_image, sizeof(s_image) - 4u, PACKAGE_CHIP_ESP32S3, &s_open));
}

void test_the_image_of_another_chip_is_refused(void) {
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_CHIP, package_image_open(&s_image, sizeof(s_image), PACKAGE_CHIP_ESP32, &s_open));
}

void test_other_options_are_refused(void) {
  s_image.header.options ^= 1u;
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_OPTIONS, open_sealed());
}

void test_another_version_of_an_interface_is_refused(void) {
  s_image.uses[1].version = 2;
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_INTERFACE, open_sealed());
}

void test_rows_that_the_firmware_does_not_have_yet_are_refused(void) {
  s_image.uses[1].rows = 3;
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_INTERFACE, open_sealed());
}

void test_a_module_that_is_not_there_is_refused(void) {
  s_image.uses[1].module = 0x72;
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_INTERFACE, open_sealed());
}

void test_entries_past_the_constants_are_refused(void) {
  s_image.uses[0].entries = 8;
  assert_bad(PACKAGE_PART_USES, open_sealed());
}

void test_entries_for_a_module_with_no_set_are_refused(void) {
  s_image.uses[1].entries_size = 4;
  assert_bad(PACKAGE_PART_USES, open_sealed());
}

void test_an_address_outside_the_image_is_refused(void) {
  s_image.consts[1] = PT_CODE * 4u;
  assert_bad(PACKAGE_PART_FIXES, open_sealed());
}

void test_an_address_in_a_word_that_is_not_there_is_refused(void) {
  s_image.fixes[2] = pt_fix(PT_CODE + PT_CONSTS, PACKAGE_FIX_CODE, 0, 0);
  assert_bad(PACKAGE_PART_FIXES, open_sealed());
}

void test_a_row_the_image_does_not_name_is_refused(void) {
  s_image.fixes[1] = pt_fix(1, PACKAGE_FIX_ROW, 1, 2);
  assert_bad(PACKAGE_PART_FIXES, open_sealed());
}

void test_two_addresses_for_one_word_are_refused(void) {
  s_image.fixes[1] = s_image.fixes[0];
  assert_bad(PACKAGE_PART_FIXES, open_sealed());
}
