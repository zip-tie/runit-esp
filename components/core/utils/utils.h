/**
 * @file utils.h
 * @brief The firmware's shared helpers: the C library and FreeRTOS includes every source uses, the static object
 * definitions (U_*_DEFINE: each allocates its object statically and creates it in a constructor, before app_main), the
 * time, mutex and critical-section macros, and the singly linked list macros (LL_*).
 */

#pragma once

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/cdefs.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/message_buffer.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "sdkconfig.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------------
 * General
 * ------------------------------------------------------------------------- */

/**
 * @brief Element count of a real array (not a pointer).
 */
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/**
 * @brief A large zeroed static in PSRAM instead of internal RAM (`static U_PSRAM_BSS T s_x;`).
 *
 * Only for a table that tasks alone touch: never an ISR, no static FreeRTOS object (`StaticSemaphore_t`, a stack)
 * inside, no initializer. Empty on the host.
 */
#ifdef ESP_PLATFORM
#define U_PSRAM_BSS EXT_RAM_BSS_ATTR
#else
#define U_PSRAM_BSS
#endif

/**
 * @brief Compiler warns if the caller ignores the return value.
 * @usage MUST_USE err_h foo_init(void);
 */
#ifndef MUST_USE
#define MUST_USE __attribute__((warn_unused_result))
#endif

/* ----------------------------------------------------------------------------
 * Time
 * ------------------------------------------------------------------------- */

/**
 * @brief Milliseconds to ticks, rounded UP - any non-zero time waits at least
 * one tick (pdMS_TO_TICKS rounds down, so short timeouts could become 0).
 */
#define MSEC(ms) ((TickType_t)(((uint64_t)(ms) * configTICK_RATE_HZ + 999u) / 1000u))
/** @brief A timeout of 0 ticks; forever is portMAX_DELAY. */
#define NO_WAIT  0

/* ----------------------------------------------------------------------------
 * Static object definitions
 *
 * Each U_*_DEFINE(name, ...) allocates the object's storage statically and
 * creates it in a constructor (before app_main), so the handle `name` is
 * valid from the first line of app_main. Use at file scope only.
 * ------------------------------------------------------------------------- */

/** @brief A static ring buffer whose bytes are in `mem`: nothing, or U_PSRAM_BSS. */
#define _U_RINGBUFFER_DEFINE(mem, name, buffer_size, type)                                       \
  /* xRingbufferCreateStatic asserts this at boot; checked at build time here */                 \
  _Static_assert((type) == RINGBUF_TYPE_BYTEBUF || (buffer_size) % 4 == 0,                       \
                 #name ": a NOSPLIT / ALLOWSPLIT size is a multiple of 4");                      \
  static mem uint8_t _##name##_storage[(buffer_size)] __attribute__((aligned(4)));               \
  static StaticRingbuffer_t _##name##_struct;                                                    \
  RingbufHandle_t name = NULL;                                                                   \
  __attribute__((constructor)) static void _init_##name(void) {                                  \
    name = xRingbufferCreateStatic((buffer_size), (type), _##name##_storage, &_##name##_struct); \
  }

/**
 * @brief Static ESP-IDF ring buffer. `type` is RINGBUF_TYPE_*.
 */
#define U_RINGBUFFER_DEFINE(name, buffer_size, type) _U_RINGBUFFER_DEFINE(, name, buffer_size, type)

/**
 * @brief A static ring buffer with its bytes in PSRAM (U_PSRAM_BSS), for one that tasks alone use: never an ISR.
 */
#define U_RINGBUFFER_PSRAM_DEFINE(name, buffer_size, type) _U_RINGBUFFER_DEFINE(U_PSRAM_BSS, name, buffer_size, type)

/**
 * @brief Drops every item of a NOSPLIT / ALLOWSPLIT ring buffer. Any task, not an ISR.
 * @param rb The ring buffer; NULL: nothing.
 */
static inline void u_ringbuf_clear(RingbufHandle_t rb) {
  size_t size = 0;
  void* item = NULL;
  while (rb != NULL && (item = xRingbufferReceive(rb, &size, 0)) != NULL) {
    vRingbufferReturnItem(rb, item);
  }
}

/**
 * @brief Static event group.
 */
#define U_EVENT_GROUP_DEFINE(name)                              \
  static StaticEventGroup_t _##name##_buffer;                   \
  EventGroupHandle_t name = NULL;                               \
  __attribute__((constructor)) static void _init_##name(void) { \
    name = xEventGroupCreateStatic(&_##name##_buffer);          \
  }

/**
 * @brief Static mutex.
 */
#define U_MUTEX_DEFINE(name)                                    \
  static StaticSemaphore_t _##name##_buffer;                    \
  SemaphoreHandle_t name = NULL;                                \
  __attribute__((constructor)) static void _init_##name(void) { \
    name = xSemaphoreCreateMutexStatic(&_##name##_buffer);      \
  }

/**
 * @brief Static recursive mutex.
 */
#define U_RECURSIVE_MUTEX_DEFINE(name)                              \
  static StaticSemaphore_t _##name##_buffer;                        \
  SemaphoreHandle_t name = NULL;                                    \
  __attribute__((constructor)) static void _init_##name(void) {     \
    name = xSemaphoreCreateRecursiveMutexStatic(&_##name##_buffer); \
  }

/**
 * @brief Takes a mutex and waits for it (U_MUTEX_GUARD).
 * @param mtx The mutex.
 * @return The mutex, to be held by the guard.
 */
static inline SemaphoreHandle_t u__mutex_take(SemaphoreHandle_t mtx) {
  (void)xSemaphoreTake(mtx, portMAX_DELAY);
  return mtx;
}

/**
 * @brief Gives a mutex back when its guard goes out of scope (U_MUTEX_GUARD).
 * @param[in] mtx The guard's mutex variable; a NULL handle is skipped.
 */
static inline void u__mutex_release(SemaphoreHandle_t* mtx) {
  if (*mtx != NULL) {
    (void)xSemaphoreGive(*mtx);
  }
}

/**
 * @brief Takes a recursive mutex and waits for it (U_RMUTEX_GUARD).
 * @param mtx The recursive mutex.
 * @return The mutex, to be held by the guard.
 */
static inline SemaphoreHandle_t u__rmutex_take(SemaphoreHandle_t mtx) {
  (void)xSemaphoreTakeRecursive(mtx, portMAX_DELAY);
  return mtx;
}

/**
 * @brief Gives a recursive mutex back when its guard goes out of scope (U_RMUTEX_GUARD).
 * @param[in] mtx The guard's mutex variable; a NULL handle is skipped.
 */
static inline void u__rmutex_release(SemaphoreHandle_t* mtx) {
  if (*mtx != NULL) {
    (void)xSemaphoreGiveRecursive(*mtx);
  }
}

/** @brief Pastes two tokens. */
#define U__CONCAT2(a, b) a##b
/** @brief Pastes two tokens after expanding them, so __COUNTER__ gives a unique name. */
#define U__CONCAT(a, b)  U__CONCAT2(a, b)

/**
 * @brief Acquires a mutex (U_MUTEX_DEFINE) for the enclosing block and releases it on any exit.
 * @usage U_MUTEX_GUARD(my_mutex);
 */
#define U_MUTEX_GUARD(mtx)                                                                                         \
  SemaphoreHandle_t U__CONCAT(_u_mtx_guard_, __COUNTER__) __attribute__((cleanup(u__mutex_release), unused)) = \
      u__mutex_take(mtx)

/**
 * @brief Acquires a recursive mutex (U_RECURSIVE_MUTEX_DEFINE) for the enclosing block and releases it on any exit.
 * @usage U_RMUTEX_GUARD(my_rmutex);
 */
#define U_RMUTEX_GUARD(mtx)                                                                                         \
  SemaphoreHandle_t U__CONCAT(_u_rmtx_guard_, __COUNTER__) __attribute__((cleanup(u__rmutex_release), unused)) = \
      u__rmutex_take(mtx)

/**
 * @brief Enters a critical section (U_CRITICAL_GUARD). Always inline, so a caller placed in IRAM stays there.
 * @param mux The section's spinlock.
 * @return The spinlock, to be held by the guard.
 */
static inline __attribute__((always_inline)) portMUX_TYPE* u__critical_enter(portMUX_TYPE* mux) {
  portENTER_CRITICAL(mux);
  return mux;
}

/**
 * @brief Leaves a critical section when its guard goes out of scope (U_CRITICAL_GUARD).
 * @param[in] mux The guard's spinlock variable.
 */
static inline __attribute__((always_inline)) void u__critical_exit(portMUX_TYPE** mux) {
  portEXIT_CRITICAL(*mux);
}

/**
 * @brief Enters a spinlock's critical section for the rest of the enclosing block and leaves it on any exit.
 *
 * Nothing after it in the block may call out: give a section that ends earlier a block of its own.
 * @usage U_CRITICAL_GUARD(&s_lock);
 */
#define U_CRITICAL_GUARD(mux)                                                                               \
  portMUX_TYPE* U__CONCAT(_u_crit_guard_, __COUNTER__) __attribute__((cleanup(u__critical_exit), unused)) = \
      u__critical_enter(mux)

/**
 * @brief Static binary semaphore (created empty).
 */
#define U_BINARY_SEM_DEFINE(name)                               \
  static StaticSemaphore_t _##name##_buffer;                    \
  SemaphoreHandle_t name = NULL;                                \
  __attribute__((constructor)) static void _init_##name(void) { \
    name = xSemaphoreCreateBinaryStatic(&_##name##_buffer);     \
  }

/**
 * @brief Static counting semaphore.
 */
#define U_COUNTING_SEM_DEFINE(name, max_count, initial_count)                               \
  static StaticSemaphore_t _##name##_buffer;                                                \
  SemaphoreHandle_t name = NULL;                                                            \
  __attribute__((constructor)) static void _init_##name(void) {                             \
    name = xSemaphoreCreateCountingStatic((max_count), (initial_count), &_##name##_buffer); \
  }

/**
 * @brief Static queue of `length` items, `item_size` bytes each.
 */
#define U_QUEUE_DEFINE(name, length, item_size)                                             \
  static uint8_t _##name##_storage[(length) * (item_size)] __attribute__((aligned(4)));     \
  static StaticQueue_t _##name##_buffer;                                                    \
  QueueHandle_t name = NULL;                                                                \
  __attribute__((constructor)) static void _init_##name(void) {                             \
    name = xQueueCreateStatic((length), (item_size), _##name##_storage, &_##name##_buffer); \
  }

/**
 * @brief Static stream buffer.
 */
#define U_STREAM_BUFFER_DEFINE(name, buffer_size, trigger_level)                                            \
  static uint8_t _##name##_storage[(buffer_size)] __attribute__((aligned(4)));                              \
  static StaticStreamBuffer_t _##name##_buffer;                                                             \
  StreamBufferHandle_t name = NULL;                                                                         \
  __attribute__((constructor)) static void _init_##name(void) {                                             \
    name = xStreamBufferCreateStatic((buffer_size), (trigger_level), _##name##_storage, &_##name##_buffer); \
  }

/**
 * @brief Static message buffer.
 */
#define U_MESSAGE_BUFFER_DEFINE(name, buffer_size)                                          \
  static uint8_t _##name##_storage[(buffer_size)] __attribute__((aligned(4)));              \
  static StaticMessageBuffer_t _##name##_buffer;                                            \
  MessageBufferHandle_t name = NULL;                                                        \
  __attribute__((constructor)) static void _init_##name(void) {                             \
    name = xMessageBufferCreateStatic((buffer_size), _##name##_storage, &_##name##_buffer); \
  }

/**
 * @brief Static software timer. `callback_func` is a TimerCallbackFunction_t.
 */
#define U_TIMER_DEFINE(name, period_ticks, auto_reload, callback_func)                                                            \
  static StaticTimer_t _##name##_buffer;                                                                                          \
  TimerHandle_t name = NULL;                                                                                                      \
  __attribute__((constructor)) static void _init_##name(void) {                                                                   \
    name = xTimerCreateStatic(#name, (period_ticks), (auto_reload) ? pdTRUE : pdFALSE, NULL, (callback_func), &_##name##_buffer); \
  }

/**
 * @brief Task storage. The task is not started - use U_TASK_START.
 * On classic ESP32, static .dram0.bss is limited (~115 KB with BLE) while runtime DRAM heap has much more room
 * (including reclaimed boot/BT-classic memory), so stacks are allocated dynamically via xTaskCreate on ESP32;
 * ESP32-S3 and host builds keep static stacks.
 */
#if defined(CONFIG_IDF_TARGET_ESP32)
/** @brief Declares a task's handle `name` and its stack length; the stack is allocated when the task starts. */
#define U_TASK_DEFINE(name, stack_words)                     \
  static const uint32_t _##name##_stack_len = (stack_words); \
  TaskHandle_t name = NULL

/**
 * @brief U_TASK_START_ON_CORE for a task started while the board already works: `name` stays NULL when there is no
 * memory for the task, and the caller returns an error.
 */
#define U_TASK_TRY_START_ON_CORE(name, task_func, param, priority, core_id)                                          \
  do {                                                                                                               \
    (void)xTaskCreatePinnedToCore((task_func), #name, _##name##_stack_len, (param), (priority), &(name), (core_id)); \
  } while (0)

/** @brief Ends the start of a board that has no memory for one of its own tasks: names the task, then restarts. */
#define _U_TASK_CREATED(name, created)                                                                   \
  do {                                                                                                   \
    if ((created) != pdPASS) {                                                                           \
      printf("task %s: no memory for its stack (%u B)\n", #name, (unsigned)_##name##_stack_len);         \
      abort();                                                                                           \
    }                                                                                                    \
  } while (0)

/**
 * @brief Starts a task defined with U_TASK_DEFINE. Aborts, with the task's name, when there is no memory for it.
 */
#define U_TASK_START(name, task_func, param, priority) \
  _U_TASK_CREATED(name, xTaskCreate((task_func), #name, _##name##_stack_len, (param), (priority), &(name)))

/**
 * @brief Starts a task defined with U_TASK_DEFINE, pinned to `core_id`. Aborts as U_TASK_START.
 */
#define U_TASK_START_ON_CORE(name, task_func, param, priority, core_id)                                        \
  _U_TASK_CREATED(name, xTaskCreatePinnedToCore((task_func), #name, _##name##_stack_len, (param), (priority), \
                                                &(name), (core_id)))
#else
/** @brief Declares a task's handle `name` with its static stack and TCB. */
#define U_TASK_DEFINE(name, stack_words)             \
  static StackType_t _##name##_stack[(stack_words)]; \
  static StaticTask_t _##name##_tcb;                 \
  TaskHandle_t name = NULL

/**
 * @brief Starts a task defined with U_TASK_DEFINE.
 */
#define U_TASK_START(name, task_func, param, priority)                                                                                                   \
  do {                                                                                                                                                   \
    name = xTaskCreateStatic((task_func), #name, (sizeof(_##name##_stack) / sizeof(StackType_t)), (param), (priority), _##name##_stack, &_##name##_tcb); \
  } while (0)

/**
 * @brief Starts a task defined with U_TASK_DEFINE, pinned to `core_id`.
 */
#define U_TASK_START_ON_CORE(name, task_func, param, priority, core_id)                                                                                                         \
  do {                                                                                                                                                                          \
    name = xTaskCreateStaticPinnedToCore((task_func), #name, (sizeof(_##name##_stack) / sizeof(StackType_t)), (param), (priority), _##name##_stack, &_##name##_tcb, (core_id)); \
  } while (0)

/** @brief As U_TASK_START_ON_CORE: a static stack is always there. */
#define U_TASK_TRY_START_ON_CORE U_TASK_START_ON_CORE
#endif

/* ----------------------------------------------------------------------------
 * Singly linked list
 *
 * Works on any struct with a `next` pointer to its own type. `head` is a
 * plain pointer variable (NULL = empty list).
 * ------------------------------------------------------------------------- */

/**
 * @brief Appends `add` at the tail. O(N).
 */
#define LL_APPEND(head, add)          \
  do {                                \
    (add)->next = NULL;               \
    if ((head) == NULL) {             \
      (head) = (add);                 \
    } else {                          \
      __typeof__(head) _tmp = (head); \
      while (_tmp->next != NULL) {    \
        _tmp = _tmp->next;            \
      }                               \
      _tmp->next = (add);             \
    }                                 \
  } while (0)

/**
 * @brief Inserts `add` at the head. O(1).
 */
#define LL_PREPEND(head, add) \
  do {                        \
    (add)->next = (head);     \
    (head) = (add);           \
  } while (0)

/**
 * @brief Unlinks `del` from the list (does not free it). O(N).
 */
#define LL_DELETE(head, del)                        \
  do {                                              \
    if ((head) == (del)) {                          \
      (head) = (head)->next;                        \
    } else {                                        \
      __typeof__(head) _tmp = (head);               \
      while (_tmp != NULL && _tmp->next != (del)) { \
        _tmp = _tmp->next;                          \
      }                                             \
      if (_tmp != NULL) {                           \
        _tmp->next = (del)->next;                   \
      }                                             \
    }                                               \
  } while (0)

/**
 * @brief Iterates the list. Do not LL_DELETE or free `el` inside the loop -
 * use LL_FOREACH_SAFE for that.
 */
#define LL_FOREACH(head, el) for ((el) = (head); (el) != NULL; (el) = (el)->next)

/**
 * @brief Iterates the list, safe against LL_DELETE / free of `el` - the next
 * element is saved in `tmp` before the body runs.
 */
#define LL_FOREACH_SAFE(head, el, tmp) \
  for ((el) = (head), (tmp) = ((head) != NULL ? (head)->next : NULL); (el) != NULL; (el) = (tmp), (tmp) = ((el) != NULL ? (el)->next : NULL))

#ifdef __cplusplus
}
#endif
