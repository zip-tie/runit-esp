/**
 * @file host_platform.h
 * @brief Controls of the ESP-IDF stand-ins (src/host_heap.c, src/host_platform.c): heap faults and leaks, random
 *        numbers, restarts and the reset reason. host_reset puts each back.
 */
#pragma once

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_system.h"

/* ---- heap (esp_heap_caps.h) -------------------------------------------------------------------------------------- */

/**
 * @brief From now on every pool has at most `bytes` free: what is allocated from now on takes from them, what is
 *        freed gives back. SIZE_MAX lifts the limit.
 */
void host_heap_limit(size_t bytes);

/** @brief The next `count` allocations succeed, then every one fails, and so does xTaskCreate; -1 lifts it. */
void host_heap_fail_after(int count);

/** @brief The bytes in use in every pool that has `caps` (0: every pool). */
size_t host_heap_in_use(uint32_t caps);

/** @brief The blocks in use, in every pool. */
size_t host_heap_blocks(void);

/* ---- random numbers (esp_random.h) ------------------------------------------------------------------------------- */

/** @brief Starts the sequence again from `seed` (0 is taken as 1). */
void host_random_seed(uint32_t seed);

/** @brief The next esp_random calls give these values first, in order (up to 64 waiting). */
void host_random_push(uint32_t value);

/* ---- restart and reset reason (esp_system.h) --------------------------------------------------------------------- */

/** @brief How many times esp_restart was called. */
uint32_t host_restart_count(void);

/** @brief Sets what esp_reset_reason gives. */
void host_reset_reason_set(esp_reset_reason_t reason);

/** @cond */
jmp_buf* host_restart_point(void);
void host_restart_expect(bool on);
/** @endcond */

/**
 * @brief Runs a statement that must call esp_restart: the restart ends the statement there, and the test goes on
 *        after the macro. A statement that returns without restarting fails the test.
 */
#define HOST_EXPECT_RESTART(...)                                            \
  do {                                                                      \
    host_restart_expect(true);                                              \
    if (setjmp(*host_restart_point()) == 0) {                               \
      __VA_ARGS__;                                                          \
      host_restart_expect(false);                                           \
      TEST_FAIL_MESSAGE("esp_restart() was not called");                    \
    }                                                                       \
    host_restart_expect(false);                                             \
  } while (0)
