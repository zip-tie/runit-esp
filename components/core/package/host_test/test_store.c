/**
 * @file test_store.c
 * @brief A package written into the flash works at once and after a start, also of another firmware, and goes when
 * nothing uses it (package_store.h).
 */
#include "package_store.h"

#include "host_err.h"
#include "host_test.h"
#include "pkgtest.h"

#define SLOT 1u
#define BODY (SLOT * PT_SLOT_SIZE + PT_HALF)

static pt_image_t s_image;

void setUp(void) {
  memset(pt_flash.bytes, 0xFF, sizeof(pt_flash.bytes));
  pt_flash.code = 0x42300000;
  pt_flash.stale = false;
  pt_set = (struct pt_set_s){0};
  s_image = pt_image();
  TEST_ASSERT_NULL(package_store_start());
}

void tearDown(void) {
  pt_set.refuse_remove = false;
  for (uint8_t slot = 0; slot < package_store_slots(); slot++) {
    TEST_ASSERT_NULL(package_store_remove(slot));
  }
}

static err_h install(uint8_t slot) {
  ERR_TRY(package_store_begin(slot));
  const uint32_t half = 40;
  ERR_TRY(package_store_write(slot, 0, &s_image, half));
  ERR_TRY(package_store_write(slot, half, (const uint8_t*)&s_image + half, sizeof(s_image) - half));
  return package_store_end(slot);
}

static const uint32_t* body(void) {
  return (const uint32_t*)(const void*)(pt_flash.bytes + BODY);
}

void test_there_are_as_many_slots_as_the_partition_holds(void) {
  TEST_ASSERT_EQUAL_UINT8(PT_SLOTS, package_store_slots());
  TEST_ASSERT_EQUAL_UINT8(PACKAGE_STATE_EMPTY, package_store_slot(SLOT).state);
}

void test_an_installed_package_is_connected_with_the_entries_in_its_place(void) {
  TEST_ASSERT_NULL(install(SLOT));

  TEST_ASSERT_EQUAL_PTR(pt_flash.shown + BODY + PT_CODE * 4u, pt_set.entries);
  TEST_ASSERT_EQUAL_UINT32(8, pt_set.size);
  TEST_ASSERT_EQUAL_HEX32((uint32_t)(uintptr_t)(pt_flash.shown + BODY) + PT_CODE * 4u + 4u, body()[0]);
  TEST_ASSERT_EQUAL_HEX32(0x42300000 + BODY + 8u, body()[4]);
  const package_slot_t row = package_store_slot(SLOT);
  TEST_ASSERT_EQUAL_STRING("anna/probe", row.name);
  TEST_ASSERT_EQUAL_UINT16(300, row.version[2]);
  TEST_ASSERT_EQUAL_UINT8(PACKAGE_STATE_LOADED, row.state);
  TEST_ASSERT_EQUAL_UINT32(sizeof(s_image), row.size);
  TEST_ASSERT_EQUAL_HEX32(s_image.header.crc, row.crc);
}

void test_the_next_start_connects_it_and_writes_nothing(void) {
  TEST_ASSERT_NULL(install(SLOT));
  pt_set.entries = NULL;
  const uint32_t writes = pt_flash.writes;

  TEST_ASSERT_NULL(package_store_start());

  TEST_ASSERT_NOT_NULL(pt_set.entries);
  TEST_ASSERT_EQUAL_UINT32(writes, pt_flash.writes);
}

void test_a_firmware_with_other_addresses_gives_it_its_own(void) {
  TEST_ASSERT_NULL(install(SLOT));
  pt_flash.code = 0x42500000;

  TEST_ASSERT_NULL(package_store_start());

  TEST_ASSERT_EQUAL_HEX32(0x42500000 + BODY + 8u, body()[4]);
  TEST_ASSERT_EQUAL_UINT8(PACKAGE_STATE_LOADED, package_store_slot(SLOT).state);
}

void test_an_image_that_was_cut_short_is_refused_and_can_be_written_again(void) {
  TEST_ASSERT_NULL(package_store_begin(SLOT));
  TEST_ASSERT_NULL(package_store_write(SLOT, 0, &s_image, 40));

  TEST_ASSERT_ERR_IS(ERR_PACKAGE_SLOT, package_store_end(SLOT));
  TEST_ASSERT_EQUAL_UINT8(PACKAGE_STATE_REFUSED, package_store_slot(SLOT).state);
  TEST_ASSERT_NULL(pt_set.entries);

  TEST_ASSERT_NULL(install(SLOT));
}

void test_a_module_that_refuses_the_entries_leaves_it_out(void) {
  pt_set.refuse_add = true;

  TEST_ASSERT_ERR_IS(ERR_PACKAGE_SLOT, install(SLOT));

  TEST_ASSERT_EQUAL_UINT8(PACKAGE_STATE_REFUSED, package_store_slot(SLOT).state);
}

void test_a_window_that_shows_old_bytes_is_an_error(void) {
  pt_flash.stale = true;

  TEST_ASSERT_ERR_IS(ERR_PACKAGE_SLOT, install(SLOT));

  TEST_ASSERT_NULL(pt_set.entries);
}

void test_a_slot_in_use_is_not_written(void) {
  TEST_ASSERT_NULL(install(SLOT));

  TEST_ASSERT_ERR_IS(ERR_PACKAGE_STATE, package_store_begin(SLOT));
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_STATE, package_store_write(SLOT, sizeof(s_image), &s_image, 4));

  TEST_ASSERT_EQUAL_UINT8(PACKAGE_STATE_LOADED, package_store_slot(SLOT).state);
}

void test_a_removed_package_is_gone_also_after_a_start(void) {
  TEST_ASSERT_NULL(install(SLOT));

  TEST_ASSERT_NULL(package_store_remove(SLOT));
  TEST_ASSERT_NULL(pt_set.entries);
  TEST_ASSERT_NULL(package_store_start());

  TEST_ASSERT_NULL(pt_set.entries);
  TEST_ASSERT_EQUAL_UINT8(PACKAGE_STATE_EMPTY, package_store_slot(SLOT).state);
}

void test_a_package_in_use_stays(void) {
  TEST_ASSERT_NULL(install(SLOT));
  pt_set.refuse_remove = true;

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, package_store_remove(SLOT));

  TEST_ASSERT_EQUAL_UINT8(PACKAGE_STATE_LOADED, package_store_slot(SLOT).state);
}

void test_a_part_that_is_not_the_next_one_is_refused(void) {
  TEST_ASSERT_NULL(package_store_begin(SLOT));
  TEST_ASSERT_NULL(package_store_write(SLOT, 0, &s_image, 40));

  TEST_ASSERT_ERR_IS(ERR_PACKAGE_ORDER, package_store_write(SLOT, 44, &s_image, 4));
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_ORDER, package_store_write(SLOT, 0, &s_image, 4));
}

void test_a_part_that_is_not_whole_words_is_refused(void) {
  TEST_ASSERT_NULL(package_store_begin(SLOT));

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, package_store_write(SLOT, 0, &s_image, 6));
}

void test_an_image_over_several_sectors_fills_its_half_and_no_more(void) {
  static const uint32_t words[64] = {[0] = PACKAGE_MAGIC, [63] = 0x12345678};
  TEST_ASSERT_NULL(package_store_begin(SLOT));
  for (uint32_t at = 0; at < PT_HALF; at += sizeof(words)) {
    TEST_ASSERT_NULL(package_store_write(SLOT, at, words, sizeof(words)));
  }

  TEST_ASSERT_ERR_IS(ERR_PACKAGE_TOO_BIG, package_store_write(SLOT, PT_HALF, words, 4));
  TEST_ASSERT_EQUAL_MEMORY(words, pt_flash.bytes + BODY - sizeof(words), sizeof(words));
  TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFF, body()[0]);
}

void test_a_slot_that_is_not_there_is_refused(void) {
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_BAD_SLOT, package_store_begin(PT_SLOTS));
  TEST_ASSERT_ERR_IS(ERR_PACKAGE_BAD_SLOT, package_store_write(PT_SLOTS, 0, &s_image, 4));
}
