/**
 * @file board_time.h
 * @brief The board's clock: one place that sets and reads the time.
 *
 * There is no battery clock: the time is a client's gift (board_time_set), kept over a software restart and lost with the
 * power. It is the system clock (settimeofday), so code that reads the C library's time sees the same one. A clock that
 * was never set counts from 1970 at the start (board_time_start), so anything before 2020 is "not set".
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/** @brief 2020-01-01 UTC in ms: a clock reading before it was never set. */
#define BOARD_TIME_SET_AFTER_MS 1577836800000ull

/**
 * @brief Starts the clock, once, before anything is stamped: one that was never set counts from this start. The system
 * clock counts on over a restart that keeps the power, and would count from the power's start.
 */
void board_time_start(void);

/**
 * @brief Whether a client has set the clock.
 * @return true once set
 */
bool board_time_is_set(void);

/**
 * @brief The clock in ms.
 * @return UTC since 1970 once set; before that, the time since the start (not a date)
 */
uint64_t board_time_now_ms(void);

/**
 * @brief UTC in ms since 1970.
 * @return UTC in ms, or 0 while the clock was never set
 */
uint64_t board_time_unix_ms(void);

/**
 * @brief Sets the clock to UTC `unix_ms`.
 * @param[in] unix_ms UTC in ms since 1970
 * @return false when the system refuses it
 */
bool board_time_set(uint64_t unix_ms);

/**
 * @brief Time since the start in us. Monotonic: setting the clock does not move it. Safe in an ISR.
 * @return Microseconds since the start
 */
uint64_t board_time_uptime_us(void);

/**
 * @brief Time since the start in ms. Monotonic: setting the clock does not move it. Safe in an ISR.
 * @return Milliseconds since the start
 */
uint64_t board_time_uptime_ms(void);

/**
 * @brief The clock at the moment `uptime_ms` (a board_time_uptime_ms() reading taken earlier), in the units of
 * board_time_now_ms(). For a stamp taken where the clock itself can't be read (an ISR); call it from a task.
 * @param[in] uptime_ms A board_time_uptime_ms() reading
 * @return The clock at that moment
 */
uint64_t board_time_at_uptime_ms(uint64_t uptime_ms);

/**
 * @brief Waits `us` microseconds by busy-waiting: for the few hundred us a chip needs after a command (a wake-up
 * time), where a task delay is too coarse. Not for long waits: the CPU does nothing else meanwhile.
 * @param[in] us Microseconds
 */
void board_time_delay_us(uint32_t us);

/**
 * @brief Sleeps the calling task for at least `ms` milliseconds, yielding the CPU to other tasks meanwhile. A delay of
 * 0 returns at once; any non-zero delay waits at least one tick (rounded up). Not for ISRs.
 * @param[in] ms Milliseconds
 */
void board_time_delay_ms(uint32_t ms);
