/**
 * @file test_static.c
 * @brief The static RTOS objects of utils.h (U_*_DEFINE): each is made before the tests start, with what its macro was
 *        given; the mutex guards release on every way out of their block; u_ringbuf_clear; U_TASK_START and
 *        U_TASK_START_ON_CORE, on both ways of keeping a stack (esp32: allocated, the others: static).
 */
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/message_buffer.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "utils.h"

#include "host_freertos.h"
#include "host_platform.h"
#include "host_test.h"

static uint32_t s_fired;
static void fired(TimerHandle_t t) {
  (void)t;
  s_fired++;
}

U_MUTEX_DEFINE(s_mtx);
U_RECURSIVE_MUTEX_DEFINE(s_rmtx);
U_BINARY_SEM_DEFINE(s_bin);
U_COUNTING_SEM_DEFINE(s_count, 3, 2);
U_QUEUE_DEFINE(s_queue, 4, sizeof(uint32_t));
U_STREAM_BUFFER_DEFINE(s_stream, 64, 1);
U_MESSAGE_BUFFER_DEFINE(s_msgs, 64);
U_TIMER_DEFINE(s_tick5, 5, true, fired);
U_TIMER_DEFINE(s_once7, 7, false, fired);
U_EVENT_GROUP_DEFINE(s_events);
U_RINGBUFFER_DEFINE(s_ring, 128, RINGBUF_TYPE_NOSPLIT);
U_RINGBUFFER_PSRAM_DEFINE(s_psram_ring, 64, RINGBUF_TYPE_NOSPLIT);
U_TASK_DEFINE(s_task, 2048);
U_TASK_DEFINE(s_pinned, 2048);

void tearDown(void) {
  (void)xTimerStop(s_tick5, 0);
  (void)xTimerStop(s_once7, 0);
  host_idle();
}

/* ---- made before the tests, as given ---------------------------------------------------------------------------- */

void test_static_mutexes_are_made_and_free(void) {
  TEST_ASSERT_NOT_NULL(s_mtx);
  TEST_ASSERT_NOT_NULL(s_rmtx);
  TEST_ASSERT_NULL(xSemaphoreGetMutexHolder(s_mtx));
  TEST_ASSERT_NULL(xSemaphoreGetMutexHolder(s_rmtx));
}

void test_static_binary_semaphore_is_made_empty(void) {
  TEST_ASSERT_EQUAL_INT(pdFALSE, xSemaphoreTake(s_bin, 0));
  TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_bin));
  TEST_ASSERT_EQUAL_INT(pdFALSE, xSemaphoreGive(s_bin));
  TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_bin, 0));
}

void test_static_counting_semaphore_has_its_count_and_its_most(void) {
  TEST_ASSERT_EQUAL_UINT32(2, uxSemaphoreGetCount(s_count));
  TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_count));
  TEST_ASSERT_EQUAL_INT(pdFALSE, xSemaphoreGive(s_count)); /* 3 is its most */
  TEST_ASSERT_EQUAL_UINT32(3, uxSemaphoreGetCount(s_count));
}

void test_static_queue_has_its_length_and_item_size(void) {
  TEST_ASSERT_EQUAL_UINT32(4, uxQueueGetQueueLength(s_queue));
  TEST_ASSERT_EQUAL_UINT32(sizeof(uint32_t), uxQueueGetQueueItemSize(s_queue));
  const uint32_t in = 0xA1B2C3D4u;
  uint32_t out = 0;
  TEST_ASSERT_EQUAL_INT(pdTRUE, xQueueSend(s_queue, &in, 0));
  TEST_ASSERT_EQUAL_INT(pdTRUE, xQueueReceive(s_queue, &out, 0));
  TEST_ASSERT_EQUAL_HEX32(in, out);
}

void test_static_stream_and_message_buffers_have_their_room(void) {
  TEST_ASSERT_EQUAL_size_t(64, xStreamBufferSpacesAvailable(s_stream));
  TEST_ASSERT_EQUAL_size_t(5, xStreamBufferSend(s_stream, "hello", 5, 0));
  TEST_ASSERT_EQUAL_size_t(5, xStreamBufferBytesAvailable(s_stream));
  char got[8] = {0};
  TEST_ASSERT_EQUAL_size_t(5, xStreamBufferReceive(s_stream, got, sizeof got, 0));
  TEST_ASSERT_EQUAL_STRING("hello", got);

  TEST_ASSERT_EQUAL_size_t(3, xMessageBufferSend(s_msgs, "abc", 3, 0));
  TEST_ASSERT_EQUAL_size_t(3, xMessageBufferReceive(s_msgs, got, sizeof got, 0));
}

void test_static_timers_have_their_name_period_and_reload(void) {
  TEST_ASSERT_EQUAL_STRING("s_tick5", pcTimerGetName(s_tick5));
  TEST_ASSERT_EQUAL_UINT32(5, xTimerGetPeriod(s_tick5));
  TEST_ASSERT_EQUAL_UINT32(pdTRUE, uxTimerGetReloadMode(s_tick5));
  TEST_ASSERT_EQUAL_UINT32(7, xTimerGetPeriod(s_once7));
  TEST_ASSERT_EQUAL_UINT32(pdFALSE, uxTimerGetReloadMode(s_once7));
  TEST_ASSERT_FALSE(xTimerIsTimerActive(s_tick5)); /* made, not started */
}

void test_static_timer_calls_its_callback(void) {
  s_fired = 0;
  TEST_ASSERT_EQUAL_INT(pdPASS, xTimerStart(s_tick5, 0));

  host_ms(20);

  TEST_ASSERT_EQUAL_UINT32(4, s_fired);
}

void test_static_event_group_is_made_clear(void) {
  TEST_ASSERT_EQUAL_HEX32(0, xEventGroupGetBits(s_events));
  (void)xEventGroupSetBits(s_events, 0x5);
  TEST_ASSERT_EQUAL_HEX32(0x5, xEventGroupGetBits(s_events));
  (void)xEventGroupClearBits(s_events, 0x5);
}

/* ---- the guards ------------------------------------------------------------------------------------------------- */

static TaskHandle_t s_holder;

/** @brief Takes the mutex with a guard, notes who holds it, and leaves early or at the end. */
static int guarded(bool early) {
  U_MUTEX_GUARD(s_mtx);
  s_holder = xSemaphoreGetMutexHolder(s_mtx);
  if (early) {
    return 1;
  }
  return 2;
}

void test_static_mutex_guard_holds_the_mutex_in_its_block_and_gives_it_back_on_every_return(void) {
  s_holder = NULL;

  TEST_ASSERT_EQUAL_INT(1, guarded(true));
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), s_holder);
  TEST_ASSERT_NULL(xSemaphoreGetMutexHolder(s_mtx));

  s_holder = NULL;
  TEST_ASSERT_EQUAL_INT(2, guarded(false));
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), s_holder);
  TEST_ASSERT_NULL(xSemaphoreGetMutexHolder(s_mtx));
}

void test_static_mutex_guard_gives_back_at_the_end_of_an_inner_block(void) {
  {
    U_MUTEX_GUARD(s_mtx);
    TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), xSemaphoreGetMutexHolder(s_mtx));
  }
  TEST_ASSERT_NULL(xSemaphoreGetMutexHolder(s_mtx));
  {
    U_MUTEX_GUARD(s_mtx); /* two guards in one function: each has its own name */
    TEST_ASSERT_NOT_NULL(xSemaphoreGetMutexHolder(s_mtx));
  }
  TEST_ASSERT_NULL(xSemaphoreGetMutexHolder(s_mtx));
}

void test_static_recursive_guards_nest_and_the_last_one_out_gives_it_back(void) {
  {
    U_RMUTEX_GUARD(s_rmtx);
    {
      U_RMUTEX_GUARD(s_rmtx);
      TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), xSemaphoreGetMutexHolder(s_rmtx));
    }
    TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), xSemaphoreGetMutexHolder(s_rmtx)); /* the outer still */
  }
  TEST_ASSERT_NULL(xSemaphoreGetMutexHolder(s_rmtx));
}

/* ---- the ring buffer -------------------------------------------------------------------------------------------- */

void test_static_ringbuf_clear_drops_every_item_and_leaves_room_for_new_ones(void) {
  TEST_ASSERT_NOT_NULL(s_ring);
  for (uint32_t i = 0; i < 3; i++) {
    TEST_ASSERT_EQUAL_INT(pdTRUE, xRingbufferSend(s_ring, &i, sizeof i, 0));
  }

  u_ringbuf_clear(s_ring);

  size_t size = 0;
  TEST_ASSERT_NULL(xRingbufferReceive(s_ring, &size, 0));
  const uint32_t seven = 7;
  TEST_ASSERT_EQUAL_INT(pdTRUE, xRingbufferSend(s_ring, &seven, sizeof seven, 0));
  uint32_t* item = xRingbufferReceive(s_ring, &size, 0); /* the one sent after the clear, alone */
  TEST_ASSERT_NOT_NULL(item);
  TEST_ASSERT_EQUAL_UINT32(7, *item);
  vRingbufferReturnItem(s_ring, item);
  TEST_ASSERT_NULL(xRingbufferReceive(s_ring, &size, 0));
}

void test_static_psram_ringbuf_is_made_with_its_size(void) {
  TEST_ASSERT_NOT_NULL(s_psram_ring);
  TEST_ASSERT_EQUAL_UINT32(64 / 2 - 8, xRingbufferGetMaxItemSize(s_psram_ring)); /* half of it, less an item's header */
  const uint32_t five = 5;
  TEST_ASSERT_EQUAL_INT(pdTRUE, xRingbufferSend(s_psram_ring, &five, sizeof five, 0));

  size_t size = 0;
  uint32_t* item = xRingbufferReceive(s_psram_ring, &size, 0);
  TEST_ASSERT_NOT_NULL(item);
  TEST_ASSERT_EQUAL_UINT32(5, *item);
  vRingbufferReturnItem(s_psram_ring, item);
}

void test_static_ringbuf_clear_gives_back_the_room_of_a_full_ring(void) {
  uint32_t fit = 0;
  while (xRingbufferSend(s_ring, &fit, sizeof fit, 0) == pdTRUE) {
    fit++;
  }
  TEST_ASSERT_GREATER_THAN_UINT32(1, fit);

  u_ringbuf_clear(s_ring);

  for (uint32_t i = 0; i < fit; i++) { /* each item returned, not only taken: the whole room is back */
    TEST_ASSERT_EQUAL_INT(pdTRUE, xRingbufferSend(s_ring, &i, sizeof i, 0));
  }
  u_ringbuf_clear(s_ring);
}

void test_static_ringbuf_clear_of_an_empty_ring_does_not_wait(void) {
  const TickType_t before = xTaskGetTickCount();

  u_ringbuf_clear(s_ring);

  TEST_ASSERT_EQUAL_UINT32(before, xTaskGetTickCount());
}

void test_static_ringbuf_clear_of_null_does_nothing(void) {
  u_ringbuf_clear(NULL);
}

/* ---- the task --------------------------------------------------------------------------------------------------- */

static uint32_t s_task_runs;
static void* s_task_arg;

static void task_body(void* arg) {
  s_task_arg = arg;
  s_task_runs++;
  for (;;) {
    (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY); /* stays, so the test can look at it */
  }
}

void test_static_task_starts_only_with_u_task_start_with_its_name_priority_and_arg(void) {
  static int arg;
  TEST_ASSERT_NULL(s_task);
  const UBaseType_t tasks = uxTaskGetNumberOfTasks();

  U_TASK_START(s_task, task_body, &arg, 7);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(tasks + 1, uxTaskGetNumberOfTasks()); /* one task, started once */
  TEST_ASSERT_NOT_NULL(s_task);
  TEST_ASSERT_EQUAL_STRING("s_task", pcTaskGetName(s_task));
  TEST_ASSERT_EQUAL_UINT32(7, uxTaskPriorityGet(s_task));
  TEST_ASSERT_EQUAL_UINT32(1, s_task_runs);
  TEST_ASSERT_EQUAL_PTR(&arg, s_task_arg);
}

static void* s_pinned_arg;

static void pinned_body(void* arg) {
  s_pinned_arg = arg;
  for (;;) {
    (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  }
}

void test_static_task_on_core_starts_once_with_its_name_priority_and_arg(void) {
  static int arg;
  TEST_ASSERT_NULL(s_pinned);
  const UBaseType_t tasks = uxTaskGetNumberOfTasks();

  U_TASK_START_ON_CORE(s_pinned, pinned_body, &arg, 4, 1);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(tasks + 1, uxTaskGetNumberOfTasks());
  TEST_ASSERT_NOT_NULL(s_pinned);
  TEST_ASSERT_EQUAL_STRING("s_pinned", pcTaskGetName(s_pinned));
  TEST_ASSERT_EQUAL_UINT32(4, uxTaskPriorityGet(s_pinned));
  TEST_ASSERT_EQUAL_PTR(&arg, s_pinned_arg);
}

/* ---- a task with no memory for its stack: only where it is allocated, when the task starts (esp32) ----------------- */

U_TASK_DEFINE(s_no_mem, 2048);

void test_static_task_with_no_memory_ends_the_boot(void) {
#if defined(CONFIG_IDF_TARGET_ESP32)
  host_heap_fail_after(0);
  HOST_EXPECT_FAIL("abort", U_TASK_START(s_no_mem, task_body, NULL, 5));
  HOST_EXPECT_FAIL("abort", U_TASK_START_ON_CORE(s_no_mem, task_body, NULL, 5, 0));
  host_heap_fail_after(-1);
  TEST_ASSERT_NULL(s_no_mem);
#endif
}

void test_static_tried_task_with_no_memory_leaves_its_handle_null(void) {
  host_heap_fail_after(0);
  U_TASK_TRY_START_ON_CORE(s_no_mem, task_body, NULL, 5, 0);
  host_heap_fail_after(-1);
#if defined(CONFIG_IDF_TARGET_ESP32)
  TEST_ASSERT_NULL(s_no_mem);
#else
  TEST_ASSERT_NOT_NULL(s_no_mem);
#endif
}
