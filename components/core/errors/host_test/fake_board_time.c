/**
 * @file fake_board_time.c
 * @brief The board's clock (board_time.h) on the host's kernel time, for the suites that build errors: the uptime is
 *        the tick count, and the clock is the uptime plus what board_time_set moved it by, as the system clock is on
 *        the board. Never set, it counts from the start, before 2020: "not set". The busy-wait lets no time pass.
 */
#include "board_time.h"

#include "host_freertos.h"

/** @brief What board_time_set moved the clock by, from the uptime; 0 until it is set. */
static uint64_t s_offset_ms;
/** @brief When true, board_time_set refuses to set the clock. */
static bool s_fail_set;

void fake_board_time_fail_set(bool fail) {
  s_fail_set = fail;
}

uint64_t board_time_uptime_ms(void) {
  return host_now_ms();
}

uint64_t board_time_uptime_us(void) {
  return host_now_ms() * 1000u;
}

uint64_t board_time_now_ms(void) {
  return board_time_uptime_ms() + s_offset_ms;
}

bool board_time_is_set(void) {
  return board_time_now_ms() >= BOARD_TIME_SET_AFTER_MS;
}

uint64_t board_time_unix_ms(void) {
  const uint64_t now = board_time_now_ms();
  return now >= BOARD_TIME_SET_AFTER_MS ? now : 0;
}

bool board_time_set(uint64_t unix_ms) {
  if (s_fail_set) {
    return false;
  }
  s_offset_ms = unix_ms - board_time_uptime_ms();
  return true;
}

uint64_t board_time_at_uptime_ms(uint64_t uptime_ms) {
  return uptime_ms + s_offset_ms;
}

void board_time_delay_us(uint32_t us) {
  (void)us;
}

void board_time_delay_ms(uint32_t ms) {
  if (ms == 0u) {
    return;
  }
  const TickType_t ticks = (TickType_t)(((uint64_t)ms * configTICK_RATE_HZ + 999u) / 1000u);
  vTaskDelay(ticks);
}
