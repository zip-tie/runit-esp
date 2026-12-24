/**
 * @file test_board_time.c
 * @brief The board's clock (time.md): the wall clock in ms from the C library's timeval, set or not set, setting it,
 *        the uptime from esp_timer, a stamp of the uptime as clock time, and the ROM's busy-wait.
 *
 * The wall clock is fake_clock.c's (sys/time.h of this suite); the uptime is the harness's tick count (1 ms a tick).
 */
#include <sys/time.h>

#include "board_time.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "host_freertos.h"
#include "host_test.h"

/** @brief 2020-01-01 00:00:00 UTC, the first second the clock counts as set. */
#define SET_AFTER_S 1577836800

void setUp(void) {
  fake_clock_put(0, 0);
}

/* ---- the wall clock --------------------------------------------------------------------------------------------- */

void test_board_time_now_is_the_seconds_and_whole_milliseconds_of_the_clock(void) {
  fake_clock_put(12, 345999);

  TEST_ASSERT_EQUAL_UINT64(12345, board_time_now_ms());
}

void test_board_time_now_past_32_bits_of_milliseconds(void) {
  fake_clock_put(2000000000, 1000); /* 2033 and 1 ms; MinGW's tv_sec is a 32-bit long, so no later year here */

  TEST_ASSERT_EQUAL_UINT64(2000000000001ull, board_time_now_ms());
}

void test_board_time_set_after_is_2020(void) {
  TEST_ASSERT_EQUAL_UINT64(SET_AFTER_S * 1000ull, BOARD_TIME_SET_AFTER_MS);
}

void test_board_time_is_not_set_before_2020_and_its_unix_time_is_0(void) {
  fake_clock_put(SET_AFTER_S - 1, 999000);

  TEST_ASSERT_FALSE(board_time_is_set());
  TEST_ASSERT_EQUAL_UINT64(0, board_time_unix_ms());
  TEST_ASSERT_EQUAL_UINT64(SET_AFTER_S * 1000ull - 1u, board_time_now_ms()); /* the clock still counts */
}

void test_board_time_is_set_from_2020_on_and_its_unix_time_is_the_clock(void) {
  fake_clock_put(SET_AFTER_S, 0);

  TEST_ASSERT_TRUE(board_time_is_set());
  TEST_ASSERT_EQUAL_UINT64(SET_AFTER_S * 1000ull, board_time_unix_ms());

  fake_clock_put(SET_AFTER_S + 100, 7000);
  TEST_ASSERT_EQUAL_UINT64((SET_AFTER_S + 100) * 1000ull + 7u, board_time_unix_ms());
}

void test_board_time_counts_from_the_start_while_not_set(void) {
  fake_clock_put(3, 0);

  TEST_ASSERT_FALSE(board_time_is_set());
  TEST_ASSERT_EQUAL_UINT64(3000, board_time_now_ms());
}

void test_board_time_start_counts_a_clock_kept_over_a_restart_from_this_start(void) {
  host_ticks_pass(800);
  fake_clock_put(1533, 581000); /* never set: it counted on from the power's start */

  board_time_start();

  TEST_ASSERT_EQUAL_UINT64(board_time_uptime_ms(), board_time_now_ms());
  TEST_ASSERT_FALSE(board_time_is_set());
}

void test_board_time_start_leaves_a_clock_that_was_set(void) {
  fake_clock_put(1700000000, 5000);

  board_time_start();

  TEST_ASSERT_EQUAL_UINT32(0, fake_clock_sets());
  TEST_ASSERT_EQUAL_UINT64(1700000000005ull, board_time_now_ms());
}

/* ---- setting it ------------------------------------------------------------------------------------------------- */

void test_board_time_set_gives_the_clock_seconds_and_microseconds(void) {
  TEST_ASSERT_TRUE(board_time_set(1700000000123ull));

  TEST_ASSERT_EQUAL_UINT32(1, fake_clock_sets());
  const struct timeval tv = fake_clock_last_set();
  TEST_ASSERT_EQUAL_INT64(1700000000, (int64_t)tv.tv_sec);
  TEST_ASSERT_EQUAL_INT64(123000, (int64_t)tv.tv_usec);
  TEST_ASSERT_EQUAL_UINT64(1700000000123ull, board_time_now_ms());
  TEST_ASSERT_TRUE(board_time_is_set());
}

void test_board_time_set_of_whole_seconds_has_no_microseconds(void) {
  TEST_ASSERT_TRUE(board_time_set(1700000005000ull));

  const struct timeval tv = fake_clock_last_set();
  TEST_ASSERT_EQUAL_INT64(1700000005, (int64_t)tv.tv_sec);
  TEST_ASSERT_EQUAL_INT64(0, (int64_t)tv.tv_usec);
}

void test_board_time_set_that_the_library_refuses_is_false_and_leaves_the_clock(void) {
  fake_clock_put(5, 0);
  fake_clock_fail(true);

  TEST_ASSERT_FALSE(board_time_set(1700000000000ull));

  TEST_ASSERT_EQUAL_UINT32(1, fake_clock_sets());
  TEST_ASSERT_EQUAL_UINT64(5000, board_time_now_ms());
}

/* ---- the uptime ------------------------------------------------------------------------------------------------- */

void test_board_time_uptime_is_the_timers_microseconds_and_whole_milliseconds(void) {
  const uint64_t us = board_time_uptime_us();
  const uint64_t ms = board_time_uptime_ms();

  host_ticks_pass(1234);

  TEST_ASSERT_EQUAL_UINT64(us + 1234000u, board_time_uptime_us());
  TEST_ASSERT_EQUAL_UINT64(ms + 1234u, board_time_uptime_ms());
  TEST_ASSERT_EQUAL_UINT64(board_time_uptime_us() / 1000u, board_time_uptime_ms());
  TEST_ASSERT_EQUAL_UINT64((uint64_t)xTaskGetTickCount(), board_time_uptime_ms());
}

void test_board_time_uptime_does_not_move_when_the_clock_is_set(void) {
  const uint64_t up = board_time_uptime_ms();

  TEST_ASSERT_TRUE(board_time_set(1700000000000ull));

  TEST_ASSERT_EQUAL_UINT64(up, board_time_uptime_ms());
}

/* ---- a stamp of the uptime as clock time ------------------------------------------------------------------------ */

void test_board_time_at_uptime_is_the_clock_that_long_ago(void) {
  host_ticks_pass(500);
  const uint64_t stamp = board_time_uptime_ms();
  host_ticks_pass(250);
  fake_clock_put(1700000000, 0);

  TEST_ASSERT_EQUAL_UINT64(1700000000000ull - 250u, board_time_at_uptime_ms(stamp));
  TEST_ASSERT_EQUAL_UINT64(1700000000000ull, board_time_at_uptime_ms(board_time_uptime_ms()));
}

void test_board_time_at_uptime_before_the_clock_began_is_0(void) {
  host_ticks_pass(100);
  const uint64_t stamp = board_time_uptime_ms();
  host_ticks_pass(40);

  fake_clock_put(0, 40000); /* 40 ms on the clock: the stamp is exactly at its 0 */
  TEST_ASSERT_EQUAL_UINT64(0, board_time_at_uptime_ms(stamp));
  fake_clock_put(0, 39000); /* before it */
  TEST_ASSERT_EQUAL_UINT64(0, board_time_at_uptime_ms(stamp));
  fake_clock_put(0, 41000);
  TEST_ASSERT_EQUAL_UINT64(1, board_time_at_uptime_ms(stamp));
}

/* ---- the busy-wait ---------------------------------------------------------------------------------------------- */

void test_board_time_delay_is_the_roms_busy_wait_of_those_microseconds(void) {
  uint32_t last = 0;

  board_time_delay_us(75);

  TEST_ASSERT_EQUAL_UINT32(1, fake_rom_delays(&last));
  TEST_ASSERT_EQUAL_UINT32(75, last);
}

void test_board_time_delay_ms_sleeps_the_task_and_zero_does_not_wait(void) {
  const uint64_t t0 = board_time_uptime_ms();

  board_time_delay_ms(0);
  TEST_ASSERT_EQUAL_UINT64(t0, board_time_uptime_ms());

  board_time_delay_ms(25);
  TEST_ASSERT_EQUAL_UINT64(t0 + 25u, board_time_uptime_ms());
}
