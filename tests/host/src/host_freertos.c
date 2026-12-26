/**
 * @file host_freertos.c
 * @brief The host scheduler: firmware tasks really run, one at a time, and their waits give the others their turn.
 *
 * The kernel itself is fake-freertos's model (vendor/fake-freertos/stubs): queues, semaphores, notifications and the
 * rest keep their state there, and a call that would block returns at once. This file adds the scheduling on top.
 *
 * - A task has a thread of its own (its `__thread` variables are its own, as on the board), but only one thread runs
 *   at any time. The test's thread hands a task its turn (fake_task_run, so the kernel sees it as the current task)
 *   and waits until the task gives the turn back.
 * - A task gives its turn back when it waits for something that is not there. At its next turn it checks again; the
 *   wait ends when what it waits for is there or its timeout has passed.
 * - Nothing runs by itself and time moves only in the test's thread, one tick at a time (host_freertos.h). When the
 *   test's own code waits, the tasks run first; if they bring nothing, a tick passes.
 *
 * Progress is a task starting, a wait ending (either way) or a task ending. A pass gives every task a turn, highest
 * priority first; host_idle repeats passes while they make progress.
 */
#define HOST_KERNEL_IMPLEMENTATION

#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "fake_freertos.h"
#include "host_internal.h"
#include "host_test.h"

#define HOST_TASKS_MAX       64     /**< tasks alive at once (the kernel model's limit) */
#define HOST_PASSES_MAX      100000 /**< passes with progress before host_idle gives up: tasks never settle */
#define HOST_MAX_DELAY_TICKS 60000  /**< ticks the test's own portMAX_DELAY wait lets pass before it fails */

/* ---- tasks ------------------------------------------------------------------------------------------------------ */

/** @brief One task of the code under test. */
typedef struct {
  TaskHandle_t handle;    /**< the kernel's task */
  TaskFunction_t fn;      /**< its function */
  void* arg;              /**< its argument */
  UBaseType_t order;      /**< creation order, to keep passes stable */
  BaseType_t core;        /**< the core it was made for, tskNO_AFFINITY for any (xTaskGetCoreID); it runs the same on each */
  pthread_t thread;       /**< its thread, once started */
  pthread_cond_t go;      /**< signalled when its turn begins */
  pthread_cond_t back;    /**< signalled when it gives the turn back */
  bool used;              /**< the slot holds a task */
  bool started;           /**< its thread runs */
  bool turn;              /**< it has the turn */
  bool killed;            /**< deleted by another: its thread ends at its next turn */
  bool ended;             /**< deleted */
} host_task_t;

static host_task_t s_tasks[HOST_TASKS_MAX];
static UBaseType_t s_created;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER; /* hands the turn over; never held while code runs */
static __thread host_task_t* s_self;                       /* the task this thread is; NULL in the test's thread */
static unsigned long s_progress;
static bool s_isr;
static bool s_restarted;
static int s_critical;                                     /* critical sections held, every mux together */

/**
 * @brief The calling task gives its turn back and waits for its next one. A task deleted meanwhile ends its thread
 *        here.
 */
static void give_turn_back(host_task_t* t) {
  pthread_mutex_lock(&s_lock);
  t->turn = false;
  pthread_cond_signal(&t->back);
  while (!t->turn) {
    pthread_cond_wait(&t->go, &s_lock);
  }
  if (t->killed) {
    t->turn = false;
    pthread_cond_signal(&t->back);
    pthread_mutex_unlock(&s_lock);
    pthread_exit(NULL);
  }
  pthread_mutex_unlock(&s_lock);
}

/** @brief A task's thread: waits for its first turn, then runs the task's function, which must never return. */
static void* task_thread(void* p) {
  host_task_t* t = p;
  s_self = t;
  pthread_mutex_lock(&s_lock);
  while (!t->turn) {
    pthread_cond_wait(&t->go, &s_lock);
  }
  const bool killed = t->killed;
  pthread_mutex_unlock(&s_lock);
  if (!killed) {
    s_progress++;
    t->fn(t->arg);
    /* ESP-IDF aborts when a task function returns: it must delete itself. */
    host_fail("task \"%s\" returned from its function (it must call vTaskDelete(NULL))", pcTaskGetName(NULL));
  }
  pthread_mutex_lock(&s_lock);
  t->turn = false;
  pthread_cond_signal(&t->back);
  pthread_mutex_unlock(&s_lock);
  return NULL;
}

/** @brief Hands `t` the turn and waits until it gives it back. Runs in the test's thread. */
static void hand_turn(host_task_t* t) {
  pthread_mutex_lock(&s_lock);
  if (!t->started) {
    t->started = true;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t->thread, &attr, task_thread, t) != 0) {
      pthread_mutex_unlock(&s_lock);
      host_fail("no thread for task \"%s\"", pcTaskGetName(t->handle));
    }
    pthread_attr_destroy(&attr);
  }
  t->turn = true;
  pthread_cond_signal(&t->go);
  while (t->turn) {
    pthread_cond_wait(&t->back, &s_lock);
  }
  pthread_mutex_unlock(&s_lock);
}

/** @brief The entry the kernel model calls for every task (fake_task_run): one turn of it. */
static void task_entry(void* p) {
  hand_turn(p);
}

/** @brief The slot of a task made here, or NULL. */
static host_task_t* find(TaskHandle_t handle) {
  for (int i = 0; i < HOST_TASKS_MAX; i++) {
    if (s_tasks[i].used && !s_tasks[i].ended && s_tasks[i].handle == handle) {
      return &s_tasks[i];
    }
  }
  return NULL;
}

/** @brief A free slot, or NULL. A slot of an ended task is reused once its thread is gone. */
static host_task_t* new_slot(TaskFunction_t fn, void* arg, BaseType_t core) {
  for (int i = 0; i < HOST_TASKS_MAX; i++) {
    host_task_t* t = &s_tasks[i];
    if (!t->used || (t->ended && !t->turn)) {
      if (!t->used) {
        pthread_cond_init(&t->go, NULL);
        pthread_cond_init(&t->back, NULL);
      }
      t->used = true;
      t->fn = fn;
      t->arg = arg;
      t->order = ++s_created;
      t->core = core;
      t->started = t->turn = t->killed = t->ended = false;
      t->handle = NULL;
      return t;
    }
  }
  return NULL;
}

BaseType_t host_task_create(TaskFunction_t fn, const char* name, configSTACK_DEPTH_TYPE depth, void* arg,
                            UBaseType_t prio, TaskHandle_t* out, BaseType_t core) {
  if (host_heap_fails()) {
    return errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
  }
  host_task_t* t = new_slot(fn, arg, core);
  if (t == NULL) {
    host_fail("more than %d tasks alive", HOST_TASKS_MAX);
  }
  TaskHandle_t handle = NULL;
  const BaseType_t r = xTaskCreate(task_entry, name, depth, t, prio, &handle);
  if (r != pdPASS) {
    t->used = false;
    return r;
  }
  t->handle = handle;
  if (out != NULL) {
    *out = handle;
  }
  return pdPASS;
}

TaskHandle_t host_task_create_static(TaskFunction_t fn, const char* name, configSTACK_DEPTH_TYPE depth, void* arg,
                                     UBaseType_t prio, StackType_t* stack, StaticTask_t* tcb, BaseType_t core) {
  host_task_t* t = new_slot(fn, arg, core);
  if (t == NULL) {
    host_fail("more than %d tasks alive", HOST_TASKS_MAX);
  }
  t->handle = xTaskCreateStatic(task_entry, name, depth, t, prio, stack, tcb);
  if (t->handle == NULL) {
    t->used = false;
  }
  return t->handle;
}

BaseType_t xTaskGetCoreID(TaskHandle_t task) {
  const host_task_t* t = find(task != NULL ? task : xTaskGetCurrentTaskHandle());
  return t != NULL ? t->core : tskNO_AFFINITY;
}

void host_task_delete(TaskHandle_t task) {
  host_task_t* t = find(task != NULL ? task : xTaskGetCurrentTaskHandle());
  if (t == NULL) {
    vTaskDelete(task);
    return;
  }
  if (t == s_self) {
    /* The kernel frees the task once its turn is over (fake_task_run); the thread ends here. */
    t->ended = true;
    s_progress++;
    vTaskDelete(NULL);
    pthread_mutex_lock(&s_lock);
    t->turn = false;
    pthread_cond_signal(&t->back);
    pthread_mutex_unlock(&s_lock);
    pthread_exit(NULL);
  }
  if (t->started) {
    /* Its thread waits for a turn: it gets one only to end. */
    pthread_mutex_lock(&s_lock);
    t->killed = true;
    t->turn = true;
    pthread_cond_signal(&t->go);
    while (t->turn) {
      pthread_cond_wait(&t->back, &s_lock);
    }
    pthread_mutex_unlock(&s_lock);
  }
  t->ended = true;
  s_progress++;
  vTaskDelete(t->handle);
}

bool host_task_ended(TaskHandle_t task) {
  for (int i = 0; i < HOST_TASKS_MAX; i++) {
    if (s_tasks[i].used && s_tasks[i].handle == task && !s_tasks[i].ended) {
      return false;
    }
  }
  return true;
}

bool host_in_task(void) {
  return s_self != NULL;
}

void host_task_restart(void) {
  host_task_t* t = s_self;
  t->ended = true;
  s_progress++;
  vTaskDelete(NULL);
  pthread_mutex_lock(&s_lock);
  s_restarted = true;
  t->turn = false;
  pthread_cond_signal(&t->back);
  pthread_mutex_unlock(&s_lock);
  pthread_exit(NULL);
  __builtin_unreachable();
}

static void run_turn(host_task_t* t) {
  fake_task_run(t->handle);
  if (s_restarted) {
    s_restarted = false;
    host_restart_finish();
  }
}

/** @brief Fails the test when the test API is called from a task. */
static void require_test_thread(const char* what) {
  if (s_self != NULL) {
    host_fail("%s called from task \"%s\": it is for the test's own code", what, pcTaskGetName(NULL));
  }
}

/**
 * @brief One pass: every task that can run gets one turn, highest priority first (creation order among equals).
 * @return Whether any made progress.
 */
static bool run_pass(void) {
  const unsigned long before = s_progress;
  bool done[HOST_TASKS_MAX] = {false};
  while (true) {
    host_task_t* next = NULL;
    int next_i = -1;
    for (int i = 0; i < HOST_TASKS_MAX; i++) {
      host_task_t* t = &s_tasks[i];
      if (done[i] || !t->used || t->ended || t->turn || eTaskGetState(t->handle) == eSuspended) {
        continue;
      }
      const UBaseType_t prio = uxTaskPriorityGet(t->handle);
      if (next == NULL || prio > uxTaskPriorityGet(next->handle) ||
          (prio == uxTaskPriorityGet(next->handle) && t->order < next->order)) {
        next = t;
        next_i = i;
      }
    }
    if (next == NULL) {
      break;
    }
    done[next_i] = true;
    run_turn(next);
  }
  return s_progress != before;
}

void host_idle(void) {
  require_test_thread("host_idle");
  for (int passes = 0; run_pass(); passes++) {
    if (passes == HOST_PASSES_MAX) {
      host_fail("tasks never settle: still making progress after %d passes with no time passing", HOST_PASSES_MAX);
    }
  }
}

void host_ticks(uint32_t ticks) {
  require_test_thread("host_ticks");
  host_idle();
  for (uint32_t i = 0; i < ticks; i++) {
    fake_tick_advance(1);
    host_idle();
  }
}

void host_ms(uint32_t ms) {
  host_ticks((uint32_t)(((uint64_t)ms * configTICK_RATE_HZ + 999u) / 1000u));
}

void host_ticks_pass(uint32_t ticks) {
  require_test_thread("host_ticks_pass");
  fake_tick_advance(ticks);
}

void host_task_run(TaskHandle_t task) {
  require_test_thread("host_task_run");
  host_task_t* t = find(task);
  if (t == NULL) {
    host_fail("host_task_run: not a live task");
  }
  run_turn(t);
}

uint64_t host_now_ms(void) {
  return (uint64_t)xTaskGetTickCount() * 1000u / configTICK_RATE_HZ;
}

/* The scheduler runs, as it does on the board by the time app_main is reached. */
__attribute__((constructor(101))) static void scheduler_started(void) {
  vTaskStartScheduler();
}

/* ---- interrupts and critical sections --------------------------------------------------------------------------- */

void host_isr_set(bool in_isr) {
  s_isr = in_isr;
}

BaseType_t xPortInIsrContext(void) {
  return s_isr ? pdTRUE : pdFALSE;
}

BaseType_t xPortGetCoreID(void) {
  return 0;
}

void host_critical_enter(portMUX_TYPE* mux) {
  mux->depth++;
  s_critical++;
}

void host_critical_exit(portMUX_TYPE* mux) {
  if (mux->depth <= 0) {
    host_fail("portEXIT_CRITICAL on a spinlock that is not held");
  }
  mux->depth--;
  s_critical--;
}

void host_freertos_reset(void) {
  s_isr = false;
  s_restarted = false;
}

void host_freertos_verify(bool report) {
  if (s_critical != 0) {
    const int held = s_critical;
    s_critical = 0;
    if (report) {
      host_fail("%d critical section(s) still held at the end of the test", held);
    }
  }
}

/* ---- waiting ---------------------------------------------------------------------------------------------------- */

/** @brief Whether what a wait waits for is there; it takes it when it is. */
typedef bool (*ready_fn)(void* ctx);

/**
 * @brief Waits until `ready` says so or `ticks` ticks have passed.
 *
 * A task gives its turn back between checks. The test's own code runs a pass of the tasks between checks, and lets a
 * tick pass when the pass brought nothing; on portMAX_DELAY it gives up after HOST_MAX_DELAY_TICKS ticks and fails,
 * as nothing would ever come.
 *
 * @return Whether `ready` said so.
 */
static bool wait_until(ready_fn ready, void* ctx, TickType_t ticks, const char* what) {
  if (ready(ctx)) {
    return true;
  }
  if (ticks == 0) {
    return false;
  }
  if (s_critical != 0) {
    host_fail("%s waits inside a critical section", what);
  }
  if (s_isr) {
    host_fail("%s waits in an interrupt handler", what);
  }
  const TickType_t start = xTaskGetTickCount();
  host_task_t* self = s_self;
  if (self != NULL) {
    while (true) {
      give_turn_back(self);
      if (ready(ctx)) {
        s_progress++;
        return true;
      }
      if (ticks != portMAX_DELAY && xTaskGetTickCount() - start >= ticks) {
        s_progress++;
        return false;
      }
    }
  }
  int passes = 0;
  while (true) {
    const bool moved = run_pass();
    if (ready(ctx)) {
      return true;
    }
    if (moved && ++passes < HOST_PASSES_MAX) {
      continue;
    }
    passes = 0;
    const TickType_t waited = xTaskGetTickCount() - start;
    if (ticks == portMAX_DELAY) {
      if (waited >= HOST_MAX_DELAY_TICKS) {
        host_fail("%s waits forever: nothing gave it in %d ticks", what, HOST_MAX_DELAY_TICKS);
      }
    } else if (waited >= ticks) {
      return false;
    }
    fake_tick_advance(1);
  }
}

/** @brief A deadline in ticks. */
typedef struct {
  TickType_t at; /**< the tick it is reached at */
} deadline_t;

static bool reached(void* p) {
  const deadline_t* d = p;
  return (int32_t)(xTaskGetTickCount() - d->at) >= 0;
}

void host_task_delay(TickType_t ticks) {
  deadline_t d = {.at = xTaskGetTickCount() + (ticks != 0 ? ticks : 1)}; /* a yield waits for the next tick */
  (void)wait_until(reached, &d, portMAX_DELAY, "vTaskDelay");
}

BaseType_t host_task_delay_until(TickType_t* previous, TickType_t increment) {
  deadline_t d = {.at = *previous + increment};
  *previous = d.at;
  if (reached(&d)) {
    return pdFALSE;
  }
  (void)wait_until(reached, &d, portMAX_DELAY, "xTaskDelayUntil");
  return pdTRUE;
}

/** @brief A notification take. */
typedef struct {
  UBaseType_t index;       /**< which notification */
  BaseType_t clear;        /**< clear the count on exit, or take one */
  uint32_t value;          /**< the value taken */
} notify_take_t;

static bool notify_taken(void* p) {
  notify_take_t* w = p;
  w->value = ulTaskGenericNotifyTake(w->index, w->clear, 0);
  return w->value != 0;
}

uint32_t host_notify_take(UBaseType_t index, BaseType_t clear_on_exit, TickType_t ticks) {
  notify_take_t w = {.index = index, .clear = clear_on_exit};
  return wait_until(notify_taken, &w, ticks, "ulTaskNotifyTake") ? w.value : 0;
}

/** @brief A notification wait. */
typedef struct {
  UBaseType_t index;       /**< which notification */
  uint32_t clear_on_entry; /**< bits cleared on the first check only */
  uint32_t clear_on_exit;  /**< bits cleared when it ends with one */
  uint32_t* value;         /**< where the value goes */
} notify_wait_t;

static bool notify_waited(void* p) {
  notify_wait_t* w = p;
  const BaseType_t r = xTaskGenericNotifyWait(w->index, w->clear_on_entry, w->clear_on_exit, w->value, 0);
  w->clear_on_entry = 0;
  return r == pdTRUE;
}

BaseType_t host_notify_wait(UBaseType_t index, uint32_t clear_on_entry, uint32_t clear_on_exit, uint32_t* value,
                            TickType_t ticks) {
  notify_wait_t w = {.index = index, .clear_on_entry = clear_on_entry, .clear_on_exit = clear_on_exit, .value = value};
  return wait_until(notify_waited, &w, ticks, "xTaskNotifyWait") ? pdTRUE : pdFALSE;
}

/** @brief A queue operation. */
typedef struct {
  QueueHandle_t queue;     /**< the queue */
  const void* item;        /**< what is sent */
  void* buffer;            /**< where a received item goes */
  BaseType_t position;     /**< where a sent item goes */
} queue_op_t;

static bool queue_sent(void* p) {
  const queue_op_t* op = p;
  return xQueueGenericSend(op->queue, op->item, 0, op->position) == pdPASS;
}

static bool queue_received(void* p) {
  const queue_op_t* op = p;
  return xQueueReceive(op->queue, op->buffer, 0) == pdTRUE;
}

static bool queue_peeked(void* p) {
  const queue_op_t* op = p;
  return xQueuePeek(op->queue, op->buffer, 0) == pdTRUE;
}

static bool semaphore_taken(void* p) {
  const queue_op_t* op = p;
  return xQueueSemaphoreTake(op->queue, 0) == pdTRUE;
}

static bool mutex_taken_recursive(void* p) {
  const queue_op_t* op = p;
  return xQueueTakeMutexRecursive(op->queue, 0) == pdTRUE;
}

BaseType_t host_queue_send(QueueHandle_t queue, const void* item, TickType_t ticks, BaseType_t position) {
  queue_op_t op = {.queue = queue, .item = item, .position = position};
  return wait_until(queue_sent, &op, ticks, "xQueueSend") ? pdPASS : errQUEUE_FULL;
}

BaseType_t host_queue_receive(QueueHandle_t queue, void* buffer, TickType_t ticks) {
  queue_op_t op = {.queue = queue, .buffer = buffer};
  return wait_until(queue_received, &op, ticks, "xQueueReceive") ? pdTRUE : pdFALSE;
}

BaseType_t host_queue_peek(QueueHandle_t queue, void* buffer, TickType_t ticks) {
  queue_op_t op = {.queue = queue, .buffer = buffer};
  return wait_until(queue_peeked, &op, ticks, "xQueuePeek") ? pdTRUE : pdFALSE;
}

BaseType_t host_semaphore_take(QueueHandle_t semaphore, TickType_t ticks) {
  queue_op_t op = {.queue = semaphore};
  return wait_until(semaphore_taken, &op, ticks, "xSemaphoreTake") ? pdTRUE : pdFALSE;
}

BaseType_t host_mutex_take_recursive(QueueHandle_t mutex, TickType_t ticks) {
  queue_op_t op = {.queue = mutex};
  return wait_until(mutex_taken_recursive, &op, ticks, "xSemaphoreTakeRecursive") ? pdTRUE : pdFALSE;
}

/** @brief An event group wait. */
typedef struct {
  EventGroupHandle_t group; /**< the group */
  EventBits_t bits;         /**< the bits waited for */
  BaseType_t all;           /**< all of them, or any */
} event_wait_t;

static bool event_bits_set(void* p) {
  const event_wait_t* w = p;
  const EventBits_t now = xEventGroupGetBits(w->group) & w->bits;
  return w->all ? now == w->bits : now != 0;
}

EventBits_t host_event_group_wait(EventGroupHandle_t group, EventBits_t bits, BaseType_t clear_on_exit,
                                  BaseType_t wait_for_all, TickType_t ticks) {
  event_wait_t w = {.group = group, .bits = bits, .all = wait_for_all};
  (void)wait_until(event_bits_set, &w, ticks, "xEventGroupWaitBits");
  return xEventGroupWaitBits(group, bits, clear_on_exit, wait_for_all, 0); /* the bits, cleared when it met them */
}

/** @brief A stream or message buffer operation. */
typedef struct {
  StreamBufferHandle_t stream; /**< the buffer */
  size_t need;                 /**< free bytes a send waits for */
} stream_op_t;

static bool stream_has_room(void* p) {
  const stream_op_t* op = p;
  return xStreamBufferSpacesAvailable(op->stream) >= op->need;
}

static bool stream_has_data(void* p) {
  const stream_op_t* op = p;
  return xStreamBufferBytesAvailable(op->stream) > 0;
}

size_t host_stream_send(StreamBufferHandle_t stream, const void* data, size_t length, TickType_t ticks) {
  /* As the kernel: wait until the whole of it fits (a message with its length), then write what fits. */
  const size_t size = xStreamBufferSpacesAvailable(stream) + xStreamBufferBytesAvailable(stream);
  size_t need = length;
  if (ucStreamBufferGetStreamBufferType(stream) == sbTYPE_MESSAGE_BUFFER) {
    need += sizeof(configMESSAGE_BUFFER_LENGTH_TYPE);
  } else if (need > size) {
    need = size;
  }
  stream_op_t op = {.stream = stream, .need = need};
  (void)wait_until(stream_has_room, &op, ticks, "xStreamBufferSend");
  return xStreamBufferSend(stream, data, length, 0);
}

size_t host_stream_receive(StreamBufferHandle_t stream, void* data, size_t length, TickType_t ticks) {
  stream_op_t op = {.stream = stream};
  (void)wait_until(stream_has_data, &op, ticks, "xStreamBufferReceive");
  return xStreamBufferReceive(stream, data, length, 0);
}

bool host_wait_until(bool (*ready)(void* ctx), void* ctx, TickType_t ticks, const char* what) {
  return wait_until(ready, ctx, ticks, what);
}
