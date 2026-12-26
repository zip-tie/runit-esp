/**
 * @file FreeRTOS.h
 * @brief ESP-IDF's `freertos/FreeRTOS.h` on the host.
 *
 * The real kernel header (vendor/fake-freertos/freertos, a model behind it) with the parts of ESP-IDF's port that
 * firmware code uses: spinlock critical sections, the ISR check and core affinity. Only one piece of code runs at a
 * time on the host (src/host_freertos.c), so a critical section has nothing to exclude; it is counted, so that a
 * wait inside one, or an unbalanced exit, ends the test.
 */
#pragma once

#include <FreeRTOS.h>

/** @brief ESP-IDF's spinlock. One thread runs at a time, so it only counts how deep it is held. */
typedef struct {
  int depth; /**< how many times it is held now */
} portMUX_TYPE;

#define portMUX_INITIALIZER_UNLOCKED {0}
#define portMUX_INITIALIZE(mux)      ((mux)->depth = 0)

/**
 * @brief Enters a critical section on `mux`. A wait while any is held ends the test (src/host_freertos.c), as it
 *        crashes the board.
 */
void host_critical_enter(portMUX_TYPE* mux);
/** @brief Leaves it. Leaving one that is not held ends the test. */
void host_critical_exit(portMUX_TYPE* mux);

#undef portENTER_CRITICAL
#undef portEXIT_CRITICAL
#define portENTER_CRITICAL(mux)              host_critical_enter(mux)
#define portEXIT_CRITICAL(mux)               host_critical_exit(mux)
#define portENTER_CRITICAL_ISR(mux)          host_critical_enter(mux)
#define portEXIT_CRITICAL_ISR(mux)           host_critical_exit(mux)
#define portENTER_CRITICAL_SAFE(mux)         host_critical_enter(mux)
#define portEXIT_CRITICAL_SAFE(mux)          host_critical_exit(mux)
#define portTRY_ENTER_CRITICAL(mux, timeout) ((void)(timeout), host_critical_enter(mux), pdTRUE)

#define portNUM_PROCESSORS 2 /* tskNO_AFFINITY is the kernel's (task.h): the host runs a task the same on any core */

/**
 * @brief Whether the caller runs as an interrupt handler.
 * @return pdTRUE while the test says so (host_isr_set()), pdFALSE otherwise.
 */
BaseType_t xPortInIsrContext(void);

/**
 * @brief The core the caller runs on.
 * @return Always 0: the host has one.
 */
BaseType_t xPortGetCoreID(void);
