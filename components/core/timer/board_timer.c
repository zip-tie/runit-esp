/**
 * @file board_timer.c
 * @brief The board's timers (board_timer.h): a lane is a task that runs the due callbacks, one after another, from its
 * list of the running timers; a start or a stop changes the list under s_lock.
 */

#include "board_timer.h"

#include <stddef.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kconfig/timer.h"
#include "utils.h"

/** @brief One lane: its running timers and whether its task was started. Under s_lock. */
typedef struct {
  board_timer_t* running;  /**< A list in no order (there are few) */
  bool claimed;            /**< The first start claims the task's start, so it starts once */
} lane_t;

/** @brief The lanes: [0] the ordinary timers, [1] the safety timers (board_timer_t.safety). */
static lane_t s_lanes[2];
/** @brief Guards the lanes and the timers' due times; held for short walks and copies, never while a callback runs. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/** @brief The ordinary timers' task; its stack and TCB are static (U_TASK_DEFINE). */
U_TASK_DEFINE(board_timer_task_h, CONFIG_BOARD_TIMER_TASK_STACK);
/** @brief The safety timers' task. */
U_TASK_DEFINE(board_timer_safety_task_h, CONFIG_BOARD_TIMER_SAFETY_TASK_STACK);

/**
 * @brief Whether a tick is due: `at` has come, right across the tick count's wrap.
 * @param now The current tick count.
 * @param at  The tick the timer is due at.
 * @return true when `now` is at or past `at`.
 */
static bool due(TickType_t now, uint32_t at) {
  return (int32_t)(now - at) >= 0;
}

/**
 * @brief Takes a timer out of the running list and marks it stopped. Under s_lock.
 * @param t The timer; a timer not in the list is left as it is.
 */
static void list_remove(board_timer_t* t) {
  for (board_timer_t** p = &s_lanes[t->safety].running; *p != NULL; p = &(*p)->next) {
    if (*p == t) {
      *p = t->next;
      break;
    }
  }
  t->next = NULL;
  t->running = false;
}

/**
 * @brief Finds the due timer of a lane that has waited longest. Under s_lock.
 * @param lane The lane.
 * @param now  The current tick count.
 * @param[out] wait The ticks to the nearest timer when none is due, portMAX_DELAY when the list is empty.
 * @return The timer, NULL when none is due.
 */
static board_timer_t* longest_due(const lane_t* lane, TickType_t now, TickType_t* wait) {
  board_timer_t* pick = NULL;
  uint32_t pick_late = 0;
  *wait = portMAX_DELAY;
  for (board_timer_t* t = lane->running; t != NULL; t = t->next) {
    if (due(now, t->due)) {
      const uint32_t late = now - t->due;
      if (pick == NULL || late > pick_late) {
        pick = t;
        pick_late = late;
      }
    } else {
      const TickType_t left = t->due - now;
      *wait = left < *wait ? left : *wait;
    }
  }
  return pick;
}

/**
 * @brief A lane's task. It runs one due timer at a time, the one that has waited longest: a callback slower than its
 * own period is due again when it ends, and would otherwise run again before the others. The timer is moved on (its
 * next time, or out of the list for a once) under the lock, its callback is copied out and called without it, then the
 * list is looked at again (a callback may have stopped or started timers). With none due the task sleeps until the
 * nearest, or until a start wakes it.
 * @param arg The lane (lane_t*).
 */
static void timer_task(void* arg) {
  const lane_t* lane = arg;
  while (1) {
    board_timer_f fn = NULL;
    void* ctx = NULL;
    TickType_t wait = portMAX_DELAY;
    const TickType_t now = xTaskGetTickCount();
    taskENTER_CRITICAL(&s_lock);
    board_timer_t* t = longest_due(lane, now, &wait);
    if (t != NULL) {
      fn = t->fn;
      ctx = t->ctx;
      if (t->period == 0) {
        list_remove(t);
      } else {
        t->due += t->period;
        if (due(now, t->due)) {
          t->due = now + t->period;  // late: the missed periods are skipped, not run in a burst
        }
      }
    }
    taskEXIT_CRITICAL(&s_lock);
    if (fn != NULL) {
      fn(ctx);
      continue;
    }
    (void)ulTaskNotifyTake(pdTRUE, wait);
  }
}

/**
 * @brief Puts a timer in its lane's list, due `after` ticks from now, and wakes the lane's task (it may be sleeping
 * past the timer's time). Starts the task at the first call.
 * @param t      The timer.
 * @param period Ticks between runs; 0 for a once.
 * @param after  Ticks until it first runs.
 */
static void arm(board_timer_t* t, uint32_t period, uint32_t after) {
  const TickType_t now = xTaskGetTickCount();
  lane_t* lane = &s_lanes[t->safety];
  bool start_task = false;
  taskENTER_CRITICAL(&s_lock);
  if (!t->running) {
    t->next = lane->running;
    lane->running = t;
    t->running = true;
  }
  t->period = period;
  t->due = now + after;
  if (!lane->claimed) {
    lane->claimed = true;
    start_task = true;
  }
  taskEXIT_CRITICAL(&s_lock);
  if (start_task && t->safety) {
    U_TASK_START(board_timer_safety_task_h, timer_task, lane, CONFIG_BOARD_TIMER_SAFETY_TASK_PRIO);
  } else if (start_task) {
    U_TASK_START(board_timer_task_h, timer_task, lane, CONFIG_BOARD_TIMER_TASK_PRIO);
  }
  const TaskHandle_t task = t->safety ? board_timer_safety_task_h : board_timer_task_h;
  if (task != NULL) {
    xTaskNotifyGive(task);
  }
}

void board_timer_init(board_timer_t* t, board_timer_f fn, void* ctx) {
  *t = (board_timer_t){.fn = fn, .ctx = ctx};
}

void board_timer_init_safety(board_timer_t* t, board_timer_f fn, void* ctx) {
  *t = (board_timer_t){.fn = fn, .ctx = ctx, .safety = true};
}

void board_timer_start(board_timer_t* t, uint32_t period_ms) {
  TickType_t period = MSEC(period_ms);
  period = period > 0 ? period : 1;
  taskENTER_CRITICAL(&s_lock);
  const bool same = t->running && t->period == period;
  taskEXIT_CRITICAL(&s_lock);
  if (!same) {
    arm(t, period, period);
  }
}

void board_timer_once(board_timer_t* t, uint32_t after_ms) {
  arm(t, 0, MSEC(after_ms));
}

void board_timer_stop(board_timer_t* t) {
  taskENTER_CRITICAL(&s_lock);
  if (t->running) {
    list_remove(t);
  }
  taskEXIT_CRITICAL(&s_lock);
}
