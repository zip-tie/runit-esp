/**
 * @file board_log.h
 * @brief A line in the board's log: what a driver tells its author while it is being written. What a user has to know is an error or an event.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The longest line, with its end: the rest is cut. */
#define BOARD_LOG_LINE 160

/**
 * @brief Writes a line to the log, which the app shows in its Console. From a task, not from an ISR.
 * @param[in] format As printf's
 * @usage board_log("raw 0x%04X, %d mV", raw, (int)mV);
 */
void board_log(const char* format, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif
