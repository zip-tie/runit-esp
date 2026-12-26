/**
 * @file test_scheduler.c
 * @brief The host scheduler (src/host_freertos.c): when tasks run, how their waits end, and how time passes.
 *
 * Every task a test makes ends within the test (it deletes itself, or the test deletes it), so the next test starts
 * with no task of this file alive.
 */
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/message_buffer.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "freertos/timers.h"

#include "host_test.h"

#define STACK 4096 /**< any stack depth: the host does not use it */

/* ---- tasks run only when the test lets them ------------------------------------------------------------------- */

static int s_runs;

static void run_once_task(void* arg) {
  s_runs++;
  vTaskDelete(NULL);
}

void test_task_runs_when_test_idles_not_when_created(void) {
  s_runs = 0;
  TaskHandle_t task = NULL;
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(run_once_task, "once", STACK, NULL, 5, &task));

  TEST_ASSERT_EQUAL_INT(0, s_runs);
  host_idle();

  TEST_ASSERT_EQUAL_INT(1, s_runs);
  TEST_ASSERT_TRUE(host_task_ended(task));
}

static char s_order[4];
static int s_order_len;

static void record_task(void* arg) {
  s_order[s_order_len++] = *(const char*)arg;
  vTaskDelete(NULL);
}

void test_tasks_run_highest_priority_first_then_in_creation_order(void) {
  s_order_len = 0;
  static const char low = 'l', high = 'h', high2 = 'H';
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(record_task, "low", STACK, (void*)&low, 3, NULL));
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(record_task, "high", STACK, (void*)&high, 9, NULL, 1));
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(record_task, "high2", STACK, (void*)&high2, 9, NULL));

  host_idle();

  TEST_ASSERT_EQUAL_INT(3, s_order_len);
  TEST_ASSERT_EQUAL_CHAR_ARRAY("hHl", s_order, 3);
}

static void idle_task(void* arg) {
  (void)arg;
  while (true) {
    (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  }
}

void test_a_task_keeps_the_core_it_was_made_for(void) {
  static StackType_t stack[STACK];
  static StaticTask_t tcb;
  TaskHandle_t any = NULL;
  TaskHandle_t one = NULL;
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(idle_task, "any", STACK, NULL, 3, &any));
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(idle_task, "one", STACK, NULL, 3, &one, 1));
  TaskHandle_t zero = xTaskCreateStaticPinnedToCore(idle_task, "zero", STACK, NULL, 3, stack, &tcb, 0);

  TEST_ASSERT_EQUAL((BaseType_t)tskNO_AFFINITY, xTaskGetCoreID(any));
  TEST_ASSERT_EQUAL(1, xTaskGetCoreID(one));
  TEST_ASSERT_EQUAL(0, xTaskGetCoreID(zero));

  vTaskDelete(any);
  vTaskDelete(one);
  vTaskDelete(zero);
  host_idle();
}

/* ---- delays ----------------------------------------------------------------------------------------------------- */

static TickType_t s_woke_at;

static void delay_task(void* arg) {
  vTaskDelay((TickType_t)(uintptr_t)arg);
  s_woke_at = xTaskGetTickCount();
  vTaskDelete(NULL);
}

void test_vtaskdelay_wakes_exactly_after_its_ticks(void) {
  s_woke_at = 0;
  const TickType_t start = xTaskGetTickCount();
  TaskHandle_t task = NULL;
  xTaskCreate(delay_task, "delay", STACK, (void*)(uintptr_t)10, 5, &task);

  host_ticks(9);
  TEST_ASSERT_FALSE(host_task_ended(task));

  host_ticks(1);
  TEST_ASSERT_TRUE(host_task_ended(task));
  TEST_ASSERT_EQUAL_UINT32(start + 10, s_woke_at);
}

void test_vtaskdelay_zero_waits_for_the_next_tick(void) {
  TaskHandle_t task = NULL;
  xTaskCreate(delay_task, "yield", STACK, (void*)(uintptr_t)0, 5, &task);

  host_idle();
  TEST_ASSERT_FALSE(host_task_ended(task));

  host_ticks(1);
  TEST_ASSERT_TRUE(host_task_ended(task));
}

static TickType_t s_periods[3];

static void periodic_task(void* arg) {
  TickType_t last = xTaskGetTickCount();
  for (int i = 0; i < 3; i++) {
    xTaskDelayUntil(&last, 10);
    s_periods[i] = xTaskGetTickCount();
  }
  vTaskDelete(NULL);
}

void test_delay_until_keeps_the_period_from_the_start(void) {
  const TickType_t start = xTaskGetTickCount();
  xTaskCreate(periodic_task, "periodic", STACK, NULL, 5, NULL);

  host_ticks(30);

  TEST_ASSERT_EQUAL_UINT32(start + 10, s_periods[0]);
  TEST_ASSERT_EQUAL_UINT32(start + 20, s_periods[1]);
  TEST_ASSERT_EQUAL_UINT32(start + 30, s_periods[2]);
}

void test_host_ms_moves_time_by_whole_ticks(void) {
  const uint64_t start = host_now_ms();
  const TickType_t ticks = xTaskGetTickCount();

  host_ms(7);

  TEST_ASSERT_EQUAL_UINT64(start + 7, host_now_ms()); /* CONFIG_FREERTOS_HZ is 1000 in both sdkconfigs */
  TEST_ASSERT_EQUAL_UINT32(ticks + 7, xTaskGetTickCount());
}

/* ---- queues ----------------------------------------------------------------------------------------------------- */

static QueueHandle_t s_queue;
static int s_received;

static void receive_task(void* arg) {
  int v = 0;
  if (xQueueReceive(s_queue, &v, portMAX_DELAY) == pdTRUE) {
    s_received = v;
  }
  vTaskDelete(NULL);
}

void test_queue_receive_in_task_waits_until_the_test_sends(void) {
  s_queue = xQueueCreate(2, sizeof(int));
  s_received = 0;
  TaskHandle_t task = NULL;
  xTaskCreate(receive_task, "rx", STACK, NULL, 5, &task);

  host_ms(100);
  TEST_ASSERT_FALSE(host_task_ended(task));
  TEST_ASSERT_EQUAL_INT(0, s_received);

  const int v = 42;
  TEST_ASSERT_EQUAL(pdPASS, xQueueSend(s_queue, &v, 0));
  host_idle();

  TEST_ASSERT_TRUE(host_task_ended(task));
  TEST_ASSERT_EQUAL_INT(42, s_received);
  vQueueDelete(s_queue);
}

void test_queue_receive_in_test_times_out_after_its_ticks(void) {
  QueueHandle_t q = xQueueCreate(1, sizeof(int));
  const TickType_t start = xTaskGetTickCount();
  int v = 0;

  TEST_ASSERT_EQUAL(pdFALSE, xQueueReceive(q, &v, 5));

  TEST_ASSERT_EQUAL_UINT32(start + 5, xTaskGetTickCount());
  vQueueDelete(q);
}

static void send_later_task(void* arg) {
  vTaskDelay(3);
  const int v = 7;
  xQueueSend(s_queue, &v, 0);
  vTaskDelete(NULL);
}

void test_queue_receive_in_test_gets_what_a_task_sends_later(void) {
  s_queue = xQueueCreate(1, sizeof(int));
  const TickType_t start = xTaskGetTickCount();
  xTaskCreate(send_later_task, "tx", STACK, NULL, 5, NULL);
  int v = 0;

  TEST_ASSERT_EQUAL(pdTRUE, xQueueReceive(s_queue, &v, 100));

  TEST_ASSERT_EQUAL_INT(7, v);
  TEST_ASSERT_EQUAL_UINT32(start + 3, xTaskGetTickCount());
  vQueueDelete(s_queue);
}

void test_queue_send_in_test_times_out_while_full(void) {
  QueueHandle_t q = xQueueCreate(1, sizeof(int));
  const int v = 1;
  TEST_ASSERT_EQUAL(pdPASS, xQueueSend(q, &v, 0));
  const TickType_t start = xTaskGetTickCount();

  TEST_ASSERT_EQUAL(errQUEUE_FULL, xQueueSend(q, &v, 4));

  TEST_ASSERT_EQUAL_UINT32(start + 4, xTaskGetTickCount());
  vQueueDelete(q);
}

/* ---- notifications, semaphores, event groups -------------------------------------------------------------------- */

static uint32_t s_taken;

static void notify_task(void* arg) {
  s_taken = ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  vTaskDelete(NULL);
}

void test_notify_take_gets_every_give_before_it_ran(void) {
  s_taken = 0;
  TaskHandle_t task = NULL;
  xTaskCreate(notify_task, "notify", STACK, NULL, 5, &task);

  xTaskNotifyGive(task);
  xTaskNotifyGive(task);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(2, s_taken);
}

static uint32_t s_notified;

static void notify_wait_task(void* arg) {
  uint32_t value = 0;
  if (xTaskNotifyWait(0, UINT32_MAX, &value, portMAX_DELAY) == pdTRUE) {
    s_notified = value;
  }
  vTaskDelete(NULL);
}

void test_notify_wait_gets_the_bits_set_while_it_waits(void) {
  s_notified = 0;
  TaskHandle_t task = NULL;
  xTaskCreate(notify_wait_task, "wait", STACK, NULL, 5, &task);
  host_idle();
  TEST_ASSERT_FALSE(host_task_ended(task));

  xTaskNotify(task, 0x5, eSetBits);
  host_idle();

  TEST_ASSERT_EQUAL_HEX32(0x5, s_notified);
}

static SemaphoreHandle_t s_sem;

static void give_later_task(void* arg) {
  vTaskDelay(2);
  xSemaphoreGive(s_sem);
  vTaskDelete(NULL);
}

void test_semaphore_take_in_test_waits_for_a_task_to_give(void) {
  s_sem = xSemaphoreCreateBinary();
  const TickType_t start = xTaskGetTickCount();
  xTaskCreate(give_later_task, "give", STACK, NULL, 5, NULL);

  TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(s_sem, 10));

  TEST_ASSERT_EQUAL_UINT32(start + 2, xTaskGetTickCount());
  vSemaphoreDelete(s_sem);
}

static SemaphoreHandle_t s_mutex;
static BaseType_t s_other_took;

static void take_mutex_task(void* arg) {
  s_other_took = xSemaphoreTakeRecursive(s_mutex, 0);
  if (s_other_took == pdTRUE) {
    xSemaphoreGiveRecursive(s_mutex);
  }
  vTaskDelete(NULL);
}

/** @brief Whether another task can take s_mutex now. */
static BaseType_t other_task_takes(void) {
  s_other_took = -1;
  xTaskCreate(take_mutex_task, "take", STACK, NULL, 5, NULL);
  host_idle();
  return s_other_took;
}

void test_recursive_mutex_is_held_until_its_holder_gives_it_as_often_as_it_took_it(void) {
  s_mutex = xSemaphoreCreateRecursiveMutex();
  TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTakeRecursive(s_mutex, 0));
  TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTakeRecursive(s_mutex, 0));

  TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreGiveRecursive(s_mutex));
  TEST_ASSERT_EQUAL(pdFALSE, other_task_takes()); /* taken twice, given once: still held */
  TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreGiveRecursive(s_mutex));

  TEST_ASSERT_EQUAL(pdTRUE, other_task_takes());
  vSemaphoreDelete(s_mutex);
}

static EventGroupHandle_t s_group;
static EventBits_t s_bits;

static void event_task(void* arg) {
  s_bits = xEventGroupWaitBits(s_group, 0x3, pdTRUE, pdTRUE, portMAX_DELAY);
  vTaskDelete(NULL);
}

void test_event_group_wait_for_all_ends_when_the_last_bit_is_set(void) {
  s_group = xEventGroupCreate();
  s_bits = 0;
  TaskHandle_t task = NULL;
  xTaskCreate(event_task, "events", STACK, NULL, 5, &task);

  xEventGroupSetBits(s_group, 0x1);
  host_idle();
  TEST_ASSERT_FALSE(host_task_ended(task));

  xEventGroupSetBits(s_group, 0x2);
  host_idle();

  TEST_ASSERT_TRUE(host_task_ended(task));
  TEST_ASSERT_EQUAL_HEX32(0x3, s_bits & 0x3);
  TEST_ASSERT_EQUAL_HEX32(0x0, xEventGroupGetBits(s_group) & 0x3); /* cleared on exit */
  vEventGroupDelete(s_group);
}

/* ---- stream and message buffers --------------------------------------------------------------------------------- */

static StreamBufferHandle_t s_stream;
static char s_stream_got[8];
static size_t s_stream_len;

static void stream_task(void* arg) {
  s_stream_len = xStreamBufferReceive(s_stream, s_stream_got, sizeof s_stream_got, portMAX_DELAY);
  vTaskDelete(NULL);
}

void test_stream_buffer_receive_in_task_gets_the_bytes_sent(void) {
  s_stream = xStreamBufferCreate(16, 1);
  s_stream_len = 0;
  xTaskCreate(stream_task, "stream", STACK, NULL, 5, NULL);
  host_idle();

  TEST_ASSERT_EQUAL_size_t(3, xStreamBufferSend(s_stream, "abc", 3, 0));
  host_idle();

  TEST_ASSERT_EQUAL_size_t(3, s_stream_len);
  TEST_ASSERT_EQUAL_CHAR_ARRAY("abc", s_stream_got, 3);
  vStreamBufferDelete(s_stream);
}

void test_message_buffer_keeps_message_boundaries(void) {
  MessageBufferHandle_t mb = xMessageBufferCreate(64);
  char got[16] = {0};

  TEST_ASSERT_EQUAL_size_t(2, xMessageBufferSend(mb, "hi", 2, 0));
  TEST_ASSERT_EQUAL_size_t(5, xMessageBufferSend(mb, "there", 5, 0));

  TEST_ASSERT_EQUAL_size_t(2, xMessageBufferReceive(mb, got, sizeof got, 0));
  TEST_ASSERT_EQUAL_CHAR_ARRAY("hi", got, 2);
  TEST_ASSERT_EQUAL_size_t(5, xMessageBufferReceive(mb, got, sizeof got, 0));
  TEST_ASSERT_EQUAL_CHAR_ARRAY("there", got, 5);
  vMessageBufferDelete(mb);
}

/* ---- deleting, single turns, timers ----------------------------------------------------------------------------- */

static void wait_forever_task(void* arg) {
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  s_runs++; /* never reached: it is deleted while it waits */
  vTaskDelete(NULL);
}

void test_task_deleted_by_the_test_while_waiting_never_goes_on(void) {
  s_runs = 0;
  TaskHandle_t task = NULL;
  xTaskCreate(wait_forever_task, "forever", STACK, NULL, 5, &task);
  host_idle();

  vTaskDelete(task);
  host_ms(10);

  TEST_ASSERT_TRUE(host_task_ended(task));
  TEST_ASSERT_EQUAL_INT(0, s_runs);
}

static int s_steps;

static void stepping_task(void* arg) {
  while (true) {
    s_steps++;
    vTaskDelay(1);
  }
}

void test_host_task_run_gives_one_task_one_turn(void) {
  s_steps = 0;
  TaskHandle_t task = NULL;
  xTaskCreate(stepping_task, "steps", STACK, NULL, 1, &task);

  host_task_run(task);
  TEST_ASSERT_EQUAL_INT(1, s_steps);

  host_ticks(3);
  TEST_ASSERT_EQUAL_INT(4, s_steps);

  vTaskDelete(task);
  TEST_ASSERT_TRUE(host_task_ended(task));
}

static int s_fired;

static void count_timer(TimerHandle_t timer) {
  s_fired++;
}

void test_auto_reload_timer_fires_once_per_period_as_ticks_pass(void) {
  s_fired = 0;
  TimerHandle_t timer = xTimerCreate("count", 5, pdTRUE, NULL, count_timer);
  TEST_ASSERT_EQUAL(pdPASS, xTimerStart(timer, 0));

  host_ticks(12);

  TEST_ASSERT_EQUAL_INT(2, s_fired);
  xTimerStop(timer, 0);
  xTimerDelete(timer, 0);
}

/* ---- interrupts and critical sections --------------------------------------------------------------------------- */

void test_isr_flag_is_what_the_test_set(void) {
  TEST_ASSERT_EQUAL(pdFALSE, xPortInIsrContext());

  host_isr_set(true);
  TEST_ASSERT_EQUAL(pdTRUE, xPortInIsrContext());
  host_isr_set(false);

  TEST_ASSERT_EQUAL(pdFALSE, xPortInIsrContext());
}

void test_critical_section_counts_nesting_per_spinlock(void) {
  portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

  portENTER_CRITICAL(&mux);
  taskENTER_CRITICAL(&mux);
  TEST_ASSERT_EQUAL_INT(2, mux.depth);
  taskEXIT_CRITICAL(&mux);
  portEXIT_CRITICAL(&mux);

  TEST_ASSERT_EQUAL_INT(0, mux.depth);
}
