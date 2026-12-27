/**
 * @file test_update.c
 * @brief A firmware is taken in order and whole or not at all, and kept only when it works (sys_update.h).
 */
#include "sys_update.h"

#include "fake_update_port.h"
#include "host_err.h"
#include "host_reports.h"
#include "host_test.h"

static const uint8_t k_part[64];

void setUp(void) {
  fake_update = (struct fake_update_s){.room = 1000, .confirmed = true};
  TEST_ASSERT_NULL(sys_update_begin(1, 1));  // tearDown() drops it: a firmware that was ready is not any more
  TEST_ASSERT_NULL(sys_update_abort());
}

void tearDown(void) {
  TEST_ASSERT_NULL(sys_update_abort());
}

static sys_update_info_t info(void) {
  sys_update_info_t got;
  TEST_ASSERT_NULL(sys_update_info(&got));
  return got;
}

void test_a_firmware_taken_in_parts_is_picked(void) {
  TEST_ASSERT_NULL(sys_update_begin(200, 100));
  TEST_ASSERT_NULL(sys_update_write(0, k_part, 64));
  TEST_ASSERT_EQUAL_UINT8(SYS_UPDATE_WRITING, info().state);
  TEST_ASSERT_EQUAL_UINT32(64, info().taken);
  TEST_ASSERT_NULL(sys_update_write(64, k_part, 36));

  TEST_ASSERT_NULL(sys_update_end());

  TEST_ASSERT_TRUE(fake_update.picked);
  TEST_ASSERT_EQUAL_UINT8(SYS_UPDATE_READY, info().state);
}

void test_info_tells_the_firmware_and_the_room(void) {
  TEST_ASSERT_EQUAL_HEX32(0x11223344, info().build);
  TEST_ASSERT_EQUAL_UINT32(1000, info().room);
  TEST_ASSERT_EQUAL_UINT8(1, info().confirmed);
}

void test_a_firmware_that_was_taken_back_is_told_until_the_next_update(void) {
  fake_update.taken_back = true;
  TEST_ASSERT_EQUAL_UINT8(SYS_UPDATE_TAKEN_BACK, info().state);

  TEST_ASSERT_NULL(sys_update_begin(200, 100));

  TEST_ASSERT_EQUAL_UINT8(SYS_UPDATE_WRITING, info().state);
}

void test_a_firmware_larger_than_the_slot_is_refused(void) {
  TEST_ASSERT_ERR_IS(ERR_UPDATE_NO_ROOM, sys_update_begin(1001, 100));
  TEST_ASSERT_FALSE(fake_update.open);
}

void test_a_board_with_one_slot_takes_none(void) {
  fake_update.room = 0;
  TEST_ASSERT_ERR_IS(ERR_UPDATE_NO_ROOM, sys_update_begin(1, 1));
}

void test_a_part_that_is_not_the_next_one_is_refused_and_the_update_goes_on(void) {
  TEST_ASSERT_NULL(sys_update_begin(200, 100));
  TEST_ASSERT_NULL(sys_update_write(0, k_part, 10));

  TEST_ASSERT_ERR_IS(ERR_UPDATE_ORDER, sys_update_write(0, k_part, 10));

  TEST_ASSERT_NULL(sys_update_write(10, k_part, 10));
}

void test_more_than_was_said_ends_the_update(void) {
  TEST_ASSERT_NULL(sys_update_begin(200, 100));
  TEST_ASSERT_NULL(sys_update_write(0, k_part, 64));

  TEST_ASSERT_ERR_IS(ERR_UPDATE_BAD_IMAGE, sys_update_write(64, k_part, 37));

  TEST_ASSERT_FALSE(fake_update.open);
  TEST_ASSERT_ERR_IS(ERR_UPDATE_NONE, sys_update_write(64, k_part, 1));
}

void test_a_stream_that_unpacks_to_more_than_was_said_ends_the_update(void) {
  TEST_ASSERT_NULL(sys_update_begin(19, 10));

  TEST_ASSERT_ERR_IS(ERR_UPDATE_BAD_IMAGE, sys_update_write(0, k_part, 10));

  TEST_ASSERT_FALSE(fake_update.open);
}

void test_an_update_that_is_not_whole_is_not_picked(void) {
  TEST_ASSERT_NULL(sys_update_begin(200, 100));
  TEST_ASSERT_NULL(sys_update_write(0, k_part, 64));

  TEST_ASSERT_ERR_IS(ERR_UPDATE_BAD_IMAGE, sys_update_end());

  TEST_ASSERT_FALSE(fake_update.picked);
  TEST_ASSERT_FALSE(fake_update.open);
  TEST_ASSERT_EQUAL_UINT8(SYS_UPDATE_IDLE, info().state);
}

void test_a_firmware_that_fails_its_check_is_not_ready(void) {
  fake_update.fail_end = true;
  TEST_ASSERT_NULL(sys_update_begin(20, 10));
  TEST_ASSERT_NULL(sys_update_write(0, k_part, 10));

  TEST_ASSERT_ERR_IS(ERR_UPDATE_BAD_IMAGE, sys_update_end());

  TEST_ASSERT_EQUAL_UINT8(SYS_UPDATE_IDLE, info().state);
}

void test_a_new_update_drops_the_one_before(void) {
  TEST_ASSERT_NULL(sys_update_begin(200, 100));
  TEST_ASSERT_NULL(sys_update_write(0, k_part, 64));

  TEST_ASSERT_NULL(sys_update_begin(200, 100));

  TEST_ASSERT_EQUAL_UINT32(0, info().taken);
}

void test_a_firmware_not_confirmed_keeps_the_way_back(void) {
  fake_update.confirmed = false;
  TEST_ASSERT_ERR_IS(ERR_UPDATE_UNSURE, sys_update_begin(200, 100));

  TEST_ASSERT_NULL(sys_update_confirm());

  TEST_ASSERT_NULL(sys_update_begin(200, 100));
}

void test_a_new_firmware_that_runs_for_a_while_is_kept(void) {
  fake_update.confirmed = false;

  sys_update_settle(true);

  TEST_ASSERT_TRUE(fake_update.confirmed);
}

void test_a_new_firmware_that_nobody_can_reach_goes_back(void) {
  fake_update.confirmed = false;

  sys_update_settle(false);

  TEST_ASSERT_TRUE(fake_update.gave_up);
  TEST_ASSERT_FALSE(fake_update.confirmed);
}
