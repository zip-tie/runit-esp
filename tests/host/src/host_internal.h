/**
 * @file host_internal.h
 * @brief What the harness's own sources share; tests use host_test.h instead.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"

/** @brief Waits as the kernel's blocking calls do (src/host_freertos.c): `ready` takes what it waits for. */
bool host_wait_until(bool (*ready)(void* ctx), void* ctx, TickType_t ticks, const char* what);

/** @brief Whether the caller is a task (false: the test's own thread). */
bool host_in_task(void);

/** @brief Ends a task that called esp_restart() inside HOST_EXPECT_RESTART, and completes the jump on the test thread. */
void host_task_restart(void) __attribute__((__noreturn__));
void host_restart_finish(void) __attribute__((__noreturn__));

/** @brief host_reset's and host_verify's parts, one per source. */
void host_freertos_reset(void);
void host_freertos_verify(bool report); /* report: fail the test, else only clear */
void host_log_reset(void);
void host_heap_reset(void);

/** @brief Whether host_heap_fail_after makes an allocation fail now: a task made with xTaskCreate fails too. */
bool host_heap_fails(void);
void host_platform_reset(void);
